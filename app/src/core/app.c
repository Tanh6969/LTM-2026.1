/**
 * @file app.c
 * @brief Cài đặt các hàm dùng chung: điều hướng, thanh trạng thái, phiên đăng nhập, push.
 */
#include "core/app.h"

#include <string.h>
#include <glib/gstdio.h>

#include "net/protocol.h"
#include "util/json_util.h"
#include "booking/booking_flow.h"
#include "pages/auth_page.h"
#include "pages/notify_page.h"

void app_show_page(App *app, const char *page) {
    gtk_stack_set_visible_child_name(GTK_STACK(app->stack), page);
    if (!app->nav) return;

    /* Mỗi nút menu lưu tên trang đích trong data "page". */
    for (GtkWidget *child = gtk_widget_get_first_child(app->nav); child;
         child = gtk_widget_get_next_sibling(child)) {
        const char *target = g_object_get_data(G_OBJECT(child), "page");
        if (g_strcmp0(target, page) == 0) gtk_widget_add_css_class(child, "nav-active");
        else gtk_widget_remove_css_class(child, "nav-active");
    }
}

void app_set_status(App *app, const char *message) {
    if (app->status) gtk_label_set_text(GTK_LABEL(app->status), message ? message : "");
}

void app_set_inline_error(GtkWidget *label, const char *message) {
    if (!label) return;
    gtk_label_set_text(GTK_LABEL(label), message ? message : "");
    gtk_widget_set_visible(label, message && *message);
}

void app_set_logged_in(App *app, gboolean logged_in, const char *display_name) {
    app->logged_in = logged_in;
    if (!logged_in) app->is_admin = FALSE;
    gtk_widget_set_visible(app->header_login, !logged_in);
    gtk_widget_set_visible(app->header_signup, !logged_in);
    gtk_widget_set_visible(app->header_logout, logged_in);
    gtk_widget_set_visible(app->header_user, logged_in);
    if (logged_in) {
        char *text = g_strdup_printf("Xin chào, %s", display_name && *display_name ? display_name : "bạn");
        gtk_label_set_text(GTK_LABEL(app->header_user), text);
        g_free(text);
    } else {
        gtk_label_set_text(GTK_LABEL(app->header_user), "");
    }
    if (logged_in) notify_refresh(app);
    else notify_clear(app);
}

/* Đường dẫn file lưu phiên: <thư mục cấu hình>/ltm-flight/session */
static char *session_path(void) {
    char *dir = g_build_filename(g_get_user_config_dir(), "ltm-flight", NULL);
    g_mkdir_with_parents(dir, 0700);
    char *path = g_build_filename(dir, "session", NULL);
    g_free(dir);
    return path;
}

void app_save_session(App *app, const char *session_id) {
    g_free(app->session_id);
    app->session_id = (session_id && strlen(session_id) == 64) ? g_strdup(session_id) : NULL;
    net_client_set_session(app->network, app->session_id);

    char *path = session_path();
    if (app->session_id) g_file_set_contents(path, app->session_id, -1, NULL);
    else g_remove(path);
    g_free(path);
}

char *app_load_session(void) {
    char *path = session_path();
    char *saved = NULL;
    if (!g_file_get_contents(path, &saved, NULL, NULL) || strlen(saved) != 64) {
        g_free(saved);
        saved = NULL;
    }
    g_free(path);
    return saved;
}

void app_handle_push(App *app, guint16 type, const char *body) {
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(body, &parser);

    if (type == PUSH_SEAT_MAP_CHANGED) {
        /* Người khác vừa giữ/nhả/chốt ghế: màn chọn ghế đang mở tự tải lại. */
        booking_on_seat_map_changed(app, json_str(obj, "flightId"));
    } else if (type == PUSH_FLIGHT_NOTICE) {
        notify_on_push(app, json_str(obj, "title"), json_str(obj, "message"));
    } else if (type == LOCAL_SESSION_RESUMED) {
        /* App mở lúc server tắt thì giao diện chưa kịp ở trạng thái đăng nhập: lấy lại tên
         * người dùng. Ngược lại chỉ cần tải các thông báo đã lỡ. */
        if (app->logged_in) notify_refresh(app);
        else auth_resume_saved_session(app);
    } else {
        const char *message = json_str(obj, "message");
        const char *title = json_str(obj, "title");
        app_set_status(app, *message ? message : (*title ? title : "Có thông báo mới."));
    }
    if (parser) g_object_unref(parser);
}
