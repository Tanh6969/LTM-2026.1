/**
 * @file step_done.c
 * @brief Bước 5 — Hoàn tất: mã đặt chỗ, thẻ lên máy bay từng hành khách, thông tin thanh toán.
 *        Nội dung dựng từ phản hồi PAYMENT_PAY (dữ liệu thật trong DB, không tự sinh ở client).
 *        Khứ hồi: thẻ lên máy bay chia hai nhóm "Chiều đi" và "Chiều về" theo flightId của từng vé.
 *
 * Bước này không có hàm enter: step_payment.c gọi step_done_show(obj) với JSON phản hồi
 * PAYMENT_PAY ngay trước khi booking_go(STEP_DONE). Nút "Tải vé (PDF)" chụp lại toàn bộ
 * vùng s5.content thành file PDF (ticket_export.c).
 */
#include "booking/booking_steps.h"  /* MAX_LEGS, LEG_OUT/LEG_BACK; kéo theo core/app.h, json-glib */

#include "booking/ticket_export.h"  /* ticket_export_button: nút Tải vé (PDF) */
#include "booking/ticket_view.h"    /* ticket_view_pass: thẻ lên máy bay của một hành khách */
#include "pages/home_page.h"        /* home_page_focus_search: nút "Về trang chủ" */
#include "pages/tickets_page.h"     /* tickets_page_open: nút "Xem vé của tôi" */
#include "ui/widgets.h"             /* ui_card, ui_label, ui_key_value, ui_button, ui_spacer, ui_clear_box */
#include "util/format.h"            /* fmt_money, fmt_time */
#include "util/json_util.h"         /* json_obj, json_arr, json_str, json_int */

/* Widget của bước 5 (s5 = step 5). */
static struct {
    GtkWidget *content;     /**< vùng dựng lại mỗi lần thanh toán xong; cũng là nguồn xuất PDF */
    GtkWidget *my_tickets;  /**< nút "Xem vé của tôi" (chỉ hiện khi đã đăng nhập) */
    GtkWidget *download;  /**< nút Tải vé (PDF), xuất toàn bộ s5.content */
} s5;

/* "Về trang chủ": mở trang chủ và đặt con trỏ vào form tìm chuyến. */
static void on_home(GtkButton *button, gpointer app) {
    (void)button;
    home_page_focus_search(app);
}

/* "Đặt chuyến khác": quay lại danh sách kết quả tìm kiếm gần nhất. */
static void on_other_flight(GtkButton *button, gpointer app) {
    (void)button;
    app_show_page(app, PAGE_FLIGHTS);
}

/*
 * Dựng màn hình Hoàn tất từ JSON tóm tắt đơn đã thanh toán (@p booking, dạng mô tả trong
 * ticket_view.h; có thêm "returnFlight" nếu khứ hồi). Gồm:
 *   lời chúc + PNR → thẻ lên máy bay (nhóm theo chặng) → thông tin thanh toán.
 * @p booking thuộc parser của người gọi; mọi chuỗi cần giữ lâu hơn đều được sao chép.
 */
void step_done_show(App *app, JsonObject *booking) {
    ui_clear_box(s5.content);

    /* ---- Lời chúc mừng ---- */
    GtkWidget *hero = ui_card("done-hero", 8);
    GtkWidget *check = ui_label("✓", "done-check");
    gtk_label_set_xalign(GTK_LABEL(check), 0.5);
    gtk_widget_set_halign(check, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(hero), check);
    GtkWidget *title = ui_label("Đặt vé thành công!", "done-title");
    gtk_label_set_xalign(GTK_LABEL(title), 0.5);
    gtk_box_append(GTK_BOX(hero), title);
    JsonObject *contact = json_obj(booking, "contact");
    char *sub = g_strdup_printf("Vé điện tử đã được ghi nhận cho %s. Dùng mã đặt chỗ cùng email này để tra cứu vé.",
                                json_str(contact, "email"));
    GtkWidget *subtitle = ui_label(sub, "muted");
    gtk_label_set_xalign(GTK_LABEL(subtitle), 0.5);
    gtk_box_append(GTK_BOX(hero), subtitle);
    g_free(sub);
    GtkWidget *pnr = ui_label(json_str(booking, "pnr"), "done-pnr");
    gtk_label_set_xalign(GTK_LABEL(pnr), 0.5);
    gtk_label_set_selectable(GTK_LABEL(pnr), TRUE);  /* Cho phép bôi đen để sao chép PNR. */
    gtk_widget_set_halign(pnr, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(hero), ui_label("MÃ ĐẶT CHỖ", "done-caption"));
    gtk_box_append(GTK_BOX(hero), pnr);
    gtk_box_append(GTK_BOX(s5.content), hero);

    /* ---- Thẻ lên máy bay (khứ hồi: nhóm chiều đi trước, chiều về sau) ---- */
    JsonArray *tickets = json_arr(booking, "tickets");
    guint n = tickets ? json_array_get_length(tickets) : 0;
    JsonObject *legs[MAX_LEGS] = {json_obj(booking, "flight"), json_obj(booking, "returnFlight")};
    /* Đọc số chặng từ phản hồi server thay vì g_booking: hiển thị đúng thứ server đã lưu. */
    int leg_count = legs[LEG_BACK] ? 2 : 1;
    /* Vòng ngoài: mỗi chặng một nhóm có tiêu đề. Vòng trong: duyệt mọi vé, chỉ thêm vé
     * thuộc chặng đang xét (mảng tickets trộn lẫn vé hai chiều). */
    for (int l = 0; l < leg_count; l++) {
        if (leg_count == 1) {
            gtk_box_append(GTK_BOX(s5.content), ui_label("Thẻ lên máy bay", "card-title"));
        } else {
            char *caption = g_strdup_printf("Thẻ lên máy bay — %s: %s → %s · %s", l == LEG_OUT ? "Chiều đi" : "Chiều về",
                                            json_str(legs[l], "departureCity"), json_str(legs[l], "arrivalCity"),
                                            json_str(legs[l], "flightNumber"));
            gtk_box_append(GTK_BOX(s5.content), ui_label(caption, "card-title"));
            g_free(caption);
        }
        for (guint i = 0; i < n; i++) {
            JsonObject *t = json_array_get_object_element(tickets, i);
            /* Vé chiều về có flightId của returnFlight; mọi vé còn lại thuộc chiều đi. */
            gboolean is_back = leg_count == 2 &&
                g_strcmp0(json_str(t, "flightId"), json_str(legs[LEG_BACK], "flightId")) == 0;
            /* Vé chiều về chỉ vào nhóm l = LEG_BACK, vé chiều đi chỉ vào nhóm LEG_OUT. */
            if (is_back == (l == LEG_BACK)) gtk_box_append(GTK_BOX(s5.content), ticket_view_pass(booking, t));
        }
    }

    /* ---- Thanh toán ---- */
    GtkWidget *pay = ui_card("content-card", 8);
    gtk_box_append(GTK_BOX(pay), ui_label("Thông tin thanh toán", "card-title"));
    JsonObject *payment = json_obj(booking, "payment");
    char *total = fmt_money(json_int(booking, "totalAmount"));
    gtk_box_append(GTK_BOX(pay), ui_key_value("Tổng tiền", total, "flight-price", NULL));
    g_free(total);
    if (payment) {  /* Server có thể không gửi chi tiết giao dịch; khi đó chỉ hiện tổng tiền. */
        const char *method = json_str(payment, "method");
        gtk_box_append(GTK_BOX(pay), ui_key_value("Phương thức",
            g_strcmp0(method, "card") == 0 ? "Thẻ (mô phỏng)" : "Ví điện tử (mô phỏng)", NULL, NULL));
        gtk_box_append(GTK_BOX(pay), ui_key_value("Nhà cung cấp", json_str(payment, "provider"), NULL, NULL));
        gtk_box_append(GTK_BOX(pay), ui_key_value("Mã giao dịch", json_str(payment, "reference"), NULL, NULL));
        char *paid = fmt_time(json_str(payment, "paidAt"), "%H:%M %d/%m/%Y");
        gtk_box_append(GTK_BOX(pay), ui_key_value("Thời gian", paid, NULL, NULL));
        g_free(paid);
    }
    gtk_box_append(GTK_BOX(s5.content), pay);

    /* Gắn PNR mới vào nút Tải vé để đặt tên file Ve-<PNR>.pdf. set_data_full với g_free:
     * giá trị cũ (của đơn trước) được GLib tự giải phóng khi bị thay. */
    g_object_set_data_full(G_OBJECT(s5.download), "export-pnr", g_strdup(json_str(booking, "pnr")), g_free);
    /* Khách vãng lai không có trang "Vé của tôi" nên ẩn nút đó. */
    gtk_widget_set_visible(s5.my_tickets, app->logged_in);
    app_set_status(app, "Thanh toán thành công. Bấm \"Tải vé (PDF)\" để lưu vé điện tử về máy.");
}

/*
 * Dựng khung bước 5 một lần lúc khởi động: cột rộng cố định 820 px căn giữa, vùng nội
 * dung trống (dựng ở step_done_show) và hàng nút.
 * Nút Tải vé được tạo với nguồn xuất là s5.content và PNR rỗng (gán sau khi thanh toán).
 */
GtkWidget *step_done_new(App *app) {
    GtkWidget *step = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_add_css_class(step, "booking-step");
    gtk_widget_set_size_request(step, 820, -1);
    gtk_widget_set_halign(step, GTK_ALIGN_CENTER);

    s5.content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_box_append(GTK_BOX(step), s5.content);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(actions, "step-actions");
    gtk_box_append(GTK_BOX(actions), ui_button("Về trang chủ", "secondary-button", G_CALLBACK(on_home), app));
    gtk_box_append(GTK_BOX(actions), ui_button("Đặt chuyến khác", "secondary-button", G_CALLBACK(on_other_flight), app));
    gtk_box_append(GTK_BOX(actions), ui_spacer());
    s5.my_tickets = ui_button("Xem vé của tôi  ›", "secondary-button", G_CALLBACK(tickets_page_open), app);
    gtk_box_append(GTK_BOX(actions), s5.my_tickets);
    s5.download = ticket_export_button(app, s5.content, NULL, "primary-button");
    gtk_box_append(GTK_BOX(actions), s5.download);
    gtk_box_append(GTK_BOX(step), actions);
    return step;
}
