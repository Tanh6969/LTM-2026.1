/**
 * @file auth_page.c
 * @brief Màn đăng nhập/đăng ký (Đức Hiếu). Kiểm tra định dạng ở client trước khi gửi;
 *        server Go kiểm tra lại và khóa tạm sau 5 lần sai.
 */
#include "pages/auth_page.h"

#include <string.h>

#include "net/protocol.h"
#include "net/request.h"
#include "ui/widgets.h"
#include "util/format.h"
#include "util/json_util.h"

static struct {
    GtkWidget *login_email, *login_password, *login_error;
    GtkWidget *first, *last, *email, *phone, *password, *signup_error;
} auth;

#define EMAIL_REGEX "^[^[:space:]@]+@[^[:space:]@]+\\.[^[:space:]@]+$"

/* ---- Đăng nhập ---- */

/* Dùng chung cho AUTH_LOGIN và AUTH_RESUME: cả hai trả {sessionId, user:{name}}. */
static void apply_login(App *app, const NetReply *reply) {
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    JsonObject *user = json_obj(obj, "user");
    if (!user) {
        app_set_status(app, "Phản hồi đăng nhập không hợp lệ.");
        if (parser) g_object_unref(parser);
        return;
    }
    const char *session = json_str(obj, "sessionId");
    if (*session) app_save_session(app, session);
    app->is_admin = g_strcmp0(json_str(user, "role"), "admin") == 0;
    app_set_logged_in(app, TRUE, json_str(user, "name"));
    if (parser) g_object_unref(parser);
}

static void on_login_reply(App *app, const NetReply *reply) {
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        app_set_inline_error(auth.login_error, msg);
        app_set_status(app, msg);
        g_free(msg);
        return;
    }
    app_set_inline_error(auth.login_error, NULL);
    gtk_editable_set_text(GTK_EDITABLE(auth.login_password), "");
    apply_login(app, reply);
    app_set_status(app, "Đăng nhập thành công.");
    app_show_page(app, PAGE_HOME);
}

static void on_login_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    App *app = data;
    const char *email = gtk_editable_get_text(GTK_EDITABLE(auth.login_email));
    const char *password = gtk_editable_get_text(GTK_EDITABLE(auth.login_password));
    if (!*email || !*password) {
        app_set_inline_error(auth.login_error, "Nhập email và mật khẩu để đăng nhập.");
        return;
    }
    if (!g_regex_match_simple(EMAIL_REGEX, email, 0, 0)) {
        app_set_inline_error(auth.login_error, "Email chưa đúng định dạng, ví dụ ten@email.com.");
        return;
    }
    app_set_inline_error(auth.login_error, NULL);
    JsonBuilder *b = json_begin();
    json_add_str(b, "email", email);
    json_add_str(b, "password", password);
    app_set_status(app, "Đang đăng nhập...");
    net_request(app, MSG_LOGIN, json_finish(b), on_login_reply);
}

/* ---- Nối lại phiên khi mở app ---- */

static void on_resume_reply(App *app, const NetReply *reply) {
    if (reply->error) {
        app_set_status(app, "Chưa kết nối được server. Phiên sẽ được khôi phục khi có mạng.");
        return;
    }
    if (reply->status) { /* phiên hết hạn hoặc bị thu hồi */
        app_save_session(app, NULL);
        app_set_logged_in(app, FALSE, NULL);
        return;
    }
    apply_login(app, reply);
    app_set_status(app, "Đã khôi phục phiên đăng nhập.");
}

void auth_resume_saved_session(App *app) {
    if (!app->session_id) return;
    JsonBuilder *b = json_begin();
    json_add_str(b, "sessionId", app->session_id);
    net_request(app, MSG_RESUME, json_finish(b), on_resume_reply);
}

/* ---- Đăng xuất ---- */

static void on_logout_reply(App *app, const NetReply *reply) {
    /* Dù server trả lỗi (vd mất mạng) vẫn xóa phiên cục bộ để người dùng thực sự thoát. */
    if (reply->error) app_set_status(app, "Đã đăng xuất trên máy này (không liên lạc được server).");
    else app_set_status(app, "Đã đăng xuất.");
    app_save_session(app, NULL);
    app_set_logged_in(app, FALSE, NULL);
    app_show_page(app, PAGE_HOME);
}

void auth_logout_clicked(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    if (!app->logged_in) { app_show_page(app, PAGE_LOGIN); return; }
    net_request(app, MSG_LOGOUT, g_strdup("{}"), on_logout_reply);
}

/* ---- Đăng ký ---- */

static void on_register_reply(App *app, const NetReply *reply) {
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        app_set_inline_error(auth.signup_error, msg);
        app_set_status(app, msg);
        g_free(msg);
        return;
    }
    app_set_inline_error(auth.signup_error, NULL);
    /* Điền sẵn email vào form đăng nhập cho tiện. */
    gtk_editable_set_text(GTK_EDITABLE(auth.login_email), gtk_editable_get_text(GTK_EDITABLE(auth.email)));
    gtk_editable_set_text(GTK_EDITABLE(auth.password), "");
    app_set_status(app, "Đăng ký thành công. Hãy đăng nhập.");
    app_show_page(app, PAGE_LOGIN);
    gtk_widget_grab_focus(auth.login_password);
}

static gboolean strong_password(const char *p) {
    gboolean letter = FALSE, digit = FALSE;
    for (const char *c = p; *c; c++) {
        if (g_ascii_isalpha(*c)) letter = TRUE;
        if (g_ascii_isdigit(*c)) digit = TRUE;
    }
    size_t n = strlen(p);
    return n >= 8 && n <= 72 && letter && digit;
}

static void on_register_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    App *app = data;
    const char *first = gtk_editable_get_text(GTK_EDITABLE(auth.first));
    const char *last = gtk_editable_get_text(GTK_EDITABLE(auth.last));
    const char *email = gtk_editable_get_text(GTK_EDITABLE(auth.email));
    const char *phone = gtk_editable_get_text(GTK_EDITABLE(auth.phone));
    const char *password = gtk_editable_get_text(GTK_EDITABLE(auth.password));

    const char *error = NULL;
    if (!*first || !*last || !*email || !*phone || !*password)
        error = "Vui lòng điền đủ họ tên, email, số điện thoại và mật khẩu.";
    else if (!g_regex_match_simple(EMAIL_REGEX, email, 0, 0))
        error = "Email chưa đúng định dạng, ví dụ ten@email.com.";
    else if (!g_regex_match_simple("^[0-9]{10}$", phone, 0, 0))
        error = "Số điện thoại cần đúng 10 chữ số.";
    else if (!strong_password(password))
        error = "Mật khẩu cần 8–72 ký tự, có ít nhất một chữ cái và một chữ số.";
    app_set_inline_error(auth.signup_error, error);
    if (error) return;

    JsonBuilder *b = json_begin();
    json_add_str(b, "first_name", first);
    json_add_str(b, "last_name", last);
    json_add_str(b, "email", email);
    json_add_str(b, "password", password);
    json_add_str(b, "phone_number", phone);
    app_set_status(app, "Đang đăng ký...");
    net_request(app, MSG_REGISTER, json_finish(b), on_register_reply);
}

/* ---- Dựng giao diện ---- */

static void on_switch_page(GtkButton *button, gpointer data) {
    app_show_page(data, g_object_get_data(G_OBJECT(button), "page"));
}

GtkWidget *auth_page_new(App *app, gboolean signup) {
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(page, "auth-page");
    GtkWidget *card = ui_card("auth-card", 15);
    gtk_widget_set_size_request(card, 460, -1);
    gtk_widget_set_halign(card, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(card, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand(card, TRUE);
    gtk_box_append(GTK_BOX(page), card);

    gtk_box_append(GTK_BOX(card), ui_label(signup ? "Tạo tài khoản" : "Đăng nhập", "auth-title"));
    gtk_box_append(GTK_BOX(card), ui_label(signup
        ? "Thành viên được tự điền thông tin liên hệ và xem lại vé đã đặt."
        : "Chào mừng trở lại! Bạn vẫn có thể đặt vé mà không cần đăng nhập.", "muted"));

    GtkWidget *error = ui_label("", "form-error");
    gtk_widget_set_visible(error, FALSE);
    gtk_box_append(GTK_BOX(card), error);

    GtkWidget *last_entry; /* ô cuối: Enter = gửi form */
    GCallback submit = signup ? G_CALLBACK(on_register_clicked) : G_CALLBACK(on_login_clicked);
    if (signup) {
        auth.signup_error = error;
        GtkWidget *names = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        ui_field(names, "HỌ", "Nguyễn", &auth.last, FALSE);
        ui_field(names, "TÊN", "Văn An", &auth.first, FALSE);
        gtk_box_append(GTK_BOX(card), names);
        ui_field(card, "EMAIL", "you@example.com", &auth.email, FALSE);
        ui_field(card, "SỐ ĐIỆN THOẠI", "10 chữ số", &auth.phone, FALSE);
        ui_field(card, "MẬT KHẨU", "Ít nhất 8 ký tự, có chữ và số", &auth.password, TRUE);
        last_entry = auth.password;
    } else {
        auth.login_error = error;
        ui_field(card, "EMAIL", "you@example.com", &auth.login_email, FALSE);
        ui_field(card, "MẬT KHẨU", "Nhập mật khẩu", &auth.login_password, TRUE);
        last_entry = auth.login_password;
    }
    g_signal_connect(last_entry, "activate", submit, app);

    GtkWidget *button = ui_button(signup ? "Đăng ký" : "Đăng nhập", "primary-button", submit, app);
    gtk_widget_set_margin_top(button, 10);
    gtk_box_append(GTK_BOX(card), button);

    GtkWidget *link = ui_button(signup ? "Đã có tài khoản? Đăng nhập" : "Chưa có tài khoản? Đăng ký ngay",
                                "link-button", G_CALLBACK(on_switch_page), app);
    g_object_set_data(G_OBJECT(link), "page", (gpointer)(signup ? PAGE_LOGIN : PAGE_SIGNUP));
    gtk_widget_set_halign(link, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(card), link);
    return page;
}
