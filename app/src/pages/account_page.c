/**
 * @file account_page.c
 * @brief Trang tài khoản (Đức Hiếu): xem/sửa hồ sơ, đổi mật khẩu.
 */
#include "pages/account_page.h"

#include "net/protocol.h"
#include "net/request.h"
#include "ui/widgets.h"
#include "util/format.h"
#include "util/json_util.h"

static struct {
    GtkWidget *error, *notice;
    GtkWidget *first, *last, *phone, *birth, *gender, *id_number, *address;
    GtkWidget *old_password, *new_password;
} acc;

/* Thứ tự khớp với các mục "Nam", "Nữ", "Khác" của ô chọn giới tính. */
static const char *GENDER_CODES[] = {"Male", "Female", "Other"};

static void show_result(App *app, const NetReply *reply, const char *success) {
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        app_set_inline_error(acc.error, msg);
        app_set_inline_error(acc.notice, NULL);
        app_set_status(app, msg);
        g_free(msg);
        return;
    }
    app_set_inline_error(acc.error, NULL);
    app_set_inline_error(acc.notice, success);
    app_set_status(app, success);
}

static void on_profile_reply(App *app, const NetReply *reply) {
    show_result(app, reply, NULL);
    if (reply->error || reply->status) return;
    JsonParser *parser = NULL;
    JsonObject *p = json_parse_object(reply->body, &parser);
    if (!p) return;
    gtk_editable_set_text(GTK_EDITABLE(acc.first), json_str(p, "firstName"));
    gtk_editable_set_text(GTK_EDITABLE(acc.last), json_str(p, "lastName"));
    gtk_editable_set_text(GTK_EDITABLE(acc.phone), json_str(p, "phoneNumber"));
    gtk_editable_set_text(GTK_EDITABLE(acc.birth), json_str(p, "dateOfBirth"));
    gtk_editable_set_text(GTK_EDITABLE(acc.id_number), json_str(p, "identificationNumber"));
    gtk_editable_set_text(GTK_EDITABLE(acc.address), json_str(p, "address"));
    const char *gender = json_str(p, "gender");
    guint selected = 2; /* mặc định "Khác" */
    for (guint i = 0; i < G_N_ELEMENTS(GENDER_CODES); i++)
        if (g_strcmp0(gender, GENDER_CODES[i]) == 0) selected = i;
    gtk_drop_down_set_selected(GTK_DROP_DOWN(acc.gender), selected);
    g_object_unref(parser);
}

static void on_profile_saved(App *app, const NetReply *reply) {
    on_profile_reply(app, reply);
    if (!reply->error && !reply->status) show_result(app, reply, "Đã lưu hồ sơ.");
}

void account_page_open(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    if (!app->logged_in) {
        app_set_status(app, "Hãy đăng nhập để xem tài khoản.");
        app_show_page(app, PAGE_LOGIN);
        return;
    }
    app_show_page(app, PAGE_ACCOUNT);
    app_set_inline_error(acc.notice, NULL);
    net_request(app, MSG_PROFILE, g_strdup("{}"), on_profile_reply);
}

static void on_save_profile(GtkButton *button, gpointer data) {
    (void)button;
    JsonBuilder *b = json_begin();
    json_add_str(b, "firstName", gtk_editable_get_text(GTK_EDITABLE(acc.first)));
    json_add_str(b, "lastName", gtk_editable_get_text(GTK_EDITABLE(acc.last)));
    json_add_str(b, "phoneNumber", gtk_editable_get_text(GTK_EDITABLE(acc.phone)));
    json_add_str(b, "dateOfBirth", gtk_editable_get_text(GTK_EDITABLE(acc.birth)));
    guint gender = gtk_drop_down_get_selected(GTK_DROP_DOWN(acc.gender));
    json_add_str(b, "gender", GENDER_CODES[gender < 3 ? gender : 2]);
    json_add_str(b, "identificationNumber", gtk_editable_get_text(GTK_EDITABLE(acc.id_number)));
    json_add_str(b, "address", gtk_editable_get_text(GTK_EDITABLE(acc.address)));
    net_request(data, MSG_UPDATE_PROFILE, json_finish(b), on_profile_saved);
}

static void on_password_reply(App *app, const NetReply *reply) {
    show_result(app, reply, "Đã đổi mật khẩu. Các thiết bị khác đã bị đăng xuất.");
    if (!reply->error && !reply->status) {
        gtk_editable_set_text(GTK_EDITABLE(acc.old_password), "");
        gtk_editable_set_text(GTK_EDITABLE(acc.new_password), "");
    }
}

static void on_change_password(GtkButton *button, gpointer data) {
    (void)button;
    JsonBuilder *b = json_begin();
    json_add_str(b, "oldPassword", gtk_editable_get_text(GTK_EDITABLE(acc.old_password)));
    json_add_str(b, "newPassword", gtk_editable_get_text(GTK_EDITABLE(acc.new_password)));
    net_request(data, MSG_CHANGE_PASSWORD, json_finish(b), on_password_reply);
}

GtkWidget *account_page_new(App *app) {
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *page = ui_card("section", 12);
    gtk_widget_set_size_request(page, 760, -1);
    gtk_widget_set_halign(page, GTK_ALIGN_CENTER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), page);

    gtk_box_append(GTK_BOX(page), ui_label("TÀI KHOẢN", "section-kicker"));
    gtk_box_append(GTK_BOX(page), ui_label("Thông tin cá nhân", "section-title"));
    gtk_box_append(GTK_BOX(page), ui_label("Thông tin này được điền sẵn vào phần liên hệ khi bạn đặt vé.", "muted"));

    acc.error = ui_label("", "form-error");
    acc.notice = ui_label("", "form-success");
    gtk_widget_set_visible(acc.error, FALSE);
    gtk_widget_set_visible(acc.notice, FALSE);
    gtk_box_append(GTK_BOX(page), acc.error);
    gtk_box_append(GTK_BOX(page), acc.notice);

    GtkWidget *profile = ui_card("content-card", 12);
    GtkWidget *row1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    ui_field(row1, "HỌ", "Họ", &acc.last, FALSE);
    ui_field(row1, "TÊN", "Tên", &acc.first, FALSE);
    gtk_box_append(GTK_BOX(profile), row1);

    GtkWidget *row2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    ui_field(row2, "SỐ ĐIỆN THOẠI", "10 chữ số", &acc.phone, FALSE);
    ui_field(row2, "NGÀY SINH", "YYYY-MM-DD", &acc.birth, FALSE);
    GtkWidget *gender_group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(gender_group), ui_label("GIỚI TÍNH", "field-caption"));
    acc.gender = gtk_drop_down_new_from_strings((const char *const[]){"Nam", "Nữ", "Khác", NULL});
    gtk_widget_add_css_class(acc.gender, "form-dropdown");
    gtk_drop_down_set_selected(GTK_DROP_DOWN(acc.gender), 2);
    gtk_box_append(GTK_BOX(gender_group), acc.gender);
    gtk_box_append(GTK_BOX(row2), gender_group);
    gtk_box_append(GTK_BOX(profile), row2);

    ui_field(profile, "SỐ CCCD", "12 chữ số", &acc.id_number, FALSE);
    ui_field(profile, "ĐỊA CHỈ", "Địa chỉ liên hệ", &acc.address, FALSE);
    GtkWidget *save = ui_button("Lưu hồ sơ", "primary-button", G_CALLBACK(on_save_profile), app);
    gtk_widget_set_halign(save, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(profile), save);
    gtk_box_append(GTK_BOX(page), profile);

    GtkWidget *password = ui_card("content-card", 12);
    gtk_box_append(GTK_BOX(password), ui_label("Đổi mật khẩu", "card-title"));
    GtkWidget *row3 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    ui_field(row3, "MẬT KHẨU HIỆN TẠI", "Mật khẩu hiện tại", &acc.old_password, TRUE);
    ui_field(row3, "MẬT KHẨU MỚI", "Ít nhất 8 ký tự, có chữ và số", &acc.new_password, TRUE);
    gtk_box_append(GTK_BOX(password), row3);
    GtkWidget *change = ui_button("Đổi mật khẩu", "secondary-button", G_CALLBACK(on_change_password), app);
    gtk_widget_set_halign(change, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(password), change);
    gtk_box_append(GTK_BOX(page), password);
    return scroll;
}
