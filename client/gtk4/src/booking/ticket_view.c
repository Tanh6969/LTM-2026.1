/**
 * @file ticket_view.c
 * @brief Cài đặt giao diện vé điện tử.
 *
 *   ┌───────────────────────────────────────────────┬──────────────┐
 *   │ QAIRLINE · THẺ LÊN MÁY BAY          Mã: AB12CD │  GHẾ         │
 *   │ NGUYỄN VĂN AN · Người lớn                      │  12A         │
 *   │ HAN 06:00  ─────✈─────  SGN 08:05              │  Phổ thông   │
 *   │ Chuyến VN201-1205 · Thứ Bảy, 05/12/2026        │  T3F9A...    │
 *   │ Có mặt tại cửa ra máy bay trước 05:20          │              │
 *   └───────────────────────────────────────────────┴──────────────┘
 */
#include "booking/ticket_view.h"

#include "ui/widgets.h"
#include "util/format.h"
#include "util/json_util.h"

/* Giờ phải có mặt ở cửa ra máy bay: 40 phút trước giờ khởi hành. */
static char *boarding_time(const char *departure_iso) {
    GDateTime *dep = g_date_time_new_from_iso8601(departure_iso, NULL);
    if (!dep) return g_strdup("—");
    GDateTime *board = g_date_time_add_minutes(dep, -40);
    char *iso = g_date_time_format_iso8601(board);
    char *text = fmt_time(iso, "%H:%M");
    g_free(iso);
    g_date_time_unref(board);
    g_date_time_unref(dep);
    return text;
}

GtkWidget *ticket_view_pass(JsonObject *booking, JsonObject *ticket) {
    JsonObject *f = json_obj(booking, "flight");
    GtkWidget *pass = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(pass, "boarding-pass");

    /* ---- Phần chính ---- */
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(body, "pass-main");
    gtk_widget_set_hexpand(body, TRUE);

    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(top), ui_label("✈  QAIRLINE · THẺ LÊN MÁY BAY", "pass-brand"));
    gtk_box_append(GTK_BOX(top), ui_spacer());
    char *pnr = g_strdup_printf("Mã đặt chỗ  %s", json_str(booking, "pnr"));
    gtk_box_append(GTK_BOX(top), ui_label(pnr, "pass-pnr"));
    g_free(pnr);
    gtk_box_append(GTK_BOX(body), top);

    char *who = g_strdup_printf("%s  ·  %s", json_str(ticket, "passengerName"), fmt_passenger_type(json_str(ticket, "type")));
    gtk_box_append(GTK_BOX(body), ui_label(who, "pass-name"));
    g_free(who);

    char *dep = fmt_time(json_str(f, "departureTime"), "%H:%M");
    char *arr = fmt_time(json_str(f, "arrivalTime"), "%H:%M");
    GtkWidget *route = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
    GtkWidget *from = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(from), ui_label(json_str(f, "departureCity"), "pass-code"));
    gtk_box_append(GTK_BOX(from), ui_label(dep, "pass-time"));
    GtkWidget *plane = ui_label("──────  ✈  ──────", "flight-line");
    gtk_widget_set_valign(plane, GTK_ALIGN_CENTER);
    GtkWidget *to = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(to), ui_label(json_str(f, "arrivalCity"), "pass-code"));
    gtk_box_append(GTK_BOX(to), ui_label(arr, "pass-time"));
    gtk_box_append(GTK_BOX(route), from);
    gtk_box_append(GTK_BOX(route), plane);
    gtk_box_append(GTK_BOX(route), to);
    gtk_box_append(GTK_BOX(body), route);
    g_free(dep); g_free(arr);

    char *day = fmt_date_long(json_str(f, "departureTime"));
    char *line = g_strdup_printf("Chuyến %s · %s · %s", json_str(f, "flightNumber"), json_str(f, "airline"), day);
    gtk_box_append(GTK_BOX(body), ui_label(line, "muted"));
    g_free(line); g_free(day);
    char *board = boarding_time(json_str(f, "departureTime"));
    char *notice = g_strdup_printf("Có mặt tại cửa ra máy bay trước %s · Mang theo CCCD/hộ chiếu", board);
    gtk_box_append(GTK_BOX(body), ui_label(notice, "pass-notice"));
    g_free(notice); g_free(board);
    gtk_box_append(GTK_BOX(pass), body);

    /* ---- Cuống vé ---- */
    GtkWidget *stub = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_add_css_class(stub, "pass-stub");
    gtk_widget_set_size_request(stub, 170, -1);
    gtk_box_append(GTK_BOX(stub), ui_label("GHẾ", "field-caption"));
    const char *seat = json_str(ticket, "seatCode");
    gtk_box_append(GTK_BOX(stub), ui_label(*seat ? seat : "Bế theo", "pass-seat"));
    gtk_box_append(GTK_BOX(stub), ui_label(fmt_class_name(json_str(ticket, "class")), "muted"));
    gtk_box_append(GTK_BOX(stub), ui_label("MÃ VÉ", "field-caption"));
    GtkWidget *code = ui_label(json_str(ticket, "ticketCode"), "pass-ticket-code");
    gtk_label_set_selectable(GTK_LABEL(code), TRUE);
    gtk_box_append(GTK_BOX(stub), code);
    gtk_box_append(GTK_BOX(pass), stub);
    return pass;
}

/* Nhãn + lớp CSS cho trạng thái đơn. */
static void booking_status(const char *status, const char **text, const char **css) {
    if (g_strcmp0(status, "confirmed") == 0) { *text = "Đã thanh toán"; *css = "chip-success"; }
    else if (g_strcmp0(status, "pending") == 0) { *text = "Đang giữ chỗ"; *css = "chip-warning"; }
    else if (g_strcmp0(status, "expired") == 0) { *text = "Hết hạn giữ chỗ"; *css = "chip-muted"; }
    else { *text = "Đã hủy"; *css = "chip-muted"; }
}

GtkWidget *ticket_view_booking(JsonObject *booking) {
    JsonObject *f = json_obj(booking, "flight");
    const char *status = json_str(booking, "status");
    GtkWidget *card = ui_card("content-card", 12);

    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_box_append(GTK_BOX(head), ui_label(json_str(booking, "pnr"), "booking-pnr"));
    const char *text, *css;
    booking_status(status, &text, &css);
    GtkWidget *chip = ui_label(text, css);
    gtk_widget_set_valign(chip, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(head), chip);
    gtk_box_append(GTK_BOX(head), ui_spacer());
    char *total = fmt_money(json_int(booking, "totalAmount"));
    gtk_box_append(GTK_BOX(head), ui_label(total, "flight-price"));
    g_free(total);
    gtk_box_append(GTK_BOX(card), head);

    char *day = fmt_date_long(json_str(f, "departureTime"));
    char *dep = fmt_time(json_str(f, "departureTime"), "%H:%M");
    char *line = g_strdup_printf("%s → %s  ·  %s %s  ·  %s %s", json_str(f, "departureCity"), json_str(f, "arrivalCity"),
                                 day, dep, json_str(f, "airline"), json_str(f, "flightNumber"));
    gtk_box_append(GTK_BOX(card), ui_label(line, "flight-route"));
    g_free(line); g_free(dep); g_free(day);

    JsonArray *tickets = json_arr(booking, "tickets");
    guint n = tickets ? json_array_get_length(tickets) : 0;
    if (g_strcmp0(status, "confirmed") == 0) {
        for (guint i = 0; i < n; i++)
            gtk_box_append(GTK_BOX(card), ticket_view_pass(booking, json_array_get_object_element(tickets, i)));
    } else {
        GString *names = g_string_new(NULL);
        for (guint i = 0; i < n; i++) {
            JsonObject *t = json_array_get_object_element(tickets, i);
            if (names->len) g_string_append(names, ", ");
            g_string_append(names, json_str(t, "passengerName"));
        }
        gtk_box_append(GTK_BOX(card), ui_label(names->str, "muted"));
        g_string_free(names, TRUE);
    }
    return card;
}
