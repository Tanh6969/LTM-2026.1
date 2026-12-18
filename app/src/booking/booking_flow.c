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
 */
#include "booking/booking_flow.h"

#include <string.h>

#include "booking/booking_steps.h"
#include "net/protocol.h"
#include "net/request.h"
#include "ui/widgets.h"
#include "util/format.h"
#include "util/json_util.h"

static const char *STEP_NAMES[STEP_COUNT] = {"flight", "passengers", "seats", "payment", "done"};
static const char *STEP_TITLES[STEP_COUNT] = {"Chuyến bay", "Hành khách", "Chọn ghế", "Thanh toán", "Hoàn tất"};

static struct {
    GtkWidget *stack;
    GtkWidget *circles[STEP_COUNT], *titles[STEP_COUNT], *lines[STEP_COUNT - 1];
    GtkWidget *sidebar, *summary;
    BookingStep current;
} flow;

BookingStep booking_current_step(void) { return flow.current; }

/* ========================================================================= */
/* Thanh tiến trình                                                           */
/* ========================================================================= */

static void update_stepper(void) {
    for (int i = 0; i < STEP_COUNT; i++) {
        GtkWidget *items[2] = {flow.circles[i], flow.titles[i]};
        for (int k = 0; k < 2; k++) {
            gtk_widget_remove_css_class(items[k], "is-done");
            gtk_widget_remove_css_class(items[k], "is-active");
            if (i < (int)flow.current) gtk_widget_add_css_class(items[k], "is-done");
            else if (i == (int)flow.current) gtk_widget_add_css_class(items[k], "is-active");
        }
        char number[4];
        g_snprintf(number, sizeof number, "%d", i + 1);
        gtk_label_set_text(GTK_LABEL(flow.circles[i]), i < (int)flow.current ? "✓" : number);
        if (i < STEP_COUNT - 1) {
            if (i < (int)flow.current) gtk_widget_add_css_class(flow.lines[i], "is-done");
            else gtk_widget_remove_css_class(flow.lines[i], "is-done");
        }
    }
}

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

void booking_refresh_summary(void) {
    GtkWidget *box = flow.summary;
    ui_clear_box(box);
    gtk_box_append(GTK_BOX(box), ui_label("Tóm tắt đặt chỗ", "summary-title"));

    if (!draft_loaded()) {
        gtk_box_append(GTK_BOX(box), ui_label("Đang tải thông tin chuyến bay...", "muted"));
        return;
    }

    gboolean round_trip = draft_is_round_trip();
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
        g_free(day); g_free(dep); g_free(arr); g_free(when); g_free(flight);
    }
    gtk_box_append(GTK_BOX(box), ui_key_value("Hạng vé", fmt_class_name(g_booking.flight_class), NULL, NULL));

    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

    /* Giá theo từng loại khách: "2 × Người lớn ....... 3.700.000 đ" (khứ hồi: đã cộng cả hai chiều) */
    struct { int n; PassengerType type; } groups[] = {
        {g_booking.adults, PAX_ADULT}, {g_booking.children, PAX_CHILD}, {g_booking.infants, PAX_INFANT}};
    for (gsize i = 0; i < G_N_ELEMENTS(groups); i++) {
        if (groups[i].n == 0) continue;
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
    if (*g_booking.pnr) gtk_box_append(GTK_BOX(box), ui_key_value("Mã đặt chỗ", g_booking.pnr, "summary-pnr", NULL));

    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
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

static void copy_str(char *dst, gsize size, JsonObject *obj, const char *key) {
    g_strlcpy(dst, json_str(obj, key), size);
}

static void on_seat_map_reply(App *app, const NetReply *reply) {
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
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
    if (json_int(obj, "holdMinutes") > 0) g_booking.hold_minutes = (int)json_int(obj, "holdMinutes");

    /* Giá + điều kiện của đúng hạng ghế khách đã chọn. */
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
    gboolean was_loaded = draft_loaded();
    leg->loaded = TRUE;
    if (!was_loaded && draft_loaded())
        app_set_status(app, "Đã tải thông tin chuyến bay. Bấm \"Tiếp tục\" để nhập thông tin hành khách.");

    /* Sơ đồ ghế chỉ vẽ khi bước 3 đang hiện đúng chặng này. */
    if (l == step_seats_current_leg())
        step_seats_set_map(app, l, (int)json_int(obj, "rows"), (int)json_int(obj, "columns"), json_arr(obj, "seats"));
    if (flow.current == STEP_FLIGHT) step_flight_enter(app);
    booking_refresh_summary();
    if (parser) g_object_unref(parser);
}

void booking_reload_seat_map(App *app, int leg) {
    if (leg < 0 || leg >= g_booking.leg_count) return;
    JsonBuilder *b = json_begin();
    json_add_str(b, "flightId", g_booking.leg[leg].flight_id);
    net_request(app, MSG_SEAT_MAP, json_finish(b), on_seat_map_reply);
}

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

static void on_release_reply(App *app, const NetReply *reply) {
    /* Không chặn người dùng: nếu nhả thất bại, server cũng tự nhả khi hết hạn giữ. */
    if (reply->error || reply->status) app_set_status(app, "Không nhả được ghế ngay; ghế sẽ tự nhả khi hết thời gian giữ.");
}

void booking_release_hold(App *app) {
    if (!g_booking.holding || g_booking.paid) return;
    JsonBuilder *b = json_begin();
    json_add_str(b, "pnr", g_booking.pnr);
    json_add_str(b, "email", g_booking.contact_email);
    net_request(app, MSG_BOOKING_RELEASE, json_finish(b), on_release_reply);
    g_booking.holding = FALSE;
    g_booking.pnr[0] = '\0';
    g_booking.hold_expires[0] = '\0';
    g_booking.total_amount = 0;
}

/* ========================================================================= */
/* Điều hướng                                                                 */
/* ========================================================================= */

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
    GtkWidget *actions = gtk_widget_get_last_child(content);
    if (actions && gtk_widget_has_css_class(actions, "step-actions")) {
        g_object_ref(actions);
        gtk_box_remove(GTK_BOX(content), actions);
    } else {
        actions = NULL;
    }

    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), content);

    GtkWidget *column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(column), scroll);
    if (actions) {
        gtk_widget_add_css_class(actions, "step-actions-sticky");
        gtk_box_append(GTK_BOX(column), actions);
        g_object_unref(actions);
    }
    gtk_stack_add_named(GTK_STACK(flow.stack), column, STEP_NAMES[step]);
}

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
