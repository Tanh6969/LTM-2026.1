/**
 * @file ticket_view.c
 * @brief Cài đặt giao diện vé điện tử (giống ModernFlightTicket của bản web).
 *
 *   ┌──────────────────────────────────────┐
 *   │ [logo trắng]              QAirline   │  phần trên: nền đỏ chuyển màu
 *   │ HÀNH KHÁCH          CHUYẾN BAY       │
 *   │ Nguyễn Văn An       VN201-1205       │
 *   │ NGÀY                GIỜ KHỞI HÀNH    │
 *   │ TỪ                  ĐẾN              │
 *   │ HẠNG VÉ             GIỜ LÊN CỬA      │
 *   ├──────────────────────────────────────┤
 *   │ MÃ ĐẶT CHỖ    CHỖ NGỒI    MÃ VÉ       │  phần dưới: nền trắng
 *   └──────────────────────────────────────┘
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

/* Một ô thông tin trên phần đỏ: nhãn nhỏ viết hoa + icon + giá trị đậm. */
static void pass_field(GtkWidget *grid, int col, int row, const char *caption, const char *icon, const char *value) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(box, TRUE);
    gtk_box_append(GTK_BOX(box), ui_label(caption, "pass-caption"));
    gtk_box_append(GTK_BOX(box), ui_icon_text(icon, TRUE, value, "pass-value"));
    gtk_grid_attach(GTK_GRID(grid), box, col, row, 1, 1);
}

/* Một ô ở phần trắng phía dưới. */
static GtkWidget *pass_footer_item(const char *caption, const char *value, const char *css) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(box, TRUE);
    gtk_box_append(GTK_BOX(box), ui_label(caption, "pass-footer-caption"));
    GtkWidget *label = ui_label(value, css);
    gtk_label_set_selectable(GTK_LABEL(label), TRUE);
    gtk_box_append(GTK_BOX(box), label);
    return box;
}

GtkWidget *ticket_view_pass(JsonObject *booking, JsonObject *ticket) {
    JsonObject *f = json_obj(booking, "flight");
    JsonObject *return_f = json_obj(booking, "returnFlight");
    if (return_f && g_strcmp0(json_str(ticket, "flightId"), json_str(return_f, "flightId")) == 0)
        f = return_f;
    GtkWidget *pass = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(pass, "boarding-pass");
    gtk_widget_set_size_request(pass, 520, -1);
    gtk_widget_set_halign(pass, GTK_ALIGN_CENTER);
    gtk_widget_set_overflow(pass, GTK_OVERFLOW_HIDDEN);

    /* ---- Phần trên: nền đỏ ---- */
    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_add_css_class(top, "pass-top");
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *logo = ui_picture("logo-white.png");
    gtk_picture_set_content_fit(GTK_PICTURE(logo), GTK_CONTENT_FIT_CONTAIN);
    gtk_widget_set_size_request(logo, 130, 40);
    gtk_box_append(GTK_BOX(head), logo);
    gtk_box_append(GTK_BOX(head), ui_spacer());
    GtkWidget *brand = ui_label("QAirline", "pass-brand");
    gtk_widget_set_valign(brand, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(head), brand);
    gtk_box_append(GTK_BOX(top), head);

    char *date = fmt_time(json_str(f, "departureTime"), "%d/%m/%Y");
    char *dep = fmt_time(json_str(f, "departureTime"), "%H:%M");
    char *board = boarding_time(json_str(f, "departureTime"));
    char *from = g_strdup_printf("%s %s", json_str(f, "departureCity"), json_str(f, "departureCityName"));
    char *to = g_strdup_printf("%s %s", json_str(f, "arrivalCity"), json_str(f, "arrivalCityName"));
    char *who = g_strdup_printf("%s (%s)", json_str(ticket, "passengerName"), fmt_passenger_type(json_str(ticket, "type")));

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 16);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 24);
    pass_field(grid, 0, 0, "HÀNH KHÁCH", "users", who);
    pass_field(grid, 1, 0, "CHUYẾN BAY", "plane", json_str(f, "flightNumber"));
    pass_field(grid, 0, 1, "NGÀY", "clock", date);
    pass_field(grid, 1, 1, "GIỜ KHỞI HÀNH", "clock", dep);
    pass_field(grid, 0, 2, "TỪ", "plane", from);
    pass_field(grid, 1, 2, "ĐẾN", "plane", to);
    pass_field(grid, 0, 3, "HẠNG VÉ", "seat", fmt_class_name(json_str(ticket, "class")));
    pass_field(grid, 1, 3, "GIỜ LÊN CỬA", "clock", board);
    gtk_box_append(GTK_BOX(top), grid);
    gtk_box_append(GTK_BOX(pass), top);
    g_free(date); g_free(dep); g_free(board); g_free(from); g_free(to); g_free(who);

    /* ---- Phần dưới: nền trắng ---- */
    GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_widget_add_css_class(bottom, "pass-bottom");
    const char *seat = json_str(ticket, "seatCode");
    gtk_box_append(GTK_BOX(bottom), pass_footer_item("MÃ ĐẶT CHỖ", json_str(booking, "pnr"), "pass-footer-value"));
    gtk_box_append(GTK_BOX(bottom), pass_footer_item("CHỖ NGỒI", *seat ? seat : "Bế theo", "pass-footer-seat"));
    gtk_box_append(GTK_BOX(bottom), pass_footer_item("MÃ VÉ", json_str(ticket, "ticketCode"), "pass-footer-code"));
    gtk_box_append(GTK_BOX(pass), bottom);
    return pass;
}

/* Nhãn + lớp CSS cho trạng thái đơn. */
static void booking_status(const char *status, const char **text, const char **css) {
    if (g_strcmp0(status, "confirmed") == 0) { *text = "Đã thanh toán"; *css = "chip-success"; }
    else if (g_strcmp0(status, "pending") == 0) { *text = "Đang giữ chỗ"; *css = "chip-warning"; }
    else if (g_strcmp0(status, "expired") == 0) { *text = "Hết hạn giữ chỗ"; *css = "chip-muted"; }
    else { *text = "Đã hủy"; *css = "chip-muted"; }
}

/* Dòng cảnh báo khi chuyến không còn đúng lịch (trễ, hủy, đang bay...). */
static void append_flight_status(GtkWidget *card, JsonObject *flight) {
    const char *text = fmt_flight_status(json_str(flight, "status"));
    if (!*text) return;
    char *line = g_strdup_printf("%s: %s", json_str(flight, "flightNumber"), text);
    GtkWidget *chip = ui_label(line, "chip-warning");
    gtk_widget_set_halign(chip, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(card), chip);
    g_free(line);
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
    append_flight_status(card, f);

    JsonObject *back = json_obj(booking, "returnFlight");
    if (back) {
        char *back_line = g_strdup_printf("Chiều về: %s → %s · %s", json_str(back, "departureCity"),
                                         json_str(back, "arrivalCity"), json_str(back, "flightNumber"));
        gtk_box_append(GTK_BOX(card), ui_label(back_line, "flight-route"));
        g_free(back_line);
        append_flight_status(card, back);
    }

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

    JsonObject *refund = json_obj(booking, "refund");
    if (refund) {
        char *amount = fmt_money(json_int(refund, "amount"));
        char *fee = fmt_money(json_int(refund, "fee"));
        char *text_refund = g_strdup_printf("Đã hoàn %s (phí hủy %s, hoàn tiền mô phỏng).", amount, fee);
        gtk_box_append(GTK_BOX(card), ui_label(text_refund, "form-success"));
        g_free(text_refund); g_free(fee); g_free(amount);
    }
    return card;
}
