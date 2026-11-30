/**
 * @file auth_page.h
 * @brief Đăng nhập, đăng ký, đăng xuất và nối lại phiên (AUTH_RESUME) khi mở app.
 */
#ifndef LTM_AUTH_PAGE_H
#define LTM_AUTH_PAGE_H

#include "core/app.h"

/** Tạo trang đăng nhập (@p signup = FALSE) hoặc đăng ký (TRUE). */
GtkWidget *auth_page_new(App *app, gboolean signup);

/** Gửi AUTH_LOGOUT (callback cho nút "Đăng xuất" trên header). */
void auth_logout_clicked(GtkButton *button, gpointer app);

/** Nếu có phiên đã lưu thì gửi AUTH_RESUME để đăng nhập lại tự động. */
void auth_resume_saved_session(App *app);

#endif /* LTM_AUTH_PAGE_H */
