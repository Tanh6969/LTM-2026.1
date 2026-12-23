/**
 * @file tickets_page.c
 * @brief Vé của tôi: danh sách đơn của tài khoản đang đăng nhập (BOOKING_HISTORY), kèm nút
 *        gửi lại vé và tải vé PDF. Mỗi đơn hiển thị bằng ticket_view_booking().
 *
 * Chỉ theo dõi được các chuyến do chính tài khoản đặt: chưa đăng nhập thì chỉ hiện thẻ nhắc
 * đăng nhập. Không có tra cứu bằng PNR và không có hủy đơn / hoàn tiền.
 */
#include "pages/tickets_page.h"     /* tickets_page_new, tickets_page_open */

#include "booking/ticket_export.h"  /* ticket_export_button: nút Tải vé (PDF) cho từng đơn */
#include "booking/ticket_view.h"    /* ticket_view_booking: thẻ hiển thị một đơn */
#include "net/protocol.h"           /* MSG_BOOKING_HISTORY, MSG_TICKET_RESEND */
#include "net/request.h"            /* net_request */
#include "ui/widgets.h"             /* ui_card, ui_label, ui_button, ui_clear_box */
#include "util/format.h"            /* fmt_reply_error */
#include "util/json_util.h"         /* json_begin/add_str/finish, json_parse_object, json_str/obj/arr */

/* Widget + trạng thái của trang Vé của tôi (tp = tickets page). */
static struct {
    GtkWidget *list;   /* vùng chứa các thẻ đơn hoặc dòng thông báo */
} tp;

/* Thay vùng danh sách bằng một dòng chữ căn giữa (đang tải, rỗng, lỗi). */
static void show_message(const char *text, const char *css) {
    ui_clear_box(tp.list);
    GtkWidget *label = ui_label(text, css);
    gtk_label_set_xalign(GTK_LABEL(label), 0.5);
    gtk_box_append(GTK_BOX(tp.list), label);
}

/* Lỗi mạng hoặc lỗi nghiệp vụ: hiện ở thanh trạng thái. TRUE nếu reply thất bại. */
static gboolean report_error(App *app, const NetReply *reply) {
    if (!reply->error && !reply->status) return FALSE;
    char *msg = fmt_reply_error(reply);
    app_set_status(app, msg);
    g_free(msg);
    return TRUE;
}

/* Nút "Đăng nhập" trong thẻ nhắc của khách chưa đăng nhập. */
static void on_go_login(GtkButton *button, gpointer app) {
    (void)button;
    app_show_page(app, PAGE_LOGIN);
}

/* Payload {pnr, email} lấy từ data gắn trên nút của từng đơn. */
static JsonBuilder *booking_ref(GtkButton *button) {
    JsonBuilder *b = json_begin();
    json_add_str(b, "pnr", g_object_get_data(G_OBJECT(button), "pnr"));
    json_add_str(b, "email", g_object_get_data(G_OBJECT(button), "email"));
    return b;
}

/* ========================================================================= */
/* Gửi lại vé                                                                 */
/* ========================================================================= */

/* Kết quả MSG_TICKET_RESEND. Server chỉ "xếp hàng" công việc (tạo lại HTML/PDF có QR,
 * gửi email nếu bật, SMS mô phỏng) rồi trả lời ngay, nên câu báo nói "đã xếp hàng". */
static void on_resend_reply(App *app, const NetReply *reply) {
    if (report_error(app, reply)) return;
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    /* emailEnabled = server có bật gửi email (MAILER_ADDRESS) hay không */
    gboolean email = obj && json_object_get_boolean_member_with_default(obj, "emailEnabled", FALSE);
    app_set_status(app, email ? "Đã xếp hàng gửi lại vé. Kiểm tra hộp thư của email liên hệ sau ít phút."
                              : "Đã xếp hàng tạo lại vé và SMS mô phỏng. Server chưa bật gửi email.");
    g_clear_object(&parser);  /* unref nếu khác NULL rồi gán NULL. */
}

/* Nút "Gửi lại vé" của một đơn. Server giới hạn 1 lần/phút (TICKET_RESEND_TOO_SOON). */
static void on_resend_clicked(GtkButton *button, gpointer app) {
    net_request(app, MSG_TICKET_RESEND, json_finish(booking_ref(button)), on_resend_reply);
}

/* ========================================================================= */
/* Hiển thị đơn                                                               */
/* ========================================================================= */

/* Nút thao tác trên một đơn: gắn bản sao PNR và email liên hệ vào nút (g_free tự động
 * khi nút bị hủy) để callback dựng payload bằng booking_ref. */
static GtkWidget *booking_button(App *app, JsonObject *booking, const char *text, GCallback callback) {
    GtkWidget *button = ui_button(text, "secondary-button", callback, app);
    g_object_set_data_full(G_OBJECT(button), "pnr", g_strdup(json_str(booking, "pnr")), g_free);
    g_object_set_data_full(G_OBJECT(button), "email",
                           g_strdup(json_str(json_obj(booking, "contact"), "email")), g_free);
    return button;
}

/* Thẻ đơn; đơn đã thanh toán có thêm hàng nút (nằm ngoài thẻ nên không bị in vào PDF). */
static void append_booking(App *app, JsonObject *booking) {
    GtkWidget *card = ticket_view_booking(booking);
    if (g_strcmp0(json_str(booking, "status"), "confirmed") != 0) {
        gtk_box_append(GTK_BOX(tp.list), card);
        return;
    }
    GtkWidget *wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_box_append(GTK_BOX(wrap), card);
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(actions, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(actions), booking_button(app, booking, "Gửi lại vé", G_CALLBACK(on_resend_clicked)));
    gtk_box_append(GTK_BOX(actions), ticket_export_button(app, card, json_str(booking, "pnr"), "secondary-button"));
    gtk_box_append(GTK_BOX(wrap), actions);
    gtk_box_append(GTK_BOX(tp.list), wrap);
}

/* ========================================================================= */
/* Lịch sử đặt vé của tài khoản                                               */
/* ========================================================================= */

/* Kết quả MSG_BOOKING_HISTORY: {data:[đơn, ...]}, mỗi đơn một thẻ. */
static void on_history_reply(App *app, const NetReply *reply) {
    if (!app->logged_in) return;   /* đã đăng xuất trong lúc chờ phản hồi */
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        show_message(msg, "form-error");
        app_set_status(app, msg);
        g_free(msg);
        return;
    }
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    JsonArray *items = json_arr(obj, "data");
    guint n = items ? json_array_get_length(items) : 0;
    if (n == 0) show_message("Bạn chưa có đơn đặt vé nào. Hãy tìm chuyến bay ở trang chủ.", "empty-state");
    else {
        ui_clear_box(tp.list);
        for (guint i = 0; i < n; i++) append_booking(app, json_array_get_object_element(items, i));
    }
    if (parser) g_object_unref(parser);
    app_set_status(app, "Đã tải danh sách vé.");
}

/*
 * Mở trang "Vé của tôi" (từ menu hoặc bước Hoàn tất). Chưa đăng nhập thì hiện thẻ nhắc
 * đăng nhập, đã đăng nhập thì gửi MSG_BOOKING_HISTORY. button có thể NULL khi gọi trực tiếp.
 */
void tickets_page_open(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    app_show_page(app, PAGE_TICKETS);
    if (!app->logged_in) {
        ui_clear_box(tp.list);
        GtkWidget *box = ui_card("empty-card", 12);
        gtk_box_append(GTK_BOX(box), ui_label("Đăng nhập để xem toàn bộ vé bạn đã đặt.", "card-title"));
        GtkWidget *login = ui_button("Đăng nhập", "secondary-button", G_CALLBACK(on_go_login), app);
        gtk_widget_set_halign(login, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(box), login);
        gtk_box_append(GTK_BOX(tp.list), box);
        return;
    }
    show_message("Đang tải vé...", "muted");
    net_request(app, MSG_BOOKING_HISTORY, g_strdup("{}"), on_history_reply);
}

/* Dựng trang một lần lúc khởi động: cột 860 px căn giữa, cuộn dọc; tiêu đề và vùng
 * danh sách (rỗng tới khi mở trang). */
GtkWidget *tickets_page_new(App *app) {
    (void)app;
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *page = ui_card("section", 14);
    gtk_widget_set_size_request(page, 860, -1);
    gtk_widget_set_halign(page, GTK_ALIGN_CENTER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), page);

    gtk_box_append(GTK_BOX(page), ui_label("QUẢN LÝ ĐẶT VÉ", "section-kicker"));
    gtk_box_append(GTK_BOX(page), ui_label("Vé của tôi", "section-title"));
    tp.list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_box_append(GTK_BOX(page), tp.list);
    return scroll;
}
