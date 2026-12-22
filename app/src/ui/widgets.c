/**
 * @file widgets.c
 * @brief Cài đặt các widget dùng chung.
 *
 * Mục đích: gom các mẫu widget lặp đi lặp lại (nhãn, nút, ô nhập có tiêu đề, thẻ, dòng
 * "khóa — giá trị", icon...) vào một chỗ để:
 *   - mã các trang ngắn hơn, đọc như mô tả bố cục;
 *   - giao diện đồng nhất: mọi nút/nhãn cùng loại mang cùng lớp CSS
 *     (định nghĩa trong resources/style.css).
 *
 * Ảnh và icon được nhúng vào file chạy bằng GResource với tiền tố /vn/ltm/flight/
 * (xem resources/ltm.gresource.xml), nên app không cần thư mục ảnh đi kèm.
 * Tất cả hàm chạy trên GTK main thread.
 */
#include "ui/widgets.h"  /* khai báo ui_*; kéo theo <gtk/gtk.h>: GtkLabel, GtkButton, GtkEntry,
                          * GtkBox, GtkPicture, GtkImage, GtkSettings */

/*
 * Tạo nhãn căn trái, tự xuống dòng khi hẹp.
 * Tham số: text      - nội dung; NULL coi như "".
 *          css_class - lớp CSS (vd "muted", "title"); NULL = không gắn.
 * Trả về: GtkLabel mới (floating, thuộc về container khi được append).
 */
GtkWidget *ui_label(const char *text, const char *css_class) {
    GtkWidget *label = gtk_label_new(text ? text : "");
    gtk_label_set_xalign(GTK_LABEL(label), 0);  /* 0 = căn trái, 1 = căn phải. */
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    if (css_class) gtk_widget_add_css_class(label, css_class);
    return label;
}

/*
 * Tạo nút có chữ, gắn lớp CSS và nối tín hiệu "clicked".
 * Tham số: callback - hàm xử lý khi bấm; NULL = nút chưa gắn xử lý (người gọi tự nối sau).
 *          data     - tham số truyền cho callback (thường là App*).
 */
GtkWidget *ui_button(const char *text, const char *css_class, GCallback callback, gpointer data) {
    GtkWidget *button = gtk_button_new_with_label(text);
    if (css_class) gtk_widget_add_css_class(button, css_class);
    if (callback) g_signal_connect(button, "clicked", callback, data);
    return button;
}

/*
 * Tạo nhóm dọc "tiêu đề nhỏ + ô nhập" dùng trong các form.
 * Tham số: parent      - hộp để gắn nhóm vào; NULL = không gắn (người gọi tự đặt chỗ).
 *          title       - chữ tiêu đề phía trên ô.
 *          placeholder - chữ mờ gợi ý trong ô khi còn trống.
 *          [OUT] entry_out - nhận GtkEntry để đọc/ghi nội dung sau này (không được NULL).
 *          password    - TRUE thì ẩn ký tự (hiện dấu chấm) cho ô mật khẩu.
 * Trả về: hộp nhóm, để người gọi ẩn/hiện cả tiêu đề lẫn ô cùng lúc.
 */
GtkWidget *ui_field(GtkWidget *parent, const char *title, const char *placeholder,
                    GtkWidget **entry_out, gboolean password) {
    GtkWidget *group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_hexpand(group, TRUE);  /* Nhiều ô trên một hàng thì chia đều bề ngang. */
    gtk_box_append(GTK_BOX(group), ui_label(title, "field-caption"));

    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), placeholder);
    gtk_entry_set_visibility(GTK_ENTRY(entry), !password);
    gtk_widget_add_css_class(entry, "form-entry");
    gtk_box_append(GTK_BOX(group), entry);

    if (parent) gtk_box_append(GTK_BOX(parent), group);
    *entry_out = entry;
    return group;
}

/* Hộp dọc có lớp CSS (thường là "card": nền trắng, bo góc, đổ bóng) và khoảng cách
 * @p spacing pixel giữa các con. */
GtkWidget *ui_card(const char *css_class, int spacing) {
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, spacing);
    if (css_class) gtk_widget_add_css_class(card, css_class);
    return card;
}

/* Hộp rỗng giãn ngang: đặt giữa hai widget trong hộp ngang để đẩy widget sau sang mép phải. */
GtkWidget *ui_spacer(void) {
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    return spacer;
}

/*
 * Một dòng "khóa (trái, chữ mờ) ......... giá trị (phải)", vd "Tổng tiền ... 1.250.000 đ".
 * Tham số: value_css - lớp CSS cho giá trị; NULL dùng "kv-value".
 *          [OUT] value_out - nhận nhãn giá trị để cập nhật sau; NULL nếu không cần.
 * Trả về: hộp ngang chứa cả dòng.
 */
GtkWidget *ui_key_value(const char *key, const char *value, const char *value_css, GtkWidget **value_out) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_append(GTK_BOX(row), ui_label(key, "muted"));
    gtk_box_append(GTK_BOX(row), ui_spacer());  /* Đẩy giá trị sang mép phải. */
    GtkWidget *val = ui_label(value, value_css ? value_css : "kv-value");
    gtk_label_set_xalign(GTK_LABEL(val), 1);    /* Chữ giá trị căn phải khi xuống dòng. */
    gtk_box_append(GTK_BOX(row), val);
    if (value_out) *value_out = val;
    return row;
}

/*
 * Ảnh nhúng trong GResource tại /vn/ltm/flight/<resource_name>.
 * COVER: phủ kín khung, cắt bớt phần thừa (dùng cho ảnh nền/ảnh minh họa).
 * can_shrink: cho phép khung nhỏ hơn kích thước gốc của ảnh, không ép cửa sổ to ra.
 */
GtkWidget *ui_picture(const char *resource_name) {
    char *path = g_strdup_printf("/vn/ltm/flight/%s", resource_name);
    GtkWidget *picture = gtk_picture_new_for_resource(path);
    gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_COVER);
    gtk_picture_set_can_shrink(GTK_PICTURE(picture), TRUE);
    g_free(path);  /* GTK đã đọc xong đường dẫn nên giải phóng được ngay. */
    return picture;
}

/*
 * Icon SVG trong GResource: /vn/ltm/flight/icon-<name>.svg, hoặc icon-<name>-white.svg
 * khi @p white = TRUE (bản trắng để đặt trên nền màu).
 */
GtkWidget *ui_icon(const char *name, gboolean white) {
    char *path = g_strdup_printf("/vn/ltm/flight/icon-%s%s.svg", name, white ? "-white" : "");
    GtkWidget *image = gtk_image_new_from_resource(path);
    gtk_widget_set_valign(image, GTK_ALIGN_CENTER);
    g_free(path);
    return image;
}

/*
 * Hộp ngang "icon + chữ" trên một dòng (không xuống dòng), dùng làm nội dung nút
 * hoặc dòng thông tin như [icon máy bay] VN123, [icon đồng hồ] 2 giờ 5 phút.
 */
GtkWidget *ui_icon_text(const char *icon, gboolean white, const char *text, const char *css_class) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(box), ui_icon(icon, white));
    GtkWidget *label = ui_label(text, css_class);
    gtk_label_set_wrap(GTK_LABEL(label), FALSE);  /* Ghi đè mặc định wrap của ui_label. */
    gtk_widget_set_valign(label, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), label);
    return box;
}

/*
 * Xóa toàn bộ con của một GtkBox (dùng trước khi dựng lại danh sách kết quả).
 * Vòng lặp luôn lấy con ĐẦU TIÊN rồi gỡ ra, cho tới khi hộp rỗng; không duyệt bằng
 * next_sibling vì con vừa gỡ đã bị hủy, đọc anh em của nó sẽ dùng con trỏ chết.
 */
void ui_clear_box(GtkWidget *box) {
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(box)) != NULL)
        gtk_box_remove(GTK_BOX(box), child);
}

/*
 * Đọc cài đặt "gtk-enable-animations" của GTK (theo cài đặt hệ thống/người dùng).
 * Dùng để tắt hiệu ứng chuyển trang, tự chạy ảnh nền trang chủ, trượt toast... khi người
 * dùng không muốn chuyển động.
 * Kết quả: TRUE nếu cho phép hiệu ứng; mặc định TRUE khi chưa có GtkSettings.
 */
gboolean ui_animations_enabled(void) {
    gboolean enabled = TRUE;
    GtkSettings *settings = gtk_settings_get_default();
    if (settings) g_object_get(settings, "gtk-enable-animations", &enabled, NULL);
    return enabled;
}
