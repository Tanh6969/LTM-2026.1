/**
 * @file tickets_page.c
 * @brief Vé của tôi: tra cứu một đơn bằng PNR + email (BOOKING_LOOKUP, không cần đăng nhập),
 *        danh sách đơn của tài khoản (BOOKING_HISTORY), gửi lại vé và hủy đơn (BOOKING_CANCEL).
 *        Mỗi đơn hiển thị bằng ticket_view_booking().
 *
 * Hủy đơn gồm hai request: lần đầu preview=1 để server tính tiền hoàn, hiện hộp xác nhận,
 * người dùng đồng ý mới gửi lần hai. Client không tự tính phí vì giá trị đúng nằm ở server.
 */
#include "pages/tickets_page.h"

#include "booking/ticket_export.h"
#include "booking/ticket_view.h"
#include "net/protocol.h"
#include "net/request.h"
#include "ui/widgets.h"
#include "util/format.h"
#include "util/json_util.h"

static struct {
    GtkWidget *list;
    GtkWidget *pnr, *email, *lookup_error;
    gboolean   showing_lookup;   /* TRUE: danh sách đang là kết quả tra cứu, không phải lịch sử */
} tp;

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

static void on_resend_reply(App *app, const NetReply *reply) {
    if (report_error(app, reply)) return;
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    /* emailEnabled = server có bật gửi email (MAILER_ADDRESS) hay không */
    gboolean email = obj && json_object_get_boolean_member_with_default(obj, "emailEnabled", FALSE);
    app_set_status(app, email ? "Đã xếp hàng gửi lại vé. Kiểm tra hộp thư của email liên hệ sau ít phút."
                              : "Đã xếp hàng tạo lại vé và SMS mô phỏng. Server chưa bật gửi email.");
    g_clear_object(&parser);
}

static void on_resend_clicked(GtkButton *button, gpointer app) {
    net_request(app, MSG_TICKET_RESEND, json_finish(booking_ref(button)), on_resend_reply);
}

/* ========================================================================= */
/* Hủy đơn                                                                    */
/* ========================================================================= */

static void show_single_booking(App *app, const NetReply *reply);

/* Dữ liệu sống trong lúc hộp xác nhận đang mở. */
typedef struct {
    App *app;
    char *pnr, *email;
} CancelRequest;

static void on_cancel_reply(App *app, const NetReply *reply) {
    if (report_error(app, reply)) return;
    if (tp.showing_lookup || !app->logged_in) show_single_booking(app, reply);
    else tickets_page_open(NULL, app);   /* tải lại cả danh sách */
    app_set_status(app, "Đã hủy đơn và hoàn tiền (mô phỏng).");
}

static void on_cancel_confirmed(GObject *source, GAsyncResult *result, gpointer data) {
    CancelRequest *c = data;
    if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL) == 1) {
        JsonBuilder *b = json_begin();
        json_add_str(b, "pnr", c->pnr);
        json_add_str(b, "email", c->email);
        app_set_status(c->app, "Đang hủy đơn...");
        net_request(c->app, MSG_BOOKING_CANCEL, json_finish(b), on_cancel_reply);
    }
    g_free(c->pnr);
    g_free(c->email);
    g_free(c);
}

static void on_cancel_preview(App *app, const NetReply *reply) {
    if (report_error(app, reply)) return;
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    CancelRequest *c = g_new0(CancelRequest, 1);
    c->app = app;
    c->pnr = g_strdup(json_str(obj, "pnr"));
    c->email = g_strdup(json_str(obj, "email"));

    char *total = fmt_money(json_int(obj, "totalAmount"));
    char *fee = fmt_money(json_int(obj, "cancelFee"));
    char *refund = fmt_money(json_int(obj, "refundAmount"));
    char *detail = g_strdup_printf("Đã thanh toán: %s\nPhí hủy: %s\nSố tiền hoàn (mô phỏng): %s\n\n"
                                   "Toàn bộ vé trong đơn sẽ bị hủy và không khôi phục được.", total, fee, refund);
    GtkAlertDialog *dialog = gtk_alert_dialog_new("Hủy đơn %s?", c->pnr);
    gtk_alert_dialog_set_detail(dialog, detail);
    gtk_alert_dialog_set_buttons(dialog, (const char *const[]){"Giữ lại vé", "Hủy đơn", NULL});
    gtk_alert_dialog_set_cancel_button(dialog, 0);   /* Esc / đóng hộp = giữ lại vé */
    gtk_alert_dialog_choose(dialog, GTK_WINDOW(app->window), NULL, on_cancel_confirmed, c);
    g_object_unref(dialog);
    g_free(detail); g_free(refund); g_free(fee); g_free(total);
    if (parser) g_object_unref(parser);
}

static void on_cancel_clicked(GtkButton *button, gpointer app) {
    JsonBuilder *b = booking_ref(button);
    json_builder_set_member_name(b, "preview");
    json_builder_add_boolean_value(b, TRUE);
    net_request(app, MSG_BOOKING_CANCEL, json_finish(b), on_cancel_preview);
}

/* ========================================================================= */
/* Hiển thị đơn                                                               */
/* ========================================================================= */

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
    gtk_box_append(GTK_BOX(actions), booking_button(app, booking, "Hủy đơn", G_CALLBACK(on_cancel_clicked)));
    gtk_box_append(GTK_BOX(actions), booking_button(app, booking, "Gửi lại vé", G_CALLBACK(on_resend_clicked)));
    gtk_box_append(GTK_BOX(actions), ticket_export_button(app, card, json_str(booking, "pnr"), "secondary-button"));
    gtk_box_append(GTK_BOX(wrap), actions);
    gtk_box_append(GTK_BOX(tp.list), wrap);
}

static void show_single_booking(App *app, const NetReply *reply) {
    JsonParser *parser = NULL;
    JsonObject *booking = json_parse_object(reply->body, &parser);
    ui_clear_box(tp.list);
    if (booking) append_booking(app, booking);
    tp.showing_lookup = TRUE;
    if (parser) g_object_unref(parser);
}

/* ========================================================================= */
/* Tra cứu                                                                    */
/* ========================================================================= */

static void on_lookup_reply(App *app, const NetReply *reply) {
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        app_set_inline_error(tp.lookup_error, msg);
        g_free(msg);
        return;
    }
    app_set_inline_error(tp.lookup_error, NULL);
    show_single_booking(app, reply);
    app_set_status(app, "Đã tìm thấy đơn đặt chỗ.");
}

static void on_lookup(GtkWidget *widget, gpointer app) {
    (void)widget;
    JsonBuilder *b = json_begin();
    json_add_str(b, "pnr", gtk_editable_get_text(GTK_EDITABLE(tp.pnr)));
    json_add_str(b, "email", gtk_editable_get_text(GTK_EDITABLE(tp.email)));
    net_request(app, MSG_BOOKING_LOOKUP, json_finish(b), on_lookup_reply);
}

static GtkWidget *build_lookup_card(App *app) {
    GtkWidget *card = ui_card("content-card", 10);
    gtk_box_append(GTK_BOX(card), ui_label("Tra cứu đơn đặt chỗ", "card-title"));
    gtk_box_append(GTK_BOX(card), ui_label("Dùng được cả với vé đặt khi chưa đăng nhập.", "muted"));
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    ui_field(row, "MÃ ĐẶT CHỖ (PNR)", "6 ký tự, ví dụ AB23CD", &tp.pnr, FALSE);
    gtk_entry_set_max_length(GTK_ENTRY(tp.pnr), 6);
    ui_field(row, "EMAIL LIÊN HỆ", "Email đã nhập khi đặt vé", &tp.email, FALSE);
    gtk_entry_set_input_purpose(GTK_ENTRY(tp.email), GTK_INPUT_PURPOSE_EMAIL);
    g_signal_connect(tp.pnr, "activate", G_CALLBACK(on_lookup), app);
    g_signal_connect(tp.email, "activate", G_CALLBACK(on_lookup), app);
    GtkWidget *button = ui_button("Tra cứu", "primary-button", G_CALLBACK(on_lookup), app);
    gtk_widget_set_valign(button, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(row), button);
    gtk_box_append(GTK_BOX(card), row);
    tp.lookup_error = ui_label("", "form-error");
    gtk_widget_set_visible(tp.lookup_error, FALSE);
    gtk_box_append(GTK_BOX(card), tp.lookup_error);
    return card;
}

/* ========================================================================= */
/* Lịch sử đặt vé của tài khoản                                               */
/* ========================================================================= */

static void on_history_reply(App *app, const NetReply *reply) {
    if (tp.showing_lookup) return;   /* người dùng đã tra cứu đơn khác trong lúc chờ */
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

void tickets_page_open(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    app_show_page(app, PAGE_TICKETS);
    app_set_inline_error(tp.lookup_error, NULL);
    tp.showing_lookup = FALSE;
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

GtkWidget *tickets_page_new(App *app) {
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *page = ui_card("section", 14);
    gtk_widget_set_size_request(page, 860, -1);
    gtk_widget_set_halign(page, GTK_ALIGN_CENTER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), page);

    gtk_box_append(GTK_BOX(page), ui_label("QUẢN LÝ ĐẶT VÉ", "section-kicker"));
    gtk_box_append(GTK_BOX(page), ui_label("Vé của tôi", "section-title"));
    gtk_box_append(GTK_BOX(page), build_lookup_card(app));
    tp.list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_box_append(GTK_BOX(page), tp.list);
    return scroll;
}
