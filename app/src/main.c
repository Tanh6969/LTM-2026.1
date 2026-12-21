/**
 * @file main.c
 * @brief Điểm vào của ứng dụng desktop LTM Flight (GTK4 + C).
 *
 * Việc của main.c chỉ là "lắp ráp":
 *   1. Đọc cấu hình server (LTM_SERVER_HOST, LTM_SERVER_PORT; mặc định 127.0.0.1:9000)
 *   2. Tạo TCP client + worker thread (net/)
 *   3. Dựng cửa sổ: header, GtkStack các trang (pages/, booking/), thanh trạng thái
 *   4. Nạp danh sách sân bay và nối lại phiên đăng nhập cũ
 *
 * Muốn tìm mã của một chức năng, xem bảng thư mục trong core/app.h.
 */
#include <stdlib.h>
#include <string.h>

#include "booking/booking_flow.h"
#include "core/app.h"
#include "net/protocol.h"
#include "net/request.h"
#include "pages/account_page.h"
#include "pages/auth_page.h"
#include "pages/flights_page.h"
#include "pages/hero_media.h"
#include "pages/home_page.h"
#include "pages/notify_page.h"
#include "pages/tickets_page.h"
#include "ui/widgets.h"
#include "util/format.h"
#include "util/json_util.h"

#ifdef HAVE_GST
#include <gst/gst.h>
#endif

/* ========================================================================= */
/* Header và thanh trạng thái                                                 */
/* ========================================================================= */

static void on_nav_page(GtkButton *button, gpointer app) {
    app_show_page(app, g_object_get_data(G_OBJECT(button), "page"));
}

/* Nút menu: @p page dùng để tô sáng mục đang mở; @p callback NULL = chỉ chuyển trang. */
static GtkWidget *add_nav(App *app, const char *text, const char *page, GCallback callback) {
    GtkWidget *button = ui_button(text, "nav-link", callback ? callback : G_CALLBACK(on_nav_page), app);
    g_object_set_data(G_OBJECT(button), "page", (gpointer)page);
    gtk_box_append(GTK_BOX(app->nav), button);
    return button;
}

static void on_header_search(GtkButton *button, gpointer app) {
    (void)button;
    home_page_focus_search(app);
}

static GtkWidget *build_header(App *app) {
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_widget_add_css_class(header, "topbar");

    GtkWidget *logo = gtk_picture_new_for_resource("/vn/ltm/flight/logo.png");
    gtk_picture_set_content_fit(GTK_PICTURE(logo), GTK_CONTENT_FIT_CONTAIN);
    gtk_widget_set_size_request(logo, 160, 50);
    gtk_widget_set_valign(logo, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(header), logo);

    app->nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_hexpand(app->nav, TRUE);
    gtk_widget_set_halign(app->nav, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(app->nav, GTK_ALIGN_CENTER);
    add_nav(app, "Trang chủ", PAGE_HOME, NULL);
    add_nav(app, "Chuyến bay", PAGE_FLIGHTS, NULL);
    add_nav(app, "Vé của tôi", PAGE_TICKETS, G_CALLBACK(tickets_page_open));
    app->nav_notify = add_nav(app, "Thông báo", PAGE_NOTIFY, G_CALLBACK(notify_page_open));
    add_nav(app, "Tài khoản", PAGE_ACCOUNT, G_CALLBACK(account_page_open));
    gtk_box_append(GTK_BOX(header), app->nav);

    GtkWidget *account = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_valign(account, GTK_ALIGN_CENTER);
    GtkWidget *search = gtk_button_new();
    gtk_widget_add_css_class(search, "header-search");
    gtk_button_set_child(GTK_BUTTON(search), ui_icon("search", FALSE));
    g_signal_connect(search, "clicked", G_CALLBACK(on_header_search), app);
    gtk_widget_set_tooltip_text(search, "Tìm chuyến bay");
    gtk_box_append(GTK_BOX(account), search);

    app->header_login = ui_button("Đăng nhập", "header-btn-login", G_CALLBACK(on_nav_page), app);
    g_object_set_data(G_OBJECT(app->header_login), "page", (gpointer)PAGE_LOGIN);
    app->header_signup = ui_button("Đăng ký", "header-btn-signup", G_CALLBACK(on_nav_page), app);
    g_object_set_data(G_OBJECT(app->header_signup), "page", (gpointer)PAGE_SIGNUP);
    app->header_user = ui_label("", "header-user");
    gtk_widget_set_valign(app->header_user, GTK_ALIGN_CENTER);
    /* Tên dài thì cắt bằng "...", không xuống dòng làm header cao lên. */
    gtk_label_set_wrap(GTK_LABEL(app->header_user), FALSE);
    gtk_label_set_ellipsize(GTK_LABEL(app->header_user), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(app->header_user), 14);
    gtk_label_set_max_width_chars(GTK_LABEL(app->header_user), 22);
    app->header_logout = ui_button("Đăng xuất", "header-btn-login", G_CALLBACK(auth_logout_clicked), app);
    gtk_box_append(GTK_BOX(account), app->header_login);
    gtk_box_append(GTK_BOX(account), app->header_signup);
    gtk_box_append(GTK_BOX(account), app->header_user);
    gtk_box_append(GTK_BOX(account), app->header_logout);
    gtk_box_append(GTK_BOX(header), account);
    return header;
}

static void on_health_reply(App *app, const NetReply *reply) {
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        app_set_status(app, msg);
        g_free(msg);
        return;
    }
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    char *msg = g_strdup_printf("Đã kết nối server (%s).", *json_str(obj, "status") ? json_str(obj, "status") : "ok");
    app_set_status(app, msg);
    g_free(msg);
    if (parser) g_object_unref(parser);
}

static void on_health_clicked(GtkButton *button, gpointer app) {
    (void)button;
    app_set_status(app, "Đang kiểm tra kết nối...");
    net_request(app, MSG_HEALTH, g_strdup("{}"), on_health_reply);
}

static GtkWidget *build_status_bar(App *app) {
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(bar, "status-bar");
    app->status = ui_label("Sẵn sàng.", "muted");
    gtk_widget_set_hexpand(app->status, TRUE);
    gtk_box_append(GTK_BOX(bar), app->status);
    gtk_box_append(GTK_BOX(bar), ui_button("Kiểm tra kết nối", "secondary-button", G_CALLBACK(on_health_clicked), app));
    return bar;
}

/* ========================================================================= */
/* Cửa sổ chính                                                               */
/* ========================================================================= */

static void activate(GtkApplication *gtk_app, gpointer data) {
    App *app = data;
    if (app->window) {
        gtk_window_present(GTK_WINDOW(app->window));
        return;
    }

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_resource(css, "/vn/ltm/flight/style.css");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    app->window = gtk_application_window_new(gtk_app);
    g_object_add_weak_pointer(G_OBJECT(app->window), (gpointer *)&app->window);
    gtk_window_set_title(GTK_WINDOW(app->window), "QAirline · Đặt vé máy bay");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 1280, 860);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(root, "app-shell");
    gtk_box_append(GTK_BOX(root), build_header(app));

    app->stack = gtk_stack_new();
    gtk_widget_set_vexpand(app->stack, TRUE);
    gtk_stack_set_transition_type(GTK_STACK(app->stack), ui_animations_enabled()
        ? GTK_STACK_TRANSITION_TYPE_CROSSFADE : GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_stack_set_transition_duration(GTK_STACK(app->stack), 220);
    gtk_stack_add_named(GTK_STACK(app->stack), home_page_new(app), PAGE_HOME);
    gtk_stack_add_named(GTK_STACK(app->stack), auth_page_new(app, FALSE), PAGE_LOGIN);
    gtk_stack_add_named(GTK_STACK(app->stack), auth_page_new(app, TRUE), PAGE_SIGNUP);
    gtk_stack_add_named(GTK_STACK(app->stack), flights_page_new(app), PAGE_FLIGHTS);
    gtk_stack_add_named(GTK_STACK(app->stack), booking_page_new(app), PAGE_BOOKING);
    gtk_stack_add_named(GTK_STACK(app->stack), tickets_page_new(app), PAGE_TICKETS);
    gtk_stack_add_named(GTK_STACK(app->stack), notify_page_new(app), PAGE_NOTIFY);
    gtk_stack_add_named(GTK_STACK(app->stack), account_page_new(app), PAGE_ACCOUNT);
    gtk_box_append(GTK_BOX(root), app->stack);
    gtk_box_append(GTK_BOX(root), build_status_bar(app));

    gtk_window_set_child(GTK_WINDOW(app->window), notify_wrap_with_toast(app, root));
    app_set_logged_in(app, FALSE, NULL);
    app_show_page(app, PAGE_HOME);
    gtk_window_present(GTK_WINDOW(app->window));

    home_page_load_airports(app);
    auth_resume_saved_session(app);
}

/* Đọc cổng từ biến môi trường; 0 nếu sai. */
static uint16_t server_port(void) {
    const char *text = g_getenv("LTM_SERVER_PORT");
    if (!text || !*text) return 9000;
    char *end = NULL;
    unsigned long port = strtoul(text, &end, 10);
    return (end && *end == '\0' && port > 0 && port <= 65535) ? (uint16_t)port : 0;
}

int main(int argc, char **argv) {
#ifdef HAVE_GST
    gst_init(&argc, &argv);
#endif
    const char *host = g_getenv("LTM_SERVER_HOST");
    if (!host || !*host) host = "127.0.0.1";
    uint16_t port = server_port();
    if (!port) {
        g_printerr("LTM_SERVER_PORT phải là số từ 1 đến 65535.\n");
        return 1;
    }

    App app = {0};
    app.network = net_client_new(host, port);
    if (!app.network) {
        g_printerr("Không khởi tạo được Winsock/TCP client.\n");
        return 1;
    }
    char *saved = app_load_session();
    if (saved) {
        app.session_id = saved;
        net_client_set_session(app.network, saved);
    }
    net_worker_start(&app);

    GtkApplication *gtk_app = gtk_application_new("vn.ltm.flight", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(gtk_app, "activate", G_CALLBACK(activate), &app);
    int rc = g_application_run(G_APPLICATION(gtk_app), argc, argv);

    hero_media_shutdown();
#ifdef HAVE_GST
    gst_deinit();
#endif
    net_worker_stop(&app);
    net_client_free(app.network);
    g_free(app.session_id);
    if (app.airport_codes) g_hash_table_destroy(app.airport_codes);
    g_object_unref(gtk_app);
    return rc;
}
