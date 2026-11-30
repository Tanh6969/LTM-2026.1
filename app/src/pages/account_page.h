/**
 * @file account_page.h
 * @brief Hồ sơ cá nhân (AUTH_PROFILE / AUTH_UPDATE) và đổi mật khẩu.
 */
#ifndef LTM_ACCOUNT_PAGE_H
#define LTM_ACCOUNT_PAGE_H

#include "core/app.h"

GtkWidget *account_page_new(App *app);

/** Mở trang tài khoản và tải hồ sơ (chưa đăng nhập thì chuyển sang trang đăng nhập). */
void account_page_open(GtkButton *button, gpointer app);

#endif /* LTM_ACCOUNT_PAGE_H */
