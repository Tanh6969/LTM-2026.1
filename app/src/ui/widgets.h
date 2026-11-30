/**
 * @file widgets.h
 * @brief Các hàm tạo widget dùng lại ở nhiều trang để mã trang ngắn và đồng nhất giao diện.
 *        Tên lớp CSS tương ứng nằm trong resources/style.css.
 */
#ifndef LTM_WIDGETS_H
#define LTM_WIDGETS_H

#include <gtk/gtk.h>

/** Nhãn căn trái, tự xuống dòng, gắn lớp CSS (có thể NULL). */
GtkWidget *ui_label(const char *text, const char *css_class);

/** Nút bấm có lớp CSS và callback "clicked" (callback có thể NULL). */
GtkWidget *ui_button(const char *text, const char *css_class, GCallback callback, gpointer data);

/**
 * @brief Nhóm "tiêu đề + ô nhập" và thêm vào @p parent.
 * @param entry_out nhận GtkEntry vừa tạo
 * @return hộp chứa nhóm (để ẩn/hiện cả nhóm)
 */
GtkWidget *ui_field(GtkWidget *parent, const char *title, const char *placeholder,
                    GtkWidget **entry_out, gboolean password);

/** Hộp dọc có lớp CSS, thường dùng làm "thẻ" (card). */
GtkWidget *ui_card(const char *css_class, int spacing);

/** Khoảng trống giãn ngang, đẩy các widget sau nó sang phải. */
GtkWidget *ui_spacer(void);

/** Một dòng "nhãn trái ......... giá trị phải". Trả về hộp; @p value_out nhận nhãn giá trị. */
GtkWidget *ui_key_value(const char *key, const char *value, const char *value_css, GtkWidget **value_out);

/** Ảnh nhúng trong GResource (/vn/ltm/flight/<tên file>), phủ kín khung. */
GtkWidget *ui_picture(const char *resource_name);

/**
 * @brief Icon nét vẽ trong resources/icon-<name>.svg (vd "plane", "clock", "users").
 * @param white TRUE = bản màu trắng (đặt trên nền cam), FALSE = bản màu cam.
 */
GtkWidget *ui_icon(const char *name, gboolean white);

/** Hộp ngang "icon + chữ", dùng làm nội dung nút hoặc dòng thông tin. */
GtkWidget *ui_icon_text(const char *icon, gboolean white, const char *text, const char *css_class);

/** Xóa toàn bộ con của một GtkBox. */
void ui_clear_box(GtkWidget *box);

/** Hệ thống có bật hiệu ứng chuyển động không (gtk-enable-animations). */
gboolean ui_animations_enabled(void);

#endif /* LTM_WIDGETS_H */
