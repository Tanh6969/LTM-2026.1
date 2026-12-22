/**
 * @file booking_flow.c
 * @brief Khung của luồng đặt vé: thanh tiến trình 5 bước, GtkStack chứa các bước,
 *        khung "Tóm tắt đặt chỗ" bên phải, và việc nạp sơ đồ ghế (SEAT_MAP_GET).
 *
 *   ┌──────────────── ① Chuyến bay ─ ② Hành khách ─ ③ Chọn ghế ─ ④ Thanh toán ─ ⑤ Hoàn tất ───┐
 *   │ ┌──────────────────────────────┐  ┌───────────────────┐                                │
 *   │ │  nội dung bước hiện tại      │  │ Tóm tắt đặt chỗ   │                                │
 *   │ │  (GtkStack)                  │  │ chuyến, khách,    │                                │
 *   │ │                              │  │ ghế, tổng tiền    │                                │
 *   │ └──────────────────────────────┘  └───────────────────┘                                │
 *   └────────────────────────────────────────────────────────────────────────────────────────┘
 *
 * Phân công giữa các file:
 *   booking_flow.c   (file này) khung chung + điều hướng giữa các bước + gọi mạng dùng chung
 *                    (SEAT_MAP_GET, BOOKING_RELEASE).
 *   step_*.c         nội dung từng bước; gọi booking_go() để chuyển bước.
 *   booking_draft.c  dữ liệu đơn (g_booking) mà mọi bước cùng đọc/ghi.
 *
 * Trạng thái giao diện của file nằm trong struct tĩnh `flow` (chỉ một trang đặt vé trong app).
 * Mọi hàm chạy trên GTK main thread; các callback on_*_reply được request.c gọi trên main
 * thread sau khi worker nhận phản hồi.
 */
#include "booking/booking_flow.h"   /* booking_page_new, booking_start, booking_on_seat_map_changed */

#include <string.h>                 /* strcmp: so hạng ghế trong mảng giá "fares" */

#include "booking/booking_steps.h"  /* BookingStep, STEP_*, step_xxx_new/enter, g_booking */
#include "net/protocol.h"           /* MSG_SEAT_MAP, MSG_BOOKING_RELEASE */
#include "net/request.h"            /* net_request: gửi request bất đồng bộ qua worker */
#include "ui/widgets.h"             /* ui_label, ui_key_value, ui_card, ui_clear_box, ui_animations_enabled */
#include "util/format.h"            /* fmt_money, fmt_time, fmt_date_long, fmt_class_name, fmt_reply_error */
#include "util/json_util.h"         /* json_begin/add/finish, json_parse_object, json_str/int/obj/arr */

/* Tên con trong GtkStack của từng bước (khóa nội bộ, không hiện ra) và tiêu đề hiện trên
 * thanh tiến trình. Thứ tự phải khớp enum BookingStep. */
static const char *STEP_NAMES[STEP_COUNT] = {"flight", "passengers", "seats", "payment", "done"};
static const char *STEP_TITLES[STEP_COUNT] = {"Chuyến bay", "Hành khách", "Chọn ghế", "Thanh toán", "Hoàn tất"};

/* Widget và trạng thái của trang đặt vé (biến tĩnh: chỉ file này truy cập). */
static struct {
    GtkWidget *stack;                 /* GtkStack chứa 5 bước, mỗi lần hiện một bước */
    /* circles: vòng tròn số thứ tự (hoặc dấu ✓) · titles: tên bước dưới vòng tròn ·
     * lines: đường nối giữa hai bước liền nhau (5 bước → 4 đường) */
    GtkWidget *circles[STEP_COUNT], *titles[STEP_COUNT], *lines[STEP_COUNT - 1];
    GtkWidget *sidebar, *summary;     /* cột phải và thẻ "Tóm tắt đặt chỗ" bên trong */
    BookingStep current;              /* bước đang hiển thị */
} flow;

/* Bước đang hiển thị; các step_*.c và booking_on_seat_map_changed dùng để biết ngữ cảnh. */
BookingStep booking_current_step(void) { return flow.current; }

/* ========================================================================= */
/* Thanh tiến trình                                                           */
/* ========================================================================= */

/*
 * Tô lại thanh tiến trình theo flow.current:
 *   bước trước bước hiện tại → lớp "is-done", vòng tròn hiện "✓", đường nối phía sau tô màu;
 *   bước hiện tại            → lớp "is-active", hiện số thứ tự;
 *   bước sau                 → không lớp nào (màu xám mặc định trong CSS).
 * Gỡ lớp cũ trước rồi mới thêm, vì người dùng có thể quay lại bước trước.
 */
static void update_stepper(void) {
    for (int i = 0; i < STEP_COUNT; i++) {
        GtkWidget *items[2] = {flow.circles[i], flow.titles[i]};
        for (int k = 0; k < 2; k++) {
            gtk_widget_remove_css_class(items[k], "is-done");
            gtk_widget_remove_css_class(items[k], "is-active");
            if (i < (int)flow.current) gtk_widget_add_css_class(items[k], "is-done");
            else if (i == (int)flow.current) gtk_widget_add_css_class(items[k], "is-active");
        }
        char number[4];  /* "1".."5" + '\0' */
        g_snprintf(number, sizeof number, "%d", i + 1);
        gtk_label_set_text(GTK_LABEL(flow.circles[i]), i < (int)flow.current ? "✓" : number);
        if (i < STEP_COUNT - 1) {  /* Bước cuối không có đường nối phía sau. */
            if (i < (int)flow.current) gtk_widget_add_css_class(flow.lines[i], "is-done");
            else gtk_widget_remove_css_class(flow.lines[i], "is-done");
        }
    }
}

/*
 * Dựng thanh tiến trình: [vòng 1 + tên] ── [vòng 2 + tên] ── ... ── [vòng 5 + tên].
 * Lưu con trỏ vòng tròn/tên/đường nối vào flow để update_stepper tô màu sau này.
 * Đường nối căn trên (valign START) để nằm ngang tầm vòng tròn chứ không ở giữa cả cột.
 */
static GtkWidget *stepper_new(void) {
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(bar, "stepper");
    gtk_widget_set_halign(bar, GTK_ALIGN_CENTER);
    for (int i = 0; i < STEP_COUNT; i++) {
        GtkWidget *item = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        flow.circles[i] = gtk_label_new("");
        gtk_widget_add_css_class(flow.circles[i], "stepper-circle");
        gtk_widget_set_halign(flow.circles[i], GTK_ALIGN_CENTER);
        flow.titles[i] = gtk_label_new(STEP_TITLES[i]);
        gtk_widget_add_css_class(flow.titles[i], "stepper-title");
        gtk_box_append(GTK_BOX(item), flow.circles[i]);
        gtk_box_append(GTK_BOX(item), flow.titles[i]);
        gtk_box_append(GTK_BOX(bar), item);
        if (i < STEP_COUNT - 1) {
            flow.lines[i] = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
            gtk_widget_add_css_class(flow.lines[i], "stepper-line");
            gtk_widget_set_valign(flow.lines[i], GTK_ALIGN_START);
            gtk_box_append(GTK_BOX(bar), flow.lines[i]);
        }
    }
    return bar;
}

/* ========================================================================= */
/* Khung tóm tắt                                                              */
/* ========================================================================= */

/*
 * Vẽ lại toàn bộ thẻ "Tóm tắt đặt chỗ" từ g_booking (xóa hết rồi dựng lại, đơn giản hơn
 * là cập nhật từng nhãn). Gọi sau mọi thay đổi dữ liệu đơn: tải xong chuyến, chọn ghế,
 * giữ chỗ, chuyển bước.
 * Nội dung: từng chặng (tuyến, thành phố, ngày giờ, số hiệu) → hạng vé → giá theo loại
 * khách → ghế từng chặng → mã đặt chỗ (nếu có) → tổng tiền.
 */
void booking_refresh_summary(void) {
    GtkWidget *box = flow.summary;
    ui_clear_box(box);
    gtk_box_append(GTK_BOX(box), ui_label("Tóm tắt đặt chỗ", "summary-title"));

    /* Chưa nhận đủ SEAT_MAP_GET của mọi chặng thì chưa có gì để tóm tắt. */
    if (!draft_loaded()) {
        gtk_box_append(GTK_BOX(box), ui_label("Đang tải thông tin chuyến bay...", "muted"));
        return;
    }

    gboolean round_trip = draft_is_round_trip();
    /* Mỗi chặng một khối; khứ hồi thì có thêm nhãn "CHIỀU ĐI"/"CHIỀU VỀ" phía trên. */
    for (int l = 0; l < g_booking.leg_count; l++) {
        const FlightLeg *leg = &g_booking.leg[l];
        if (round_trip) gtk_box_append(GTK_BOX(box), ui_label(l == LEG_OUT ? "CHIỀU ĐI" : "CHIỀU VỀ", "field-caption"));
        char *route = g_strdup_printf("%s  →  %s", leg->from_code, leg->to_code);
        gtk_box_append(GTK_BOX(box), ui_label(route, "summary-route"));
        g_free(route);
        char *cities = g_strdup_printf("%s – %s", leg->from_city, leg->to_city);
        gtk_box_append(GTK_BOX(box), ui_label(cities, "muted"));
        g_free(cities);

        char *day = fmt_date_long(leg->departure);
        char *dep = fmt_time(leg->departure, "%H:%M");
        char *arr = fmt_time(leg->arrival, "%H:%M");
        char *when = g_strdup_printf("%s · %s – %s", day, dep, arr);
        gtk_box_append(GTK_BOX(box), ui_label(when, "summary-line"));
        char *flight = g_strdup_printf("%s · %s", leg->flight_number, leg->airline);
        gtk_box_append(GTK_BOX(box), ui_label(flight, "summary-line"));
        g_free(day); g_free(dep); g_free(arr); g_free(when); g_free(flight);  /* fmt_* đều cấp phát mới */
    }
    gtk_box_append(GTK_BOX(box), ui_key_value("Hạng vé", fmt_class_name(g_booking.flight_class), NULL, NULL));

    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    /* Giá theo từng loại khách: "2 × Người lớn ....... 3.700.000 đ" (khứ hồi: đã cộng cả hai chiều) */
    struct { int n; PassengerType type; } groups[] = {
        {g_booking.adults, PAX_ADULT}, {g_booking.children, PAX_CHILD}, {g_booking.infants, PAX_INFANT}};
    for (gsize i = 0; i < G_N_ELEMENTS(groups); i++) {
        if (groups[i].n == 0) continue;  /* Không có khách loại này thì không hiện dòng. */
        char *key = g_strdup_printf("%d × %s", groups[i].n, draft_type_label(groups[i].type));
        char *value = fmt_money(groups[i].n * draft_ticket_price(groups[i].type));
        gtk_box_append(GTK_BOX(box), ui_key_value(key, value, NULL, NULL));
        g_free(key); g_free(value);
    }
    for (int l = 0; l < g_booking.leg_count; l++) {
        char *seats = draft_seat_list(l);
        gtk_box_append(GTK_BOX(box), ui_key_value(round_trip ? (l == LEG_OUT ? "Ghế chiều đi" : "Ghế chiều về") : "Ghế",
                                                  *seats ? seats : "Chưa chọn", NULL, NULL));
        g_free(seats);
    }
    /* PNR chỉ có sau khi BOOKING_CREATE giữ chỗ thành công (bước 3 → 4). */
    if (*g_booking.pnr) gtk_box_append(GTK_BOX(box), ui_key_value("Mã đặt chỗ", g_booking.pnr, "summary-pnr", NULL));

    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    /* Đã giữ chỗ: tổng tiền do server tính (chính thức). Chưa: client ước tính nên ghi "tạm tính". */
    gtk_box_append(GTK_BOX(box), ui_label(g_booking.holding || g_booking.paid
        ? "TỔNG TIỀN" : "TỔNG TIỀN (TẠM TÍNH)", "field-caption"));
    char *total = fmt_money(draft_total());
    gtk_box_append(GTK_BOX(box), ui_label(total, "price-total"));
    g_free(total);
    gtk_box_append(GTK_BOX(box), ui_label(round_trip
        ? "Giá khứ hồi = giá chiều đi + giá chiều về, đã gồm thuế và phí. Trẻ em 75%, em bé 10% giá người lớn."
        : "Giá đã gồm thuế và phí. Trẻ em 75%, em bé 10% giá người lớn.", "summary-note"));
}

/* ========================================================================= */
/* Nạp sơ đồ ghế + thông tin chuyến (SEAT_MAP_GET)                            */
/* ========================================================================= */

/* Chép trường chuỗi @p key của obj vào mảng cố định dst[size]; g_strlcpy cắt bớt nếu dài
 * hơn mảng và luôn kết thúc bằng '\0'. Thiếu trường thì dst thành "". */
static void copy_str(char *dst, gsize size, JsonObject *obj, const char *key) {
    g_strlcpy(dst, json_str(obj, key), size);
}

/*
 * Nhận phản hồi MSG_SEAT_MAP (SEAT_MAP_GET). Body dạng:
 *   { "flight": {flightId, flightNumber, airline, departureCity, departureTime, ...},
 *     "fares": [ {class, price, checkedBaggageKg, changeFee, cancelFee}, ... ],
 *     "holdMinutes": 10, "rows": 30, "columns": 6, "seats": [ ... ] }
 * Một phản hồi dùng cho hai việc: điền thông tin chặng + giá vào g_booking, và (nếu đang
 * ở bước 3 đúng chặng) vẽ sơ đồ ghế.
 */
static void on_seat_map_reply(App *app, const NetReply *reply) {
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        /* Lần tải đầu thất bại: bước 1 không có gì để hiện nên thay bằng thông báo lỗi.
         * Nếu đã tải trước đó (đây là lần tải lại sơ đồ ghế) thì giữ nội dung cũ. */
        if (!draft_loaded()) step_flight_show_error(msg);
        app_set_status(app, msg);
        g_free(msg);
        return;
    }
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    JsonObject *f = json_obj(obj, "flight");
    /* Phản hồi thuộc chặng nào? Không thuộc đơn hiện tại (người dùng đã chuyển sang đặt
     * chuyến khác trong lúc chờ) thì bỏ qua. */
    int l = f ? draft_leg_of(json_str(f, "flightId")) : -1;
    if (l < 0) {
        if (parser) g_object_unref(parser);
        return;
    }
    FlightLeg *leg = &g_booking.leg[l];

    /* Thông tin chuyến: server dùng departureCity/arrivalCity cho MÃ sân bay (IATA),
     * còn *CityName là tên thành phố. */
    copy_str(leg->flight_number, sizeof leg->flight_number, f, "flightNumber");
    copy_str(leg->airline, sizeof leg->airline, f, "airline");
    copy_str(leg->aircraft, sizeof leg->aircraft, f, "aircraft");
    copy_str(leg->from_code, sizeof leg->from_code, f, "departureCity");
    copy_str(leg->from_city, sizeof leg->from_city, f, "departureCityName");
    copy_str(leg->to_code, sizeof leg->to_code, f, "arrivalCity");
    copy_str(leg->to_city, sizeof leg->to_city, f, "arrivalCityName");
    copy_str(leg->departure, sizeof leg->departure, f, "departureTime");
    copy_str(leg->arrival, sizeof leg->arrival, f, "arrivalTime");
    copy_str(leg->flight_status, sizeof leg->flight_status, f, "status");
    leg->duration = (int)json_int(f, "durationMinutes");
    /* Thời gian giữ ghế do server cấu hình; không gửi (0) thì giữ mặc định 10 phút. */
    if (json_int(obj, "holdMinutes") > 0) g_booking.hold_minutes = (int)json_int(obj, "holdMinutes");

    /* Giá + điều kiện của đúng hạng ghế khách đã chọn. Đặt fare = 0 trước: nếu chuyến
     * không bán hạng này thì giá vẫn là 0 thay vì giữ giá của lần tải trước. */
    leg->fare = 0;
    JsonArray *fares = json_arr(obj, "fares");
    for (guint i = 0; fares && i < json_array_get_length(fares); i++) {
        JsonObject *fare = json_array_get_object_element(fares, i);
        if (strcmp(json_str(fare, "class"), g_booking.flight_class) != 0) continue;
        leg->fare = json_int(fare, "price");
        leg->baggage_kg = (int)json_int(fare, "checkedBaggageKg");
        leg->change_fee = json_int(fare, "changeFee");
        leg->cancel_fee = json_int(fare, "cancelFee");
    }
    /* Chỉ báo "đã tải xong" đúng một lần, lúc chặng CUỐI CÙNG vừa về (khứ hồi có hai
     * phản hồi về theo thứ tự bất kỳ); các lần tải lại sơ đồ ghế sau đó không báo lại. */
    gboolean was_loaded = draft_loaded();
    leg->loaded = TRUE;
    if (!was_loaded && draft_loaded())
        app_set_status(app, "Đã tải thông tin chuyến bay. Bấm \"Tiếp tục\" để nhập thông tin hành khách.");

    /* Sơ đồ ghế chỉ vẽ khi bước 3 đang hiện đúng chặng này. */
    if (l == step_seats_current_leg())
        step_seats_set_map(app, l, (int)json_int(obj, "rows"), (int)json_int(obj, "columns"), json_arr(obj, "seats"));
    /* Đang ở bước 1 thì vẽ lại thẻ chuyến bay với dữ liệu vừa có. */
    if (flow.current == STEP_FLIGHT) step_flight_enter(app);
    booking_refresh_summary();
    if (parser) g_object_unref(parser);  /* Sau dòng này obj/f/fares không còn hợp lệ. */
}

/*
 * Gửi MSG_SEAT_MAP {"flightId": ...} cho chặng @p leg; kết quả về on_seat_map_reply.
 * Dùng khi bắt đầu đơn (tải mọi chặng), khi chuyển chặng ở bước 3, và khi có push
 * SEAT_MAP_CHANGED. Chỉ số chặng ngoài phạm vi đơn hiện tại thì bỏ qua.
 */
void booking_reload_seat_map(App *app, int leg) {
    if (leg < 0 || leg >= g_booking.leg_count) return;
    JsonBuilder *b = json_begin();
    json_add_str(b, "flightId", g_booking.leg[leg].flight_id);
    net_request(app, MSG_SEAT_MAP, json_finish(b), on_seat_map_reply);
}

/*
 * Xử lý push SEAT_MAP_CHANGED (từ app_handle_push). Chỉ tải lại khi ĐỦ cả 4 điều kiện:
 * đang mở trang đặt vé, đang ở bước chọn ghế, chuyến thuộc đơn này, và bước 3 đang hiện
 * đúng chặng đó. Các trường hợp khác bỏ qua để không gửi request thừa: khi người dùng
 * vào bước 3 thì sơ đồ đằng nào cũng được tải mới.
 */
void booking_on_seat_map_changed(App *app, const char *flight_id) {
    const char *page = gtk_stack_get_visible_child_name(GTK_STACK(app->stack));
    int leg = draft_leg_of(flight_id);
    if (g_strcmp0(page, PAGE_BOOKING) == 0 && flow.current == STEP_SEATS &&
        leg >= 0 && leg == step_seats_current_leg()) {
        booking_reload_seat_map(app, leg);
    }
}

/* ========================================================================= */
/* Nhả ghế                                                                    */
/* ========================================================================= */

/* Kết quả BOOKING_RELEASE: thành công thì im lặng, thất bại chỉ báo ở thanh trạng thái. */
static void on_release_reply(App *app, const NetReply *reply) {
    /* Không chặn người dùng: nếu nhả thất bại, server cũng tự nhả khi hết hạn giữ. */
    if (reply->error || reply->status) app_set_status(app, "Không nhả được ghế ngay; ghế sẽ tự nhả khi hết thời gian giữ.");
}

/*
 * Trả lại ghế đang giữ cho đơn chưa thanh toán (khi người dùng bấm "Đổi ghế"/"Chọn lại ghế" ở bước 4,
 * hoặc bắt đầu đơn mới bằng booking_start). Gửi {pnr, email} rồi KHÔNG chờ kết quả: xóa
 * ngay trạng thái giữ chỗ ở client để giao diện phản hồi tức thì.
 * Không làm gì nếu không giữ chỗ hoặc đơn đã thanh toán (ghế đã chốt, không được nhả).
 */
void booking_release_hold(App *app) {
    if (!g_booking.holding || g_booking.paid) return;
    JsonBuilder *b = json_begin();
    json_add_str(b, "pnr", g_booking.pnr);
    json_add_str(b, "email", g_booking.contact_email);
    net_request(app, MSG_BOOKING_RELEASE, json_finish(b), on_release_reply);
    /* Payload đã được json_finish chụp lại nên xóa pnr ở đây không ảnh hưởng request. */
    g_booking.holding = FALSE;
    g_booking.pnr[0] = '\0';
    g_booking.hold_expires[0] = '\0';
    g_booking.total_amount = 0;
}

/* ========================================================================= */
/* Điều hướng                                                                 */
/* ========================================================================= */

/*
 * Chuyển sang bước @p step: cập nhật thanh tiến trình, đổi trang con trong stack, gọi
 * step_xxx_enter để bước đó làm mới dữ liệu, rồi vẽ lại tóm tắt.
 * Rời bước thanh toán thì gọi step_payment_leave để dừng đồng hồ đếm ngược giữ ghế.
 * Bước 5 (Hoàn tất) ẩn cột tóm tắt vì vé đã hiện đầy đủ ở giữa; bước này không có
 * hàm enter mà được dựng bởi step_done_show khi thanh toán thành công.
 */
void booking_go(App *app, BookingStep step) {
    if (flow.current == STEP_PAYMENT && step != STEP_PAYMENT) step_payment_leave();
    flow.current = step;
    update_stepper();
    gtk_stack_set_visible_child_name(GTK_STACK(flow.stack), STEP_NAMES[step]);
    gtk_widget_set_visible(flow.sidebar, step != STEP_DONE);

    switch (step) {
    case STEP_FLIGHT:     step_flight_enter(app); break;
    case STEP_PASSENGERS: step_passengers_enter(app); break;
    case STEP_SEATS:      step_seats_enter(app); break;
    case STEP_PAYMENT:    step_payment_enter(app); break;
    default: break;
    }
    booking_refresh_summary();
}

/*
 * Bắt đầu đơn mới (gọi từ nút "Chọn" ở trang kết quả tìm chuyến):
 *   1. Nhả ghế của đơn cũ nếu đang giữ mà chưa trả tiền.
 *   2. Tạo đơn mới với số khách/hạng ghế đã chụp lúc bấm Tìm (app->last_search).
 *   3. Mở trang đặt vé ở bước 1 (lúc này đang hiện "Đang tải...").
 *   4. Gửi SEAT_MAP_GET cho mọi chặng; on_seat_map_reply điền dữ liệu khi có phản hồi.
 */
void booking_start(App *app, const char *flight_id, const char *return_flight_id) {
    booking_release_hold(app); /* đơn cũ chưa thanh toán thì trả ghế lại */
    draft_reset(flight_id, return_flight_id, app->last_search.adults, app->last_search.children,
                app->last_search.infants, app->last_search.flight_class);
    app_show_page(app, PAGE_BOOKING);
    booking_go(app, STEP_FLIGHT);
    for (int l = 0; l < g_booking.leg_count; l++) booking_reload_seat_map(app, l); /* tải thông tin mọi chặng */
    app_set_status(app, "Đang tải thông tin chuyến bay...");
}

/* Bọc mỗi bước trong một GtkScrolledWindow để trang dài vẫn cuộn được.
 * Hàng nút cuối bước (.step-actions) được tách ra khỏi vùng cuộn và ghim ở đáy cột,
 * để nút "Tiếp tục" luôn nhìn thấy mà không phải cuộn xuống. */
static void add_step(BookingStep step, GtkWidget *content) {
    /* Quy ước: hàng nút (nếu có) là con CUỐI CÙNG của nội dung bước, mang lớp "step-actions". */
    GtkWidget *actions = gtk_widget_get_last_child(content);
    if (actions && gtk_widget_has_css_class(actions, "step-actions")) {
        /* Giữ thêm một tham chiếu trước khi gỡ, nếu không gtk_box_remove sẽ hủy widget. */
        g_object_ref(actions);
        gtk_box_remove(GTK_BOX(content), actions);
    } else {
        actions = NULL;
    }

    GtkWidget *scroll = gtk_scrolled_window_new();
    /* Chỉ cuộn dọc khi cần; không cuộn ngang (nội dung co theo bề rộng cột). */
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), content);

    GtkWidget *column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(column), scroll);
    if (actions) {
        gtk_widget_add_css_class(actions, "step-actions-sticky");
        gtk_box_append(GTK_BOX(column), actions);
        g_object_unref(actions);  /* column đã giữ tham chiếu, trả lại tham chiếu tạm ở trên. */
    }
    gtk_stack_add_named(GTK_STACK(flow.stack), column, STEP_NAMES[step]);
}

/*
 * Dựng trang đặt vé một lần lúc khởi động (main.c thêm vào stack chính với tên PAGE_BOOKING):
 *   thanh tiến trình ở trên; bên dưới là hai cột: stack 5 bước (giãn ngang) | cột tóm tắt
 *   rộng cố định 320 px.
 * Mỗi bước được dựng sẵn bằng step_xxx_new; nội dung thật được nạp khi vào bước (enter).
 */
GtkWidget *booking_page_new(App *app) {
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_add_css_class(page, "booking-page");
    gtk_box_append(GTK_BOX(page), stepper_new());

    GtkWidget *columns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
    gtk_widget_set_vexpand(columns, TRUE);

    flow.stack = gtk_stack_new();
    gtk_widget_set_hexpand(flow.stack, TRUE);
    gtk_stack_set_transition_type(GTK_STACK(flow.stack), ui_animations_enabled()
        ? GTK_STACK_TRANSITION_TYPE_CROSSFADE : GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_stack_set_transition_duration(GTK_STACK(flow.stack), 200);
    add_step(STEP_FLIGHT, step_flight_new(app));
    add_step(STEP_PASSENGERS, step_passengers_new(app));
    add_step(STEP_SEATS, step_seats_new(app));
    add_step(STEP_PAYMENT, step_payment_new(app));
    add_step(STEP_DONE, step_done_new(app));
    gtk_box_append(GTK_BOX(columns), flow.stack);

    flow.sidebar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(flow.sidebar, 320, -1);
    flow.summary = ui_card("summary-card", 10);
    gtk_widget_set_valign(flow.summary, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(flow.sidebar), flow.summary);
    gtk_box_append(GTK_BOX(columns), flow.sidebar);

    gtk_box_append(GTK_BOX(page), columns);
    flow.current = STEP_FLIGHT;
    update_stepper();
    booking_refresh_summary();
    return page;
}
