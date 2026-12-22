/**
 * @file flights_page.c
 * @brief Kết quả tìm chuyến: FLIGHT_SEARCH, lọc/sắp xếp tại client, FLIGHT_COMPARE.
 *
 * Mỗi dòng kết quả (GtkListBoxRow) lưu dữ liệu để lọc/sắp xếp bằng g_object_set_data:
 *   "flight-id" (chuỗi), "airline" (chuỗi), "price-k" (giá / 1000), "duration" (phút),
 *   "dep-minute" (giờ đi tính bằng phút trong ngày).
 *
 * Khứ hồi chọn trong HAI lượt trên cùng trang này (không cần message mới):
 *   lượt 1: FLIGHT_SEARCH  from -> to,  ngày đi   -> người dùng chọn chuyến đi (lưu lại)
 *   lượt 2: FLIGHT_SEARCH  to -> from,  ngày về   -> người dùng chọn chuyến về
 *           -> booking_start(chuyến đi, chuyến về)
 * Ở lượt 2, chuyến cất cánh trước khi chuyến đi hạ cánh bị khóa (server cũng từ chối).
 *
 * Lọc/sắp xếp làm hoàn toàn ở client: server trả cả danh sách một lần; GtkListBox gọi
 * row_visible (lọc) và row_compare (sắp xếp) cho từng dòng mỗi khi refilter() được gọi,
 * nên đổi bộ lọc không cần gửi request mới.
 *
 * Giao tiếp với server (mỗi lần gọi net_request là một khung REQUEST 32 byte gửi qua gateway):
 *
 *   MSG_FLIGHT_SEARCH  gửi {departureCity, arrivalCity, flightDate, [returnDate], class,
 *                           adults, children, infants}
 *                      nhận {data:[{flightId, flightNumber, airline, departureCity, arrivalCity,
 *                            departureTime, arrivalTime, durationMinutes, class, basePrice,
 *                            totalPrice, seatsLeft}]}                -> on_search_reply
 *   MSG_FLIGHT_COMPARE gửi {class, flightIds:[số, ...]} (2-4 chuyến)
 *                      nhận {data:[{flightId, airline, ..., economyPrice, businessPrice,
 *                            firstPrice, checkedBaggageKg, changeFee, cancelFee}]} -> on_compare_reply
 *
 * net_request chỉ xếp việc vào hàng đợi rồi trả về ngay (giao diện không bị đứng khi chờ mạng);
 * luồng mạng gửi/nhận, rồi on_*_reply được gọi lại trên main thread nên sửa widget trực tiếp được.
 * Phía server: native_flight.go (backend/internal/infra/bridge/handlers).
 *
 * Từ trang này sang đặt vé: flightId (chuỗi, do server cấp) được gắn vào nút giá; bấm nút ->
 * on_choose_flight -> booking_start(id) -> luồng đặt vé gửi SEAT_MAP_GET / BOOKING_CREATE với id đó.
 */
#include "pages/flights_page.h"     /* flights_page_new, flights_page_search */

#include <stdlib.h>                 /* atoi: đổi "08"/"30" (giờ/phút) sang số */
#include <string.h>                 /* memset: xóa hành trình cũ */

#include "booking/booking_flow.h"   /* booking_start: bắt đầu đặt vé khi chọn chuyến */
#include "net/protocol.h"           /* MSG_FLIGHT_SEARCH, MSG_FLIGHT_COMPARE */
#include "net/request.h"            /* net_request */
#include "pages/home_page.h"        /* home_page_selected_class, home_page_focus_search */
#include "ui/widgets.h"             /* ui_label, ui_button, ui_card, ui_icon, ui_icon_text, ui_picture, ... */
#include "util/format.h"            /* fmt_time, fmt_money, fmt_duration, fmt_date_long, fmt_class_name */
#include "util/json_util.h"         /* json_begin/add/finish, json_parse_object, json_str/int/arr */

/* Widget + trạng thái của trang kết quả (fp = flights page). */
static struct {
    /* Thanh thông tin hành trình (dưới banner, giống FlightHeader của web) */
    GtkWidget *bar_route, *bar_cities, *bar_date, *bar_pax, *bar_class;
    GtkWidget *results;      /**< GtkListBox */
    GtkWidget *placeholder;  /**< nhãn khi danh sách rỗng */
    GtkWidget *count;        /**< "6 chuyến bay" */
    GtkWidget *error;        /**< nhãn lỗi đỏ (lỗi mạng / server trả lỗi), ẩn khi không có lỗi */
    GtkWidget *sort;         /**< GtkDropDown */
    GtkWidget *time_radios[4];  /**< "Tất cả / Sáng / Chiều / Tối", cùng một nhóm radio */
    int time_mode;           /**< TIME_ALL / TIME_MORNING / ... (radio đang chọn) */
    GtkWidget *min_price, *max_price;  /**< ngân sách, đơn vị nghìn đồng (so với "price-k") */
    GtkWidget *airlines;     /**< hộp các checkbox hãng */
    /* compare_button: "So sánh n chuyến đã chọn", chỉ bật khi n = 2..4;
     * compare_box: nơi vẽ các thẻ so sánh khi có phản hồi FLIGHT_COMPARE. */
    GtkWidget *compare_button, *compare_box;
    guint compare_selected;     /**< số ô "So sánh chuyến này" đang tích */
    GtkWidget *bar_date_caption;  /**< "Chuyến đi" / "Chuyến về" trên thanh hành trình */
    GtkWidget *leg_banner, *leg_text, *leg_change;  /**< dải hướng dẫn khứ hồi + nút đổi chuyến đi */

    /** Hành trình của lần tìm gần nhất (giữ lại để tìm lượt 2 cho khứ hồi). */
    struct {
        char from[8], to[8], date[11], return_date[11];  /**< return_date rỗng = một chiều */
        char from_name[128], to_name[128];               /**< chữ trong ô Từ/Đến, vd "Ha Noi (HAN)" */
        int leg;                                         /**< 0 = đang chọn chuyến đi, 1 = chuyến về */
        char out_id[24];                                 /**< chuyến đi đã chọn */
        char out_arrival[40];                            /**< giờ hạ cánh của chuyến đi (ISO-8601) */
        char out_text[200];                              /**< mô tả ngắn chuyến đi để hiện ở lượt 2 */
    } trip;
} fp;

/* Thứ tự phải khớp các mục của ô "Sắp xếp theo" và các nút radio "Giờ khởi hành". */
enum { SORT_PRICE, SORT_DURATION, SORT_EARLY, SORT_LATE };
enum { TIME_ALL, TIME_MORNING, TIME_AFTERNOON, TIME_EVENING };

/* Đọc số nguyên đã gắn vào dòng bằng GINT_TO_POINTER (xem add_flight_row). */
#define ROW_INT(row, key) GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), key))

/* ========================================================================= */
/* Lọc và sắp xếp                                                             */
/* ========================================================================= */

/*
 * Hãng @p airline có đang được tích trong bộ lọc không. Không tìm thấy ô (hãng chưa có
 * trong bộ lọc) thì coi như được hiện.
 *
 * Tham số: airline - tên hãng gắn trên dòng kết quả.
 * Kết quả: TRUE nếu được hiện.
 * Mỗi ô tích mang tên hãng trong dữ liệu "airline" (gắn ở add_airline_filter), nên chỉ cần
 * duyệt con của hộp fp.airlines và so chuỗi.
 */
static gboolean airline_checked(const char *airline) {
    for (GtkWidget *c = gtk_widget_get_first_child(fp.airlines); c; c = gtk_widget_get_next_sibling(c))
        if (g_strcmp0(g_object_get_data(G_OBJECT(c), "airline"), airline) == 0)
            return gtk_check_button_get_active(GTK_CHECK_BUTTON(c));
    return TRUE;
}

/* Hàm lọc của GtkListBox: TRUE = hiện dòng. Dòng phải thỏa CẢ BA điều kiện: giá trong
 * khoảng ngân sách (nghìn đồng), hãng đang tích, giờ khởi hành thuộc khung đang chọn.
 * GtkListBox tự gọi hàm này cho từng dòng (sau gtk_list_box_invalidate_filter); dòng bị
 * lọc chỉ bị ẩn, không bị xóa, nên nới bộ lọc là hiện lại ngay. data không dùng. */
static gboolean row_visible(GtkListBoxRow *row, gpointer data) {
    (void)data;
    int price_k = ROW_INT(row, "price-k");
    int min_k = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(fp.min_price));
    int max_k = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(fp.max_price));
    if (price_k < min_k || price_k > max_k) return FALSE;
    if (!airline_checked(g_object_get_data(G_OBJECT(row), "airline"))) return FALSE;

    int hour = ROW_INT(row, "dep-minute") / 60;
    switch (fp.time_mode) {
    case TIME_MORNING:   return hour < 12;
    case TIME_AFTERNOON: return hour >= 12 && hour < 18;
    case TIME_EVENING:   return hour >= 18;
    default:             return TRUE;
    }
}

/* Hàm sắp xếp của GtkListBox: âm nếu a đứng trước b. Chọn khóa theo ô "Sắp xếp theo";
 * "muộn nhất" dùng cùng khóa giờ đi nhưng đảo dấu. (x > y) - (x < y) trả -1/0/1 mà không
 * bị tràn số như phép x - y. */
static int row_compare(GtkListBoxRow *a, GtkListBoxRow *b, gpointer data) {
    (void)data;
    const char *key = "price-k";
    int sign = 1;
    switch (gtk_drop_down_get_selected(GTK_DROP_DOWN(fp.sort))) {
    case SORT_DURATION: key = "duration"; break;
    case SORT_EARLY:    key = "dep-minute"; break;
    case SORT_LATE:     key = "dep-minute"; sign = -1; break;
    default: break;
    }
    int x = ROW_INT(a, key), y = ROW_INT(b, key);
    return sign * ((x > y) - (x < y));
}

/* Yêu cầu GtkListBox chạy lại hàm lọc và hàm sắp xếp cho mọi dòng. */
static void refilter(void) {
    gtk_list_box_invalidate_filter(GTK_LIST_BOX(fp.results));
    gtk_list_box_invalidate_sort(GTK_LIST_BOX(fp.results));
}

/* Hai dạng callback (tín hiệu thường / "notify::thuộc tính") cùng chỉ gọi refilter. */
static void on_filter_changed(GtkWidget *widget, gpointer data) { (void)widget; (void)data; refilter(); }
static void on_filter_notify(GObject *obj, GParamSpec *pspec, gpointer data) { (void)obj; (void)pspec; (void)data; refilter(); }

/* ========================================================================= */
/* So sánh chuyến                                                             */
/* ========================================================================= */

/* Nút "So sánh n chuyến": chỉ bật khi chọn 2–4 chuyến. */
static void update_compare_button(void) {
    char *text = g_strdup_printf("So sánh %u chuyến đã chọn", fp.compare_selected);
    gtk_button_set_label(GTK_BUTTON(fp.compare_button), text);
    g_free(text);
    gtk_widget_set_sensitive(fp.compare_button, fp.compare_selected >= 2 && fp.compare_selected <= 4);
}

/* Tích/bỏ tích "So sánh chuyến này": đếm số chuyến đang được chọn. */
static void on_compare_toggled(GtkCheckButton *check, gpointer data) {
    (void)data;
    if (gtk_check_button_get_active(check)) fp.compare_selected++;
    else if (fp.compare_selected > 0) fp.compare_selected--;
    update_compare_button();
}

/*
 * Nhận MSG_FLIGHT_COMPARE: {data:[chuyến, ...]} → mỗi chuyến một thẻ đặt cạnh nhau, gồm
 * giờ, thời lượng, giá ba hạng ghế, hành lý và phí đổi/hủy.
 *
 * Tham số: reply - phản hồi đã được luồng mạng nhận và đưa về main thread:
 *            reply->error  : khác NULL khi lỗi mạng (khi đó không có status/body);
 *            reply->status : mã kết quả của server (0 = thành công, vd 400 khi flightIds sai);
 *            reply->body   : payload JSON.
 * Hành lý, phí đổi/hủy là của hạng ghế đang tìm (server lọc theo "class" trong request).
 */
static void on_compare_reply(App *app, const NetReply *reply) {
    (void)app;
    ui_clear_box(fp.compare_box);
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        gtk_box_append(GTK_BOX(fp.compare_box), ui_label(msg, "form-error"));
        g_free(msg);
        return;
    }
    /* parser sở hữu toàn bộ cây JSON: obj, items, f bên dưới chỉ hợp lệ tới g_object_unref cuối hàm. */
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    JsonArray *items = json_arr(obj, "data");

    gtk_box_append(GTK_BOX(fp.compare_box), ui_label("So sánh chuyến bay", "compare-title"));
    GtkWidget *cards = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_append(GTK_BOX(fp.compare_box), cards);
    for (guint i = 0; items && i < json_array_get_length(items); i++) {
        JsonObject *f = json_array_get_object_element(items, i);
        GtkWidget *card = ui_card("compare-card", 7);
        gtk_widget_set_hexpand(card, TRUE);
        gtk_box_append(GTK_BOX(cards), card);

        gtk_box_append(GTK_BOX(card), ui_label(json_str(f, "airline"), "compare-airline"));
        char *dep = fmt_time(json_str(f, "departureTime"), "%H:%M");
        char *arr = fmt_time(json_str(f, "arrivalTime"), "%H:%M");
        char *line = g_strdup_printf("%s  →  %s", dep, arr);
        gtk_box_append(GTK_BOX(card), ui_label(line, "compare-route"));
        g_free(line); g_free(dep); g_free(arr);
        char *duration = fmt_duration((int)json_int(f, "durationMinutes"));
        gtk_box_append(GTK_BOX(card), ui_label(duration, "muted"));
        g_free(duration);
        gtk_box_append(GTK_BOX(card), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

        const char *names[] = {"Phổ thông", "Thương gia", "Hạng nhất"};
        const char *keys[] = {"economyPrice", "businessPrice", "firstPrice"};
        for (int j = 0; j < 3; j++) {
            char *price = fmt_money(json_int(f, keys[j]));
            gtk_box_append(GTK_BOX(card), ui_key_value(names[j], price, j == 0 ? "compare-price" : "compare-value", NULL));
            g_free(price);
        }
        gtk_box_append(GTK_BOX(card), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        char *bag = g_strdup_printf("%" G_GINT64_FORMAT " kg", json_int(f, "checkedBaggageKg"));
        char *change = fmt_money(json_int(f, "changeFee"));
        char *cancel = fmt_money(json_int(f, "cancelFee"));
        gtk_box_append(GTK_BOX(card), ui_key_value("Hành lý ký gửi", bag, "compare-value", NULL));
        gtk_box_append(GTK_BOX(card), ui_key_value("Phí đổi vé", change, "compare-value", NULL));
        gtk_box_append(GTK_BOX(card), ui_key_value("Phí hủy vé", cancel, "compare-value", NULL));
        g_free(bag); g_free(change); g_free(cancel);
    }
    if (parser) g_object_unref(parser);
}

/* Bấm "So sánh": gom flightId của các dòng đang tích thành mảng số rồi gửi
 * MSG_FLIGHT_COMPARE {class, flightIds:[...]}. Duyệt con của GtkListBox; dòng nào không
 * gắn "compare-check" (vd. placeholder) thì bỏ qua.
 * flightId lưu trên dòng là chuỗi ("979") nhưng phải gửi dạng SỐ: server giải mã flightIds
 * thành []int64, mảng chuỗi sẽ bị từ chối (400). Vì vậy đổi bằng g_ascii_strtoll.
 * Dòng đang bị bộ lọc ẩn mà vẫn tích thì vẫn được tính. */
static void on_compare_clicked(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    JsonBuilder *b = json_begin();
    json_add_str(b, "class", app->last_search.flight_class);
    json_builder_set_member_name(b, "flightIds");
    json_builder_begin_array(b);
    for (GtkWidget *row = gtk_widget_get_first_child(fp.results); row; row = gtk_widget_get_next_sibling(row)) {
        GtkWidget *check = g_object_get_data(G_OBJECT(row), "compare-check");
        if (check && gtk_check_button_get_active(GTK_CHECK_BUTTON(check)))
            json_builder_add_int_value(b, g_ascii_strtoll(g_object_get_data(G_OBJECT(row), "flight-id"), NULL, 10));
    }
    json_builder_end_array(b);
    ui_clear_box(fp.compare_box);
    gtk_box_append(GTK_BOX(fp.compare_box), ui_label("Đang so sánh...", "muted"));
    net_request(app, MSG_FLIGHT_COMPARE, json_finish(b), on_compare_reply);
}

/* ========================================================================= */
/* Danh sách kết quả                                                          */
/* ========================================================================= */

static void search_leg(App *app);  /* định nghĩa ở dưới; on_choose_flight cần gọi trước */

/*
 * Bấm nút giá trên một chuyến: một chiều → đặt vé ngay; khứ hồi lượt 1 → nhớ chuyến đi và
 * tìm chiều về; khứ hồi lượt 2 → đặt vé với cả hai chuyến.
 *
 * Tham số: button - nút giá; mang dữ liệu "flight-id" (và "arrival", "summary" ở lượt 1)
 *                   gắn trong add_flight_row.
 *          data   - App*.
 * booking_start chép id vào bản nháp đơn (g_booking) và gửi SEAT_MAP_GET cho từng chặng;
 * từ đây trang đặt vé dùng id này cho mọi request.
 */
static void on_choose_flight(GtkButton *button, gpointer data) {
    App *app = data;
    const char *id = g_object_get_data(G_OBJECT(button), "flight-id");
    if (!*fp.trip.return_date) {                 /* một chiều */
        booking_start(app, id, NULL);
    } else if (fp.trip.leg == 0) {               /* khứ hồi, lượt 1: nhớ chuyến đi rồi tìm chiều về */
        g_strlcpy(fp.trip.out_id, id, sizeof fp.trip.out_id);
        g_strlcpy(fp.trip.out_arrival, g_object_get_data(G_OBJECT(button), "arrival"), sizeof fp.trip.out_arrival);
        g_strlcpy(fp.trip.out_text, g_object_get_data(G_OBJECT(button), "summary"), sizeof fp.trip.out_text);
        fp.trip.leg = 1;
        search_leg(app);
    } else {                                     /* khứ hồi, lượt 2: đủ hai chuyến, vào luồng đặt vé */
        booking_start(app, fp.trip.out_id, id);
    }
}

/* Nút "Đổi chuyến đi" ở lượt 2: quay về danh sách chuyến đi. */
static void on_change_outbound(GtkButton *button, gpointer app) {
    (void)button;
    fp.trip.leg = 0;
    search_leg(app);
}

/* Xóa kết quả cũ trước mỗi lần tìm: các dòng, các ô lọc hãng, khung so sánh. */
static void clear_results(void) {
    /* Placeholder cũng là con của GtkListBox nên chỉ xóa các GtkListBoxRow. */
    GtkWidget *child = gtk_widget_get_first_child(fp.results);
    while (child) {
        /* Lấy anh em kế tiếp TRƯỚC khi gỡ, vì child bị hủy ngay khi gỡ khỏi danh sách. */
        GtkWidget *next = gtk_widget_get_next_sibling(child);
        if (GTK_IS_LIST_BOX_ROW(child)) gtk_list_box_remove(GTK_LIST_BOX(fp.results), child);
        child = next;
    }
    ui_clear_box(fp.airlines);
    ui_clear_box(fp.compare_box);
    fp.compare_selected = 0;
    update_compare_button();
}

/* Giờ + mã sân bay xếp dọc, căn giữa (cột hai đầu của thẻ chuyến bay). */
static GtkWidget *time_block(const char *time, const char *code) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *t = ui_label(time, "flight-time");
    GtkWidget *c = ui_label(code, "flight-code");
    gtk_label_set_xalign(GTK_LABEL(t), 0.5);
    gtk_label_set_xalign(GTK_LABEL(c), 0.5);
    gtk_box_append(GTK_BOX(box), t);
    gtk_box_append(GTK_BOX(box), c);
    return box;
}

/*
 * Thẻ chuyến bay giống FlightCard của bản web:
 *   06:00  ─────── » ───────  08:05     ┌ Phổ thông ─────┐ (Còn 5 ghế)
 *    HAN                       SGN      │ 1.850.000 VND  │
 *   • Thời gian bay dự kiến: 2 giờ 5 phút   • Số hiệu: VN201      └────────────────┘
 *   Vietnam Airlines · Rẻ nhất                                    ☐ So sánh
 *
 * Tham số: app    - App* (đọc hạng ghế của lần tìm, truyền cho callback nút giá).
 *          f      - một phần tử của mảng "data" trong phản hồi FLIGHT_SEARCH; chỉ đọc
 *                   trong hàm này (thuộc parser của on_search_reply), mọi chuỗi cần giữ lâu
 *                   đều được g_strdup ra.
 *          badges - các nhãn nổi bật ngăn cách bằng '|', vd "Rẻ nhất|Nhanh nhất|"; NULL/"" = không có.
 * Kết quả: thêm một GtkListBoxRow vào fp.results.
 */
static void add_flight_row(App *app, JsonObject *f, const char *badges) {
    const char *id = json_str(f, "flightId");
    /* totalPrice: tổng tiền cho TẤT CẢ hành khách của lần tìm (server đã nhân theo số khách). */
    gint64 price = json_int(f, "totalPrice");
    int duration = (int)json_int(f, "durationMinutes");
    int seats_left = (int)json_int(f, "seatsLeft");

    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);  /* chỉ nút giá mới bấm được */
    GtkWidget *layout = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);

    /* ---- Bên trái: hành trình ---- */
    GtkWidget *info = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_hexpand(info, TRUE);
    char *dep = fmt_time(json_str(f, "departureTime"), "%H:%M");
    char *arr = fmt_time(json_str(f, "arrivalTime"), "%H:%M");
    GtkWidget *times = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_box_append(GTK_BOX(times), time_block(dep, json_str(f, "departureCity")));
    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_hexpand(line, TRUE);
    gtk_widget_set_valign(line, GTK_ALIGN_START);
    gtk_widget_set_margin_top(line, 12);
    GtkWidget *left_rule = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    GtkWidget *right_rule = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_set_hexpand(left_rule, TRUE);
    gtk_widget_set_hexpand(right_rule, TRUE);
    gtk_widget_set_valign(left_rule, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(right_rule, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(line), left_rule);
    gtk_box_append(GTK_BOX(line), ui_icon("chevrons-right", FALSE));
    gtk_box_append(GTK_BOX(line), right_rule);
    gtk_box_append(GTK_BOX(times), line);
    gtk_box_append(GTK_BOX(times), time_block(arr, json_str(f, "arrivalCity")));
    gtk_box_append(GTK_BOX(info), times);
    g_free(dep);
    g_free(arr);

    char *dur = fmt_duration(duration);
    char *meta = g_strdup_printf("•  Thời gian bay dự kiến: %s        •  Số hiệu: %s", dur, json_str(f, "flightNumber"));
    gtk_box_append(GTK_BOX(info), ui_label(meta, "flight-meta"));
    g_free(meta);
    g_free(dur);

    GtkWidget *tags = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(tags), ui_icon_text("plane", FALSE, json_str(f, "airline"), "flight-airline"));
    if (badges && *badges) {
        char **list = g_strsplit(badges, "|", -1);
        for (int i = 0; list[i]; i++)
            if (*list[i]) gtk_box_append(GTK_BOX(tags), ui_label(list[i], "chip-success"));
        g_strfreev(list);
    }
    gtk_box_append(GTK_BOX(info), tags);
    gtk_box_append(GTK_BOX(layout), info);

    /* ---- Bên phải: nút giá (bấm để đặt) + so sánh ----
     * GtkOverlay đặt nhãn "Còn n ghế" nổi lên góc phải trên của nút giá. */
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_valign(actions, GTK_ALIGN_CENTER);
    gtk_widget_set_size_request(actions, 190, -1);

    GtkWidget *price_overlay = gtk_overlay_new();
    GtkWidget *choose = gtk_button_new();
    gtk_widget_add_css_class(choose, "fare-button");
    GtkWidget *fare = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *fare_class = ui_label(fmt_class_name(app->last_search.flight_class), "fare-class");
    char *money = fmt_money(price);
    GtkWidget *fare_price = ui_label(money, "fare-price");
    gtk_label_set_xalign(GTK_LABEL(fare_class), 0.5);
    gtk_label_set_xalign(GTK_LABEL(fare_price), 0.5);
    gtk_box_append(GTK_BOX(fare), fare_class);
    gtk_box_append(GTK_BOX(fare), fare_price);
    gtk_button_set_child(GTK_BUTTON(choose), fare);
    gtk_widget_set_tooltip_text(choose, "Tổng giá cho tất cả hành khách. Bấm để đặt vé.");
    /* Bản sao flightId gắn vào nút; tự g_free khi nút bị hủy (lúc tìm lại). */
    g_object_set_data_full(G_OBJECT(choose), "flight-id", g_strdup(id), g_free);
    g_signal_connect(choose, "clicked", G_CALLBACK(on_choose_flight), app);

    if (*fp.trip.return_date && fp.trip.leg == 0) {
        /* Khứ hồi lượt 1: lưu sẵn giờ hạ cánh + mô tả để dùng ở lượt 2. */
        char *d = fmt_time(json_str(f, "departureTime"), "%H:%M %d/%m");
        char *a = fmt_time(json_str(f, "arrivalTime"), "%H:%M");
        char *summary = g_strdup_printf("%s · %s → %s · %s – %s · %s", json_str(f, "flightNumber"),
                                        json_str(f, "departureCity"), json_str(f, "arrivalCity"), d, a, money);
        g_object_set_data_full(G_OBJECT(choose), "arrival", g_strdup(json_str(f, "arrivalTime")), g_free);
        g_object_set_data_full(G_OBJECT(choose), "summary", summary, g_free);
        g_free(d);
        g_free(a);
        gtk_widget_set_tooltip_text(choose, "Tổng giá chiều đi cho tất cả hành khách. Bấm để chọn chuyến đi, sau đó chọn chuyến về.");
    } else if (*fp.trip.return_date) {
        /* Khứ hồi lượt 2: chuyến về phải cất cánh SAU khi chuyến đi hạ cánh. */
        GDateTime *out_arr = g_date_time_new_from_iso8601(fp.trip.out_arrival, NULL);
        GDateTime *dep_time = g_date_time_new_from_iso8601(json_str(f, "departureTime"), NULL);
        /* compare <= 0: cất cánh trước hoặc đúng lúc chuyến đi hạ cánh → khóa nút. */
        if (out_arr && dep_time && g_date_time_compare(dep_time, out_arr) <= 0) {
            gtk_widget_set_sensitive(choose, FALSE);
            gtk_widget_set_tooltip_text(choose, "Chuyến này cất cánh trước khi chuyến đi của bạn hạ cánh.");
        } else {
            gtk_widget_set_tooltip_text(choose, "Tổng giá chiều về cho tất cả hành khách. Bấm để chọn chuyến về và đặt vé.");
        }
        if (out_arr) g_date_time_unref(out_arr);
        if (dep_time) g_date_time_unref(dep_time);
    }
    gtk_overlay_set_child(GTK_OVERLAY(price_overlay), choose);
    if (seats_left > 0) {
        char *seats = g_strdup_printf("Còn %d ghế", seats_left);
        GtkWidget *badge = ui_label(seats, "seats-badge");
        gtk_widget_set_halign(badge, GTK_ALIGN_END);
        gtk_widget_set_valign(badge, GTK_ALIGN_START);
        gtk_widget_set_can_target(badge, FALSE); /* bấm xuyên qua nhãn vào nút */
        gtk_overlay_add_overlay(GTK_OVERLAY(price_overlay), badge);
        g_free(seats);
    }
    gtk_box_append(GTK_BOX(actions), price_overlay);
    g_free(money);

    GtkWidget *check = gtk_check_button_new_with_label("So sánh chuyến này");
    g_signal_connect(check, "toggled", G_CALLBACK(on_compare_toggled), NULL);
    gtk_widget_set_halign(check, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(actions), check);
    gtk_box_append(GTK_BOX(layout), actions);

    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), layout);
    /* Gắn dữ liệu cho lọc/sắp xếp/so sánh (xem mô tả ở đầu file). Số nguyên được nhét thẳng
     * vào con trỏ bằng GINT_TO_POINTER nên không cần cấp phát; giá chia 1000 cho vừa int. */
    g_object_set_data(G_OBJECT(row), "compare-check", check);
    g_object_set_data_full(G_OBJECT(row), "flight-id", g_strdup(id), g_free);
    g_object_set_data_full(G_OBJECT(row), "airline", g_strdup(json_str(f, "airline")), g_free);
    g_object_set_data(G_OBJECT(row), "price-k", GINT_TO_POINTER((int)(price / 1000)));
    g_object_set_data(G_OBJECT(row), "duration", GINT_TO_POINTER(duration));
    /* Giờ đi theo giờ Việt Nam, đổi ra phút trong ngày để lọc theo buổi và sắp xếp. */
    char *hour = fmt_time(json_str(f, "departureTime"), "%H");
    char *minute = fmt_time(json_str(f, "departureTime"), "%M");
    g_object_set_data(G_OBJECT(row), "dep-minute", GINT_TO_POINTER(atoi(hour) * 60 + atoi(minute)));
    gtk_list_box_append(GTK_LIST_BOX(fp.results), row);

    g_free(hour);
    g_free(minute);
}

/* Thêm ô tích cho hãng @p airline vào bộ lọc nếu chưa có (mặc định tích). Danh sách hãng
 * vì thế được dựng từ chính kết quả tìm kiếm. */
static void add_airline_filter(const char *airline) {
    for (GtkWidget *c = gtk_widget_get_first_child(fp.airlines); c; c = gtk_widget_get_next_sibling(c))
        if (g_strcmp0(g_object_get_data(G_OBJECT(c), "airline"), airline) == 0) return;
    GtkWidget *check = gtk_check_button_new_with_label(airline);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(check), TRUE);
    g_object_set_data_full(G_OBJECT(check), "airline", g_strdup(airline), g_free);
    g_signal_connect(check, "toggled", G_CALLBACK(on_filter_changed), NULL);
    gtk_box_append(GTK_BOX(fp.airlines), check);
}

/*
 * Nhận MSG_FLIGHT_SEARCH: {data:[chuyến, ...]}. Gắn nhãn nổi bật, thêm từng dòng, cập nhật
 * số chuyến và bộ lọc hãng, rồi lọc/sắp xếp theo cài đặt hiện tại.
 *
 * Tham số: reply - phản hồi (error = lỗi mạng, status = mã lỗi server, body = JSON).
 * Lỗi thường gặp: status 400 với message là tên trường sai ("flightDate", "arrivalCity"...).
 * fmt_reply_error tra bảng dịch trong util/format.c; mã chưa có trong bảng (như các tên trường
 * này) thì hiện nguyên mã trên nhãn lỗi.
 * Danh sách cũ đã bị xóa ở search_leg lúc gửi, nên ở đây chỉ việc thêm dòng mới.
 */
static void on_search_reply(App *app, const NetReply *reply) {
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        app_set_inline_error(fp.error, msg);
        gtk_label_set_text(GTK_LABEL(fp.placeholder), "Không tải được danh sách chuyến bay.");
        app_set_status(app, msg);
        g_free(msg);
        return;
    }
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    JsonArray *items = json_arr(obj, "data");
    guint count = items ? json_array_get_length(items) : 0;

    /* Khứ hồi: bỏ qua phản hồi của lượt cũ (vd danh sách chiều đi về muộn khi đã sang lượt chiều về).
     * Xảy ra khi người dùng chuyển lượt (chọn chuyến đi, hoặc bấm "Đổi chuyến đi") lúc request
     * trước chưa có phản hồi: phản hồi đó vẫn tới sau. Nhận ra bằng sân bay đi của chuyến đầu
     * tiên: lượt đi phải bắt đầu từ fp.trip.from, lượt về từ fp.trip.to. */
    const char *expect_from = fp.trip.leg == 1 ? fp.trip.to : fp.trip.from;
    if (count > 0 && g_strcmp0(json_str(json_array_get_object_element(items, 0), "departureCity"), expect_from) != 0) {
        if (parser) g_object_unref(parser);
        return;
    }

    /* Tìm chuyến rẻ nhất / nhanh nhất / cân bằng nhất để gắn nhãn. */
    gint64 cheapest = G_MAXINT64;
    gint64 fastest = G_MAXINT64;
    guint best = 0;
    double best_score = G_MAXDOUBLE;
    for (guint i = 0; i < count; i++) {
        JsonObject *f = json_array_get_object_element(items, i);
        gint64 p = json_int(f, "totalPrice"), d = json_int(f, "durationMinutes");
        if (p < cheapest) cheapest = p;
        if (d < fastest) fastest = d;
        /* Điểm "cân bằng": 1 triệu đồng ~ 2 giờ bay; điểm thấp nhất là "Đáng chọn". */
        double score = (double)p / 1000000.0 + (double)d / 120.0;
        if (score < best_score) { best_score = score; best = i; }
    }
    for (guint i = 0; i < count; i++) {
        JsonObject *f = json_array_get_object_element(items, i);
        GString *badges = g_string_new(NULL);
        /* Nhãn ngăn cách bằng '|' để add_flight_row vẽ thành từng chip. */
        if (count > 1 && json_int(f, "totalPrice") == cheapest) g_string_append(badges, "Rẻ nhất|");
        if (count > 1 && json_int(f, "durationMinutes") == fastest) g_string_append(badges, "Nhanh nhất|");
        if (count > 2 && i == best) g_string_append(badges, "Đáng chọn");
        add_flight_row(app, f, badges->str);
        add_airline_filter(json_str(f, "airline"));
        g_string_free(badges, TRUE);
    }
    char *text = g_strdup_printf("%u chuyến bay", count);
    gtk_label_set_text(GTK_LABEL(fp.count), text);
    g_free(text);
    gtk_label_set_text(GTK_LABEL(fp.placeholder), "Không có chuyến bay phù hợp. Hãy đổi ngày hoặc điều chỉnh bộ lọc.");
    refilter();
    app_set_status(app, count ? "Đã tải danh sách chuyến bay từ server." : "Không có chuyến bay phù hợp.");
    if (parser) g_object_unref(parser);
}

/* "2026-12-24" -> "Thứ Năm, 24/12/2026" (theo fmt_date_long). Cần g_free. */
static char *long_day(const char *date) {
    /* Ghép giờ trưa giờ Việt Nam để tạo ISO hợp lệ: không lệch sang ngày khác khi quy đổi. */
    char *iso = g_strdup_printf("%sT12:00:00+07:00", date);
    char *day = fmt_date_long(iso);
    g_free(iso);
    return day;
}

/* Dải hướng dẫn khứ hồi phía trên danh sách: đang ở lượt nào, chuyến đi đã chọn. */
static void update_leg_banner(void) {
    gboolean round_trip = *fp.trip.return_date != '\0';
    gtk_widget_set_visible(fp.leg_banner, round_trip);
    if (!round_trip) return;
    char *text;
    if (fp.trip.leg == 0) {
        char *day = long_day(fp.trip.date);
        text = g_strdup_printf("Khứ hồi · Bước 1/2: chọn chuyến ĐI %s → %s, %s.", fp.trip.from, fp.trip.to, day);
        g_free(day);
    } else {
        char *day = long_day(fp.trip.return_date);
        text = g_strdup_printf("Khứ hồi · Bước 2/2: chọn chuyến VỀ %s → %s, %s.\nChuyến đi đã chọn: %s",
                               fp.trip.to, fp.trip.from, day, fp.trip.out_text);
        g_free(day);
    }
    gtk_label_set_text(GTK_LABEL(fp.leg_text), text);
    gtk_widget_set_visible(fp.leg_change, fp.trip.leg == 1);
    g_free(text);
}

/*
 * Gửi FLIGHT_SEARCH cho lượt hiện tại (fp.trip.leg) và cập nhật thanh hành trình.
 *
 * Lượt 0 (chuyến đi): from -> to, ngày đi. Lượt 1 (chuyến về): đảo from/to, ngày về.
 * Thứ tự: cập nhật thanh hành trình -> xóa kết quả cũ, hiện "Đang tìm..." -> chuyển sang trang
 * kết quả -> gửi request. Phản hồi về on_search_reply.
 */
static void search_leg(App *app) {
    gboolean back = fp.trip.leg == 1;
    const char *from = back ? fp.trip.to : fp.trip.from;
    const char *to = back ? fp.trip.from : fp.trip.to;
    const char *date = back ? fp.trip.return_date : fp.trip.date;

    /* Thanh thông tin hành trình: HAN ⋯⋯➜ SGN | thành phố | ngày | hành khách | hạng. */
    char *route = g_strdup_printf("%s   ⋯⋯⋯⋯⋯➜   %s", from, to);
    gtk_label_set_text(GTK_LABEL(fp.bar_route), route);
    g_free(route);
    char *cities = g_strdup_printf("%s\n%s", back ? fp.trip.to_name : fp.trip.from_name,
                                   back ? fp.trip.from_name : fp.trip.to_name);
    gtk_label_set_text(GTK_LABEL(fp.bar_cities), cities);
    g_free(cities);
    gtk_label_set_text(GTK_LABEL(fp.bar_date_caption), back ? "Chuyến về" : "Chuyến đi");
    char *day = long_day(date);
    gtk_label_set_text(GTK_LABEL(fp.bar_date), day);
    g_free(day);
    update_leg_banner();
    GString *pax = g_string_new(NULL);
    g_string_append_printf(pax, "%d người lớn", app->last_search.adults);
    if (app->last_search.children) g_string_append_printf(pax, ", %d trẻ em", app->last_search.children);
    if (app->last_search.infants) g_string_append_printf(pax, ", %d em bé", app->last_search.infants);
    gtk_label_set_text(GTK_LABEL(fp.bar_pax), pax->str);
    g_string_free(pax, TRUE);
    gtk_label_set_text(GTK_LABEL(fp.bar_class), fmt_class_name(app->last_search.flight_class));

    clear_results();
    app_set_inline_error(fp.error, NULL);
    gtk_label_set_text(GTK_LABEL(fp.placeholder), "Đang tìm chuyến bay...");
    gtk_label_set_text(GTK_LABEL(fp.count), "");
    app_show_page(app, PAGE_FLIGHTS);
    app_set_status(app, back ? "Đang tìm chuyến về..." : "Đang tìm chuyến bay...");

    JsonBuilder *b = json_begin();
    /* Payload MSG_FLIGHT_SEARCH: mã IATA đi/đến, ngày YYYY-MM-DD, hạng ghế và số khách
     * (server dùng số khách để tính totalPrice và kiểm tra còn đủ ghế). */
    json_add_str(b, "departureCity", from);
    json_add_str(b, "arrivalCity", to);
    json_add_str(b, "flightDate", date);
    /* Lượt 1 gửi kèm returnDate để server kiểm tra ngày về hợp lệ; lượt 2 là tìm một chiều. */
    if (!back && *fp.trip.return_date) json_add_str(b, "returnDate", fp.trip.return_date);
    json_add_str(b, "class", app->last_search.flight_class);
    json_add_int(b, "adults", app->last_search.adults);
    json_add_int(b, "children", app->last_search.children);
    json_add_int(b, "infants", app->last_search.infants);
    net_request(app, MSG_FLIGHT_SEARCH, json_finish(b), on_search_reply);
}

/*
 * Điểm vào từ form tìm kiếm ở trang chủ (đã kiểm tra hợp lệ ở đó).
 * Tham số: from/to - mã IATA; date - ngày đi YYYY-MM-DD; return_date - ngày về, NULL/"" =
 *          một chiều.
 * Chụp số khách và hạng ghế vào app->last_search (luồng đặt vé dùng lại), chụp hành trình
 * vào fp.trip (bắt đầu từ lượt 1), rồi tìm.
 */
void flights_page_search(App *app, const char *from, const char *to, const char *date, const char *return_date) {
    const char *flight_class = home_page_selected_class(app);
    app->last_search.adults = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->adults));
    app->last_search.children = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->children));
    app->last_search.infants = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->infants));
    g_strlcpy(app->last_search.flight_class, flight_class ? flight_class : "economy",
              sizeof app->last_search.flight_class);

    /* Chụp lại hành trình: lượt 2 của khứ hồi cần đảo chiều mà form trang chủ có thể đã bị sửa. */
    memset(&fp.trip, 0, sizeof fp.trip);
    g_strlcpy(fp.trip.from, from, sizeof fp.trip.from);
    g_strlcpy(fp.trip.to, to, sizeof fp.trip.to);
    g_strlcpy(fp.trip.date, date, sizeof fp.trip.date);
    g_strlcpy(fp.trip.return_date, return_date ? return_date : "", sizeof fp.trip.return_date);
    g_strlcpy(fp.trip.from_name, gtk_editable_get_text(GTK_EDITABLE(app->from)), sizeof fp.trip.from_name);
    g_strlcpy(fp.trip.to_name, gtk_editable_get_text(GTK_EDITABLE(app->to)), sizeof fp.trip.to_name);
    search_leg(app);
}

/* "Sửa tìm kiếm": về trang chủ, form vẫn giữ giá trị cũ. */
static void on_edit_search(GtkButton *button, gpointer data) {
    (void)button;
    home_page_focus_search(data);
}

/* ========================================================================= */
/* Dựng trang                                                                 */
/* ========================================================================= */

/* Chọn khung giờ (radio). Chỉ xử lý khi nút được BẬT để không lọc hai lần. */
static void on_time_toggled(GtkCheckButton *radio, gpointer data) {
    if (!gtk_check_button_get_active(radio)) return;
    fp.time_mode = GPOINTER_TO_INT(data);
    refilter();
}

/* "Thiết lập lại": đưa mọi bộ lọc về mặc định (giá thấp nhất, mọi giờ, 0–100 triệu, mọi hãng). */
static void on_reset_filters(GtkButton *button, gpointer data) {
    (void)button; (void)data;
    gtk_drop_down_set_selected(GTK_DROP_DOWN(fp.sort), SORT_PRICE);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(fp.time_radios[TIME_ALL]), TRUE);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(fp.min_price), 0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(fp.max_price), 100000);
    for (GtkWidget *c = gtk_widget_get_first_child(fp.airlines); c; c = gtk_widget_get_next_sibling(c))
        gtk_check_button_set_active(GTK_CHECK_BUTTON(c), TRUE);
    refilter();
}

/*
 * Thẻ "Bộ lọc" bên trái, giống FlightSideFilter của web, từ trên xuống:
 *   Sắp xếp theo (dropdown) | Giờ khởi hành (4 radio) | Ngân sách (2 ô số) | Hãng bay (ô tích,
 *   dựng sau từ kết quả) | nút "Thiết lập lại".
 * Mọi điều khiển đều nối tín hiệu tới refilter: đổi bộ lọc không gửi request nào.
 * Kết quả: widget thẻ bộ lọc; các điều khiển được lưu vào fp.* để hàm lọc đọc.
 */
static GtkWidget *filter_sidebar(void) {
    GtkWidget *side = ui_card("filter-card", 12);
    gtk_widget_set_size_request(side, 260, -1);
    gtk_widget_set_valign(side, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(side), ui_label("Bộ lọc", "filter-title"));

    gtk_box_append(GTK_BOX(side), ui_label("Sắp xếp theo", "filter-label"));
    fp.sort = gtk_drop_down_new_from_strings((const char *const[]){
        "Giá thấp nhất", "Bay nhanh nhất", "Khởi hành sớm nhất", "Khởi hành muộn nhất", NULL});
    gtk_widget_add_css_class(fp.sort, "form-dropdown");
    g_signal_connect(fp.sort, "notify::selected", G_CALLBACK(on_filter_notify), NULL);
    gtk_box_append(GTK_BOX(side), fp.sort);

    gtk_box_append(GTK_BOX(side), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(side), ui_label("Giờ khởi hành", "filter-label"));
    const char *times[] = {"Tất cả", "00:00 - 11:59 Sáng", "12:00 - 17:59 Chiều", "18:00 - 23:59 Tối"};
    for (int i = 0; i < 4; i++) {
        fp.time_radios[i] = gtk_check_button_new_with_label(times[i]);
        /* Gom các nút vào nhóm của nút đầu → thành radio (chỉ chọn một). */
        if (i > 0) gtk_check_button_set_group(GTK_CHECK_BUTTON(fp.time_radios[i]), GTK_CHECK_BUTTON(fp.time_radios[0]));
        gtk_box_append(GTK_BOX(side), fp.time_radios[i]);
    }
    /* Bật "Tất cả" TRƯỚC khi nối tín hiệu: lúc này danh sách kết quả chưa được tạo. */
    gtk_check_button_set_active(GTK_CHECK_BUTTON(fp.time_radios[TIME_ALL]), TRUE);
    for (int i = 0; i < 4; i++)
        g_signal_connect(fp.time_radios[i], "toggled", G_CALLBACK(on_time_toggled), GINT_TO_POINTER(i));

    gtk_box_append(GTK_BOX(side), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(side), ui_label("Ngân sách (nghìn đồng)", "filter-label"));
    GtkWidget *prices = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    /* Đơn vị nghìn đồng (khớp "price-k"); 0–100.000 nghìn = 0–100 triệu, bước 100 nghìn. */
    fp.min_price = gtk_spin_button_new_with_range(0, 100000, 100);
    fp.max_price = gtk_spin_button_new_with_range(0, 100000, 100);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(fp.max_price), 100000);
    gtk_widget_add_css_class(fp.min_price, "counter");
    gtk_widget_add_css_class(fp.max_price, "counter");
    g_signal_connect(fp.min_price, "value-changed", G_CALLBACK(on_filter_changed), NULL);
    g_signal_connect(fp.max_price, "value-changed", G_CALLBACK(on_filter_changed), NULL);
    gtk_box_append(GTK_BOX(prices), fp.min_price);
    gtk_box_append(GTK_BOX(prices), ui_label("–", "muted"));
    gtk_box_append(GTK_BOX(prices), fp.max_price);
    gtk_box_append(GTK_BOX(side), prices);

    gtk_box_append(GTK_BOX(side), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(side), ui_label("Hãng bay", "filter-label"));
    fp.airlines = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(side), fp.airlines);

    GtkWidget *reset = ui_button("Thiết lập lại", "secondary-button", G_CALLBACK(on_reset_filters), NULL);
    gtk_widget_set_margin_top(reset, 6);
    gtk_box_append(GTK_BOX(side), reset);
    return side;
}

/* Ô thông tin trên thanh hành trình: nhãn xám nhỏ + giá trị đậm. */
/* [OUT] value_out nhận nhãn giá trị để search_leg cập nhật; icon NULL = không có icon. */
static GtkWidget *bar_item(const char *caption, GtkWidget **value_out, const char *icon) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_append(GTK_BOX(box), ui_label(caption, "bar-caption"));
    *value_out = ui_label("—", "bar-value");
    gtk_label_set_wrap(GTK_LABEL(*value_out), FALSE);
    if (icon) {
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_append(GTK_BOX(row), ui_icon(icon, FALSE));
        gtk_box_append(GTK_BOX(row), *value_out);
        gtk_box_append(GTK_BOX(box), row);
    } else {
        gtk_box_append(GTK_BOX(box), *value_out);
    }
    return box;
}

/*
 * Dựng trang kết quả một lần lúc khởi động:
 *   banner ảnh → thanh hành trình (tuyến, thành phố, ngày, khách, hạng, Sửa tìm kiếm)
 *   → hai cột: [Bộ lọc 260 px] | [số chuyến + So sánh, lỗi, dải khứ hồi, khung so sánh,
 *     GtkListBox kết quả có placeholder + hàm lọc/sắp xếp].
 */
GtkWidget *flights_page_new(App *app) {
    /* Cả trang cuộn chung: banner → thanh hành trình → (bộ lọc | danh sách) */
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), page);

    /* Banner ảnh giống FlightHeader của web */
    GtkWidget *banner = gtk_overlay_new();
    gtk_widget_add_css_class(banner, "page-banner");
    GtkWidget *photo = ui_picture("tours_background.jpg");
    gtk_widget_set_size_request(photo, -1, 200);
    gtk_overlay_set_child(GTK_OVERLAY(banner), photo);
    GtkWidget *banner_text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(banner_text, "page-banner-scrim");
    GtkWidget *banner_title = ui_label("Chọn chuyến bay của bạn", "page-banner-title");
    GtkWidget *banner_sub = ui_label("Giá đã bao gồm thuế và phí cho tất cả hành khách", "page-banner-subtitle");
    gtk_label_set_xalign(GTK_LABEL(banner_title), 0.5);
    gtk_label_set_xalign(GTK_LABEL(banner_sub), 0.5);
    gtk_widget_set_valign(banner_title, GTK_ALIGN_END);
    gtk_widget_set_vexpand(banner_title, TRUE);
    gtk_widget_set_valign(banner_sub, GTK_ALIGN_START);
    gtk_widget_set_vexpand(banner_sub, TRUE);
    gtk_box_append(GTK_BOX(banner_text), banner_title);
    gtk_box_append(GTK_BOX(banner_text), banner_sub);
    gtk_overlay_add_overlay(GTK_OVERLAY(banner), banner_text);
    gtk_box_append(GTK_BOX(page), banner);

    /* Thanh thông tin hành trình (viền cam phía trên) */
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 40);
    gtk_widget_add_css_class(bar, "trip-bar");
    fp.bar_route = ui_label("—", "bar-route");
    gtk_label_set_wrap(GTK_LABEL(fp.bar_route), FALSE);
    gtk_widget_set_valign(fp.bar_route, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(bar), fp.bar_route);
    fp.bar_cities = ui_label("", "bar-cities");
    gtk_widget_set_valign(fp.bar_cities, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(bar), fp.bar_cities);
    gtk_box_append(GTK_BOX(bar), ui_spacer());
    GtkWidget *date_item = bar_item("Chuyến đi", &fp.bar_date, NULL);
    fp.bar_date_caption = gtk_widget_get_first_child(date_item); /* nhãn "Chuyến đi"/"Chuyến về" */
    gtk_box_append(GTK_BOX(bar), date_item);
    gtk_box_append(GTK_BOX(bar), bar_item("Hành khách", &fp.bar_pax, "users"));
    gtk_box_append(GTK_BOX(bar), bar_item("Hạng ghế", &fp.bar_class, NULL));
    GtkWidget *edit = ui_button("Sửa tìm kiếm", "secondary-button", G_CALLBACK(on_edit_search), app);
    gtk_widget_set_valign(edit, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(bar), edit);
    gtk_box_append(GTK_BOX(page), bar);

    GtkWidget *columns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
    gtk_widget_add_css_class(columns, "results-body");
    gtk_box_append(GTK_BOX(columns), filter_sidebar());
    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_hexpand(right, TRUE);

    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    fp.count = ui_label("", "section-title");
    gtk_box_append(GTK_BOX(head), fp.count);
    gtk_box_append(GTK_BOX(head), ui_spacer());
    fp.compare_button = ui_button("So sánh 0 chuyến đã chọn", "secondary-button", G_CALLBACK(on_compare_clicked), app);
    gtk_widget_set_tooltip_text(fp.compare_button, "Tích \"So sánh\" ở 2–4 chuyến rồi bấm nút này.");
    gtk_widget_set_sensitive(fp.compare_button, FALSE);
    gtk_box_append(GTK_BOX(head), fp.compare_button);
    gtk_box_append(GTK_BOX(right), head);

    fp.error = ui_label("", "form-error");
    gtk_widget_set_visible(fp.error, FALSE);
    gtk_box_append(GTK_BOX(right), fp.error);

    /* Dải hướng dẫn khứ hồi (ẩn khi tìm một chiều) */
    fp.leg_banner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(fp.leg_banner, "picking-banner");
    fp.leg_text = ui_label("", NULL);
    gtk_widget_set_hexpand(fp.leg_text, TRUE);
    gtk_widget_set_valign(fp.leg_text, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(fp.leg_banner), fp.leg_text);
    fp.leg_change = ui_button("‹  Đổi chuyến đi", "secondary-button", G_CALLBACK(on_change_outbound), app);
    gtk_widget_set_valign(fp.leg_change, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(fp.leg_banner), fp.leg_change);
    gtk_widget_set_visible(fp.leg_banner, FALSE);
    gtk_box_append(GTK_BOX(right), fp.leg_banner);

    fp.compare_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_box_append(GTK_BOX(right), fp.compare_box);

    fp.results = gtk_list_box_new();
    gtk_widget_add_css_class(fp.results, "results-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(fp.results), GTK_SELECTION_NONE);
    fp.placeholder = ui_label("Chưa có chuyến bay. Hãy tìm hành trình ở trang chủ.", "empty-state");
    gtk_label_set_xalign(GTK_LABEL(fp.placeholder), 0.5);
    /* Placeholder tự hiện khi không có dòng nào hiển thị (rỗng hoặc bị lọc hết). */
    gtk_list_box_set_placeholder(GTK_LIST_BOX(fp.results), fp.placeholder);
    gtk_list_box_set_filter_func(GTK_LIST_BOX(fp.results), row_visible, NULL, NULL);
    gtk_list_box_set_sort_func(GTK_LIST_BOX(fp.results), row_compare, NULL, NULL);
    gtk_box_append(GTK_BOX(right), fp.results);

    gtk_box_append(GTK_BOX(columns), right);
    gtk_box_append(GTK_BOX(page), columns);
    return scroll;
}
