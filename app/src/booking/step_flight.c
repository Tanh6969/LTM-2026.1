/**
 * @file step_flight.c
 * @brief Bước 1 — Chuyến bay: xem lại giờ bay, hạng vé và điều kiện vé trước khi nhập thông tin.
 *        Dữ liệu lấy từ SEAT_MAP_GET (booking_flow.c nạp vào g_booking.leg[]).
 *        Khứ hồi: hiện hai thẻ hành trình (chiều đi, chiều về) và điều kiện vé của từng chặng.
 *
 * Bước này không gửi request nào: chỉ đọc g_booking. Nó có ba trạng thái hiển thị:
 *   - đang tải   : spinner, nút Tiếp tục bị khóa (chưa nhận đủ SEAT_MAP_GET);
 *   - lỗi        : thẻ báo lỗi (step_flight_show_error, do booking_flow gọi khi tải thất bại);
 *   - đã tải     : thẻ hành trình từng chặng + điều kiện vé + số khách.
 * Nội dung được xóa và dựng lại mỗi lần step_flight_enter được gọi.
 */
#include "booking/booking_steps.h"  /* g_booking, FlightLeg, draft_*, booking_go, STEP_PASSENGERS */

#include "ui/widgets.h"             /* ui_card, ui_label, ui_key_value, ui_spacer, ui_clear_box, ui_button */
#include "util/format.h"            /* fmt_time, fmt_duration, fmt_date_long, fmt_money, fmt_class_name */

/* Widget của bước 1 (s1 = step 1). */
static struct {
    GtkWidget *content;   /**< vùng dựng lại mỗi lần vào bước */
    GtkWidget *next;      /**< nút Tiếp tục (khóa khi chưa tải xong) */
} s1;

/* "Chọn chuyến khác": về trang kết quả tìm kiếm (danh sách vẫn còn nguyên). Chưa giữ ghế
 * ở bước này nên không cần nhả gì. */
static void on_back(GtkButton *button, gpointer app) {
    (void)button;
    app_show_page(app, PAGE_FLIGHTS);
}

/* "Tiếp tục": sang bước 2 nhập thông tin hành khách. */
static void on_next(GtkButton *button, gpointer app) {
    (void)button;
    booking_go(app, STEP_PASSENGERS);
}

/* Một ô thông tin nhỏ: nhãn xám + giá trị đậm. */
static GtkWidget *info_tile(const char *caption, const char *value) {
    GtkWidget *tile = ui_card("info-tile", 4);
    gtk_widget_set_hexpand(tile, TRUE);
    gtk_box_append(GTK_BOX(tile), ui_label(caption, "field-caption"));
    gtk_box_append(GTK_BOX(tile), ui_label(value, "info-value"));
    return tile;
}

/*
 * Thay nội dung bước bằng thẻ báo lỗi tải chuyến (vd. mất mạng, FLIGHT_NOT_FOUND) và khóa
 * nút Tiếp tục. @p message là câu lỗi đã dịch (fmt_reply_error).
 */
void step_flight_show_error(const char *message) {
    ui_clear_box(s1.content);
    GtkWidget *card = ui_card("content-card", 10);
    gtk_box_append(GTK_BOX(card), ui_label("Không tải được thông tin chuyến bay", "card-title"));
    gtk_box_append(GTK_BOX(card), ui_label(message, "form-error"));
    gtk_box_append(GTK_BOX(card), ui_label("Kiểm tra kết nối rồi bấm \"Chọn chuyến\" lại ở danh sách chuyến bay.", "muted"));
    gtk_box_append(GTK_BOX(s1.content), card);
    gtk_widget_set_sensitive(s1.next, FALSE);
}

/* Thẻ hành trình của một chặng: hãng · số hiệu, giờ đi ── thời gian bay ── giờ đến, các ô thông tin. */
static GtkWidget *leg_card(int l) {
    const FlightLeg *leg = &g_booking.leg[l];
    GtkWidget *card = ui_card("content-card", 16);
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    if (draft_is_round_trip()) gtk_box_append(GTK_BOX(head), ui_label(draft_leg_title(l), "chip-success"));
    char *title = g_strdup_printf("%s · %s", leg->airline, leg->flight_number);
    gtk_box_append(GTK_BOX(head), ui_label(title, "card-title"));
    g_free(title);
    gtk_box_append(GTK_BOX(head), ui_spacer());  /* Đẩy huy hiệu trạng thái sang phải. */
    /* Trạng thái khác "On Time" (vd. Delayed) thì hiện chip cảnh báo kèm trạng thái gốc;
     * không có hoặc đúng giờ thì hiện chip xanh "Đúng giờ". */
    if (*leg->flight_status && g_strcmp0(leg->flight_status, "On Time") != 0) {
        char *status = g_strdup_printf("Trạng thái: %s", leg->flight_status);
        gtk_box_append(GTK_BOX(head), ui_label(status, "chip-warning"));
        g_free(status);
    } else {
        gtk_box_append(GTK_BOX(head), ui_label("Đúng giờ", "chip-success"));
    }
    gtk_box_append(GTK_BOX(card), head);

    /* 06:00 HAN ──── 2 giờ 5 phút ──── 08:05 SGN */
    char *dep = fmt_time(leg->departure, "%H:%M");
    char *arr = fmt_time(leg->arrival, "%H:%M");
    char *dur = fmt_duration(leg->duration);
    GtkWidget *journey = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
    gtk_widget_add_css_class(journey, "journey");
    GtkWidget *from = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_append(GTK_BOX(from), ui_label(dep, "journey-time"));
    gtk_box_append(GTK_BOX(from), ui_label(leg->from_code, "journey-code"));
    gtk_box_append(GTK_BOX(from), ui_label(leg->from_city, "muted"));
    GtkWidget *mid = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(mid, TRUE);
    gtk_widget_set_valign(mid, GTK_ALIGN_CENTER);
    GtkWidget *dur_label = ui_label(dur, "muted");
    gtk_widget_set_halign(dur_label, GTK_ALIGN_CENTER);
    GtkWidget *line = ui_label("─────────────  »  ─────────────", "flight-line");
    gtk_widget_set_halign(line, GTK_ALIGN_CENTER);
    GtkWidget *direct = ui_label("Bay thẳng", "muted");
    gtk_widget_set_halign(direct, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(mid), dur_label);
    gtk_box_append(GTK_BOX(mid), line);
    gtk_box_append(GTK_BOX(mid), direct);
    /* Cột "đến" căn phải (xalign 1) để đối xứng với cột "đi" căn trái. */
    GtkWidget *to = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *labels[3] = {ui_label(arr, "journey-time"), ui_label(leg->to_code, "journey-code"),
                            ui_label(leg->to_city, "muted")};
    for (int i = 0; i < 3; i++) {
        gtk_label_set_xalign(GTK_LABEL(labels[i]), 1);
        gtk_box_append(GTK_BOX(to), labels[i]);
    }
    gtk_box_append(GTK_BOX(journey), from);
    gtk_box_append(GTK_BOX(journey), mid);
    gtk_box_append(GTK_BOX(journey), to);
    gtk_box_append(GTK_BOX(card), journey);
    g_free(dep); g_free(arr); g_free(dur);

    /* Hàng 3 ô thông tin; ô nào cũng hexpand nên chia đều bề ngang. */
    GtkWidget *tiles = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    char *day = fmt_date_long(leg->departure);
    gtk_box_append(GTK_BOX(tiles), info_tile("NGÀY BAY", day));
    gtk_box_append(GTK_BOX(tiles), info_tile("MÁY BAY", *leg->aircraft ? leg->aircraft : "—"));
    gtk_box_append(GTK_BOX(tiles), info_tile("HẠNG VÉ", fmt_class_name(g_booking.flight_class)));
    g_free(day);
    gtk_box_append(GTK_BOX(card), tiles);
    return card;
}

/* Điều kiện vé (hành lý, phí đổi, phí hủy) của một chặng, thêm vào thẻ @p rules. */
static void append_rules(GtkWidget *rules, int l) {
    const FlightLeg *leg = &g_booking.leg[l];
    if (draft_is_round_trip()) {
        char *caption = g_strdup_printf("%s · %s", draft_leg_title(l), leg->flight_number);
        gtk_box_append(GTK_BOX(rules), ui_label(caption, "field-caption"));
        g_free(caption);
    }
    /* Phí = 0 nghĩa là được đổi/hủy miễn phí. g_strdup để cả hai nhánh đều g_free được. */
    char *bag = g_strdup_printf("%d kg / khách", leg->baggage_kg);
    char *change = leg->change_fee ? fmt_money(leg->change_fee) : g_strdup("Miễn phí");
    char *cancel = leg->cancel_fee ? fmt_money(leg->cancel_fee) : g_strdup("Miễn phí");
    gtk_box_append(GTK_BOX(rules), ui_key_value("Hành lý ký gửi", bag, NULL, NULL));
    gtk_box_append(GTK_BOX(rules), ui_key_value("Phí đổi vé", change, NULL, NULL));
    gtk_box_append(GTK_BOX(rules), ui_key_value("Phí hủy vé", cancel, NULL, NULL));
    g_free(bag); g_free(change); g_free(cancel);
}

/*
 * Vào bước 1, hoặc được booking_flow gọi lại mỗi khi một phản hồi SEAT_MAP_GET về trong
 * lúc đang ở bước này. Xóa nội dung cũ rồi dựng lại theo dữ liệu hiện có.
 */
void step_flight_enter(App *app) {
    (void)app;
    ui_clear_box(s1.content);

    if (!draft_loaded()) {
        GtkWidget *loading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        gtk_widget_add_css_class(loading, "content-card");
        GtkWidget *spinner = gtk_spinner_new();
        gtk_spinner_start(GTK_SPINNER(spinner));
        gtk_box_append(GTK_BOX(loading), spinner);
        gtk_box_append(GTK_BOX(loading), ui_label("Đang tải thông tin chuyến bay từ server...", "muted"));
        gtk_box_append(GTK_BOX(s1.content), loading);
        gtk_widget_set_sensitive(s1.next, FALSE);
        return;
    }

    /* ---- Thẻ hành trình: một thẻ cho mỗi chặng ---- */
    for (int l = 0; l < g_booking.leg_count; l++) gtk_box_append(GTK_BOX(s1.content), leg_card(l));

    /* ---- Điều kiện vé ---- */
    GtkWidget *rules = ui_card("content-card", 10);
    gtk_box_append(GTK_BOX(rules), ui_label("Điều kiện hạng vé", "card-title"));
    for (int l = 0; l < g_booking.leg_count; l++) append_rules(rules, l);
    gtk_box_append(GTK_BOX(s1.content), rules);

    /* ---- Hành khách ---- */
    GtkWidget *pax = ui_card("content-card", 10);
    gtk_box_append(GTK_BOX(pax), ui_label("Hành khách", "card-title"));
    /* Ghép câu "2 người lớn · 1 trẻ em · 1 em bé (...)"; loại nào bằng 0 thì bỏ. */
    GString *text = g_string_new(NULL);
    g_string_append_printf(text, "%d người lớn", g_booking.adults);
    if (g_booking.children) g_string_append_printf(text, " · %d trẻ em", g_booking.children);
    if (g_booking.infants) g_string_append_printf(text, " · %d em bé (ngồi cùng người lớn, không chọn ghế)", g_booking.infants);
    gtk_box_append(GTK_BOX(pax), ui_label(text->str, NULL));  /* GtkLabel tự sao chép chuỗi. */
    g_string_free(text, TRUE);                                /* TRUE: giải phóng cả bộ đệm. */
    gtk_box_append(GTK_BOX(pax), ui_label("Muốn đổi số khách hoặc hạng vé? Quay lại và tìm kiếm lại.", "muted"));
    gtk_box_append(GTK_BOX(s1.content), pax);

    /* Mọi chặng phải bán hạng vé đã chọn: on_seat_map_reply để fare = 0 khi không tìm thấy
     * hạng trong "fares". Thiếu thì báo lỗi và khóa Tiếp tục. */
    gboolean fare_ok = TRUE;
    for (int l = 0; l < g_booking.leg_count; l++)
        if (g_booking.leg[l].fare <= 0) fare_ok = FALSE;
    if (!fare_ok) {
        gtk_box_append(GTK_BOX(s1.content),
            ui_label("Chuyến này không bán hạng vé bạn đã chọn. Hãy chọn chuyến hoặc hạng khác.", "form-error"));
    }
    gtk_widget_set_sensitive(s1.next, fare_ok);
}

/*
 * Dựng khung bước 1 một lần lúc khởi động: tiêu đề, vùng nội dung trống (s1.content, được
 * dựng ở enter) và hàng nút [‹ Chọn chuyến khác ........ Tiếp tục ›].
 */
GtkWidget *step_flight_new(App *app) {
    GtkWidget *step = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_add_css_class(step, "booking-step");
    gtk_box_append(GTK_BOX(step), ui_label("Xem lại chuyến bay", "section-title"));
    gtk_box_append(GTK_BOX(step), ui_label("Kiểm tra giờ bay và điều kiện vé trước khi nhập thông tin hành khách.", "muted"));

    s1.content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_box_append(GTK_BOX(step), s1.content);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(actions, "step-actions");
    gtk_box_append(GTK_BOX(actions), ui_button("‹  Chọn chuyến khác", "secondary-button", G_CALLBACK(on_back), app));
    gtk_box_append(GTK_BOX(actions), ui_spacer());
    s1.next = ui_button("Tiếp tục: Thông tin hành khách  ›", "primary-button", G_CALLBACK(on_next), app);
    gtk_box_append(GTK_BOX(actions), s1.next);
    gtk_box_append(GTK_BOX(step), actions);
    return step;
}
