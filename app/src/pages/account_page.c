/**
 * @file account_page.c
 * @brief Trang tài khoản (Đức Hiếu): xem/sửa hồ sơ, đổi mật khẩu.
 *
 * Ba request, đều cần đã đăng nhập (server nhận diện người dùng theo phiên của kết nối):
 *   MSG_PROFILE          {}                               → hồ sơ, điền vào form khi mở trang
 *   MSG_UPDATE_PROFILE   {firstName, lastName, ...}       → hồ sơ sau khi lưu
 *   MSG_CHANGE_PASSWORD  {oldPassword, newPassword}
 * Trang không tự kiểm tra định dạng: server kiểm tra và trả mã lỗi (INVALID_PROFILE...),
 * fmt_reply_error dịch sang tiếng Việt và hiện ở nhãn lỗi đầu trang.
 */
#include "pages/account_page.h"  /* account_page_new, account_page_open; kéo theo core/app.h */

#include "net/protocol.h"        /* MSG_PROFILE, MSG_UPDATE_PROFILE, MSG_CHANGE_PASSWORD */
#include "net/request.h"         /* net_request */
#include "ui/widgets.h"          /* ui_card, ui_label, ui_field, ui_button */
#include "util/format.h"         /* fmt_reply_error */
#include "util/json_util.h"      /* json_begin/add_str/finish, json_parse_object, json_str */

/* Widget của trang tài khoản (acc = account). error/notice: nhãn lỗi (đỏ) / thành công (xanh). */
static struct {
    GtkWidget *error, *notice;
    GtkWidget *first, *last, *phone, *birth, *gender, *id_number, *address;
    GtkWidget *old_password, *new_password;
} acc;

/* Thứ tự khớp với các mục "Nam", "Nữ", "Khác" của ô chọn giới tính. */
static const char *GENDER_CODES[] = {"Male", "Female", "Other"};

/*
 * Hiện kết quả một request ở đầu trang: lỗi → nhãn đỏ (ẩn nhãn xanh); thành công → nhãn
 * xanh với câu @p success (NULL = ẩn cả hai, dùng khi chỉ tải hồ sơ).
 */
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

/* Nhận hồ sơ (từ MSG_PROFILE hoặc MSG_UPDATE_PROFILE) và điền vào các ô. */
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
    /* Đổi mã giới tính của server sang vị trí trong ô chọn; mã lạ giữ mặc định "Khác". */
    for (guint i = 0; i < G_N_ELEMENTS(GENDER_CODES); i++)
        if (g_strcmp0(gender, GENDER_CODES[i]) == 0) selected = i;
    gtk_drop_down_set_selected(GTK_DROP_DOWN(acc.gender), selected);
    g_object_unref(parser);  /* p != NULL nên chắc chắn parser != NULL. */
}

/* Sau khi lưu: server trả hồ sơ mới → điền lại form (chuẩn hóa theo server), rồi báo thành công. */
static void on_profile_saved(App *app, const NetReply *reply) {
    on_profile_reply(app, reply);
    if (!reply->error && !reply->status) show_result(app, reply, "Đã lưu hồ sơ.");
}

/*
 * Nút "Tài khoản" trên menu. Chưa đăng nhập thì chuyển sang trang đăng nhập; đã đăng nhập
 * thì mở trang và tải hồ sơ mới nhất từ server (mỗi lần mở, phòng khi sửa ở máy khác).
 */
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

/* "Lưu hồ sơ": gửi nguyên nội dung các ô (server kiểm tra định dạng). data là App*. */
static void on_save_profile(GtkButton *button, gpointer data) {
    (void)button;
    JsonBuilder *b = json_begin();
    json_add_str(b, "firstName", gtk_editable_get_text(GTK_EDITABLE(acc.first)));
    json_add_str(b, "lastName", gtk_editable_get_text(GTK_EDITABLE(acc.last)));
    json_add_str(b, "phoneNumber", gtk_editable_get_text(GTK_EDITABLE(acc.phone)));
    json_add_str(b, "dateOfBirth", gtk_editable_get_text(GTK_EDITABLE(acc.birth)));
    guint gender = gtk_drop_down_get_selected(GTK_DROP_DOWN(acc.gender));
    /* Chỉ số ngoài 0..2 (chưa chọn) thì gửi "Other" để không đọc tràn mảng. */
    json_add_str(b, "gender", GENDER_CODES[gender < 3 ? gender : 2]);
    json_add_str(b, "identificationNumber", gtk_editable_get_text(GTK_EDITABLE(acc.id_number)));
    json_add_str(b, "address", gtk_editable_get_text(GTK_EDITABLE(acc.address)));
    net_request(data, MSG_UPDATE_PROFILE, json_finish(b), on_profile_saved);
}

/* Kết quả đổi mật khẩu; thành công thì xóa hai ô mật khẩu để không còn trên màn hình. */
static void on_password_reply(App *app, const NetReply *reply) {
    show_result(app, reply, "Đã đổi mật khẩu. Các thiết bị khác đã bị đăng xuất.");
    if (!reply->error && !reply->status) {
        gtk_editable_set_text(GTK_EDITABLE(acc.old_password), "");
        gtk_editable_set_text(GTK_EDITABLE(acc.new_password), "");
    }
}

/* "Đổi mật khẩu": gửi mật khẩu cũ + mới; server kiểm tra mật khẩu cũ và độ mạnh mật khẩu mới. */
static void on_change_password(GtkButton *button, gpointer data) {
    (void)button;
    JsonBuilder *b = json_begin();
    json_add_str(b, "oldPassword", gtk_editable_get_text(GTK_EDITABLE(acc.old_password)));
    json_add_str(b, "newPassword", gtk_editable_get_text(GTK_EDITABLE(acc.new_password)));
    net_request(data, MSG_CHANGE_PASSWORD, json_finish(b), on_password_reply);
}

/*
 * Dựng trang tài khoản một lần lúc khởi động (cột 760 px căn giữa, cuộn dọc):
 *   tiêu đề → nhãn lỗi/thành công → thẻ hồ sơ (họ, tên, SĐT, ngày sinh, giới tính,
 *   CCCD, địa chỉ, nút Lưu) → thẻ đổi mật khẩu.
 * Trả về GtkScrolledWindow bọc ngoài để main.c thêm vào stack.
 */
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
