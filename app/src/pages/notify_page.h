/**
 * @file notify_page.h
 * @brief Trang "Thông báo": hộp thông báo chuyến bay của tài khoản, thẻ nổi (toast) khi có tin
 *        push, và form báo sự cố chuyến bay (chỉ hiện với tài khoản admin).
 */
#ifndef LTM_NOTIFY_PAGE_H
#define LTM_NOTIFY_PAGE_H

#include "core/app.h"

GtkWidget *notify_page_new(App *app);

/** Nút menu "Thông báo": mở trang và tải lại danh sách. */
void notify_page_open(GtkButton *button, gpointer app);

/**
 * @brief Tải lại danh sách và số chưa đọc (NOTIFY_LIST).
 *        Gọi sau khi đăng nhập và mỗi lần TCP nối lại phiên, để lấy các tin đã lỡ lúc mất mạng.
 */
void notify_refresh(App *app);

/** Đăng xuất: xóa danh sách và số chưa đọc của tài khoản cũ. */
void notify_clear(App *app);

/** Xử lý push FLIGHT_NOTICE: hiện toast rồi tải lại danh sách. */
void notify_on_push(App *app, const char *title, const char *message);

/** Bọc nội dung cửa sổ bằng GtkOverlay để toast nổi phía trên. Trả về overlay. */
GtkWidget *notify_wrap_with_toast(App *app, GtkWidget *content);

#endif /* LTM_NOTIFY_PAGE_H */
