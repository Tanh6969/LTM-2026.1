/**
 * @file tickets_page.c
 * @brief Vé của tôi: gửi BOOKING_HISTORY, mỗi đơn hiển thị bằng ticket_view_booking().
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
} tp;

static void show_message(const char *text, const char *css) {
    ui_clear_box(tp.list);
    GtkWidget *label = ui_label(text, css);
    gtk_label_set_xalign(GTK_LABEL(label), 0.5);
    gtk_box_append(GTK_BOX(tp.list), label);
}

static void on_go_login(GtkButton *button, gpointer app) {
    (void)button;
    app_show_page(app, PAGE_LOGIN);
}

static void on_resend_reply(App *app, const NetReply *reply) {
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        app_set_status(app, msg);
        g_free(msg);
    } else {
        app_set_status(app, "Đã xếp hàng tạo lại PDF/QR và SMS mô phỏng. Xem TicketOutbox, SmsOutbox trên server.");
    }
}

static void on_resend_clicked(GtkButton *button, gpointer data) {
    App *app = data;
    JsonBuilder *b = json_begin();
    const char *pnr = g_object_get_data(G_OBJECT(button), "resend-pnr");
    const char *email = g_object_get_data(G_OBJECT(button), "resend-email");
    GtkWidget *pnr_entry = g_object_get_data(G_OBJECT(button), "resend-pnr-entry");
    GtkWidget *email_entry = g_object_get_data(G_OBJECT(button), "resend-email-entry");
    if (pnr_entry) pnr = gtk_editable_get_text(GTK_EDITABLE(pnr_entry));
    if (email_entry) email = gtk_editable_get_text(GTK_EDITABLE(email_entry));
    json_add_str(b, "pnr", pnr ? pnr : "");
    json_add_str(b, "email", email ? email : "");
    net_request(app, MSG_TICKET_RESEND, json_finish(b), on_resend_reply);
}

static void on_history_reply(App *app, const NetReply *reply) {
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
    if (n == 0) {
        show_message("Bạn chưa có đơn đặt vé nào. Hãy tìm chuyến bay ở trang chủ.", "empty-state");
    } else {
        ui_clear_box(tp.list);
        for (guint i = 0; i < n; i++) {
            JsonObject *booking = json_array_get_object_element(items, i);
            GtkWidget *card = ticket_view_booking(booking);
            if (g_strcmp0(json_str(booking, "status"), "confirmed") != 0) {
                gtk_box_append(GTK_BOX(tp.list), card);
                continue;
            }
            /* Đơn đã thanh toán: thêm nút tải vé ngay dưới thẻ (nút nằm ngoài thẻ nên không bị in vào PDF). */
            GtkWidget *wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
            gtk_box_append(GTK_BOX(wrap), card);
            GtkWidget *download = ticket_export_button(app, card, json_str(booking, "pnr"), "secondary-button");
            gtk_widget_set_halign(download, GTK_ALIGN_END);
            gtk_box_append(GTK_BOX(wrap), download);
            GtkWidget *resend = ui_button("Gửi lại vé/SMS demo", "secondary-button", G_CALLBACK(on_resend_clicked), app);
            g_object_set_data_full(G_OBJECT(resend), "resend-pnr", g_strdup(json_str(booking, "pnr")), g_free);
            g_object_set_data_full(G_OBJECT(resend), "resend-email", g_strdup(json_str(json_obj(booking, "contact"), "email")), g_free);
            gtk_widget_set_halign(resend, GTK_ALIGN_END);
            gtk_box_append(GTK_BOX(wrap), resend);
            gtk_box_append(GTK_BOX(tp.list), wrap);
        }
    }
    if (parser) g_object_unref(parser);
    app_set_status(app, "Đã tải danh sách vé.");
}

void tickets_page_open(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    app_show_page(app, PAGE_TICKETS);
    if (!app->logged_in) {
        ui_clear_box(tp.list);
        GtkWidget *box = ui_card("empty-card", 12);
        gtk_box_append(GTK_BOX(box), ui_label("Đăng nhập để xem các vé bạn đã đặt.", "card-title"));
        gtk_box_append(GTK_BOX(box), ui_label("Vé đặt khi chưa đăng nhập vẫn có hiệu lực; giữ lại mã đặt chỗ (PNR) và email liên hệ.", "muted"));
        gtk_box_append(GTK_BOX(box), ui_label("Gửi lại vé/SMS mô phỏng bằng mã đặt chỗ và email liên hệ:", "muted"));
        GtkWidget *pnr_entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(pnr_entry), "Mã đặt chỗ (PNR)");
        gtk_box_append(GTK_BOX(box), pnr_entry);
        GtkWidget *email_entry = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(email_entry), "Email liên hệ");
        gtk_entry_set_input_purpose(GTK_ENTRY(email_entry), GTK_INPUT_PURPOSE_EMAIL);
        gtk_box_append(GTK_BOX(box), email_entry);
        GtkWidget *resend = ui_button("Gửi lại vé/SMS demo", "secondary-button", G_CALLBACK(on_resend_clicked), app);
        g_object_set_data(G_OBJECT(resend), "resend-pnr-entry", pnr_entry);
        g_object_set_data(G_OBJECT(resend), "resend-email-entry", email_entry);
        gtk_widget_set_halign(resend, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(box), resend);
        GtkWidget *login = ui_button("Đăng nhập", "primary-button", G_CALLBACK(on_go_login), app);
        gtk_widget_set_halign(login, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(box), login);
        gtk_box_append(GTK_BOX(tp.list), box);
        return;
    }
    show_message("Đang tải vé...", "muted");
    net_request(app, MSG_BOOKING_HISTORY, g_strdup("{}"), on_history_reply);
}

GtkWidget *tickets_page_new(App *app) {
    (void)app;
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *page = ui_card("section", 14);
    gtk_widget_set_size_request(page, 860, -1);
    gtk_widget_set_halign(page, GTK_ALIGN_CENTER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), page);

    gtk_box_append(GTK_BOX(page), ui_label("TÀI KHOẢN CỦA BẠN", "section-kicker"));
    gtk_box_append(GTK_BOX(page), ui_label("Vé của tôi", "section-title"));
    tp.list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_box_append(GTK_BOX(page), tp.list);
    return scroll;
}
