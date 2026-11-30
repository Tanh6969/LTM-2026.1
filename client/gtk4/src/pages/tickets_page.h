/**
 * @file tickets_page.h
 * @brief Trang "Vé của tôi": danh sách đơn của tài khoản (BOOKING_HISTORY).
 */
#ifndef LTM_TICKETS_PAGE_H
#define LTM_TICKETS_PAGE_H

#include "core/app.h"

GtkWidget *tickets_page_new(App *app);

/** Mở trang và tải lại danh sách (chưa đăng nhập thì hiện lời nhắc đăng nhập). */
void tickets_page_open(GtkButton *button, gpointer app);

#endif /* LTM_TICKETS_PAGE_H */
