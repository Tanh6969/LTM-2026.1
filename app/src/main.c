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
 * Mô hình luồng:
 *   - GTK main thread: chạy vòng lặp sự kiện g_application_run(), vẽ giao diện, xử lý bấm nút.
 *   - Worker thread "tcp-client" (net/request.c): giữ socket TCP tới C gateway, gửi request
 *     lần lượt và nhận push. Kết quả được đẩy ngược về main thread.
 *   => main thread không bao giờ chờ socket nên cửa sổ không bị "đơ".
 *
 * Cách chạy:
 *   ./ltm-flight                                    (server mặc định 127.0.0.1:9000)
 *   LTM_SERVER_HOST=192.168.1.10 LTM_SERVER_PORT=9000 ./ltm-flight
 *
 * Biên dịch: `make` (Makefile) hoặc `meson setup build && ninja -C build`; cần gtk4,
 * json-glib-1.0, trên Windows thêm -lws2_32. Có GStreamer thì định nghĩa HAVE_GST để
 * phát video nền ở trang chủ.
 *
 * Muốn tìm mã của một chức năng, xem bảng thư mục trong core/app.h.
 */
#include <stdlib.h>                  /* strtoul: đổi chuỗi cổng sang số */
#include <string.h>                  /* hiện chưa dùng hàm nào trực tiếp; giữ cho các sửa đổi sau */

#include "booking/booking_flow.h"    /* booking_page_new: trang đặt vé 5 bước */
#include "core/app.h"                /* App, PAGE_*, app_show_page, app_set_status, phiên */
#include "net/protocol.h"            /* MSG_HEALTH: mã thông điệp kiểm tra kết nối */
#include "net/request.h"             /* net_request, net_worker_start/stop: request bất đồng bộ */
#include "pages/account_page.h"      /* account_page_new, account_page_open */
#include "pages/auth_page.h"         /* auth_page_new, auth_logout_clicked, auth_resume_saved_session */
#include "pages/flights_page.h"      /* flights_page_new: kết quả tìm chuyến */
#include "pages/hero_media.h"        /* hero_media_shutdown: dừng video nền khi thoát */
#include "pages/home_page.h"         /* home_page_new, home_page_focus_search, home_page_load_airports */
#include "pages/notify_page.h"       /* notify_page_new/open, notify_wrap_with_toast */
#include "pages/tickets_page.h"      /* tickets_page_new, tickets_page_open: vé của tôi */
#include "ui/widgets.h"              /* ui_button, ui_label, ui_icon, ui_animations_enabled */
#include "util/format.h"             /* fmt_reply_error: đổi NetReply lỗi thành câu tiếng Việt */
#include "util/json_util.h"          /* json_parse_object, json_str: đọc body phản hồi */

#ifdef HAVE_GST
#include <gst/gst.h>                 /* gst_init, gst_deinit: khởi tạo GStreamer cho video nền */
#endif

/* ========================================================================= */
/* Header và thanh trạng thái                                                 */
/* ========================================================================= */

/* Callback mặc định của nút menu: đọc tên trang đích gắn trong data "page" rồi chuyển tới. */
static void on_nav_page(GtkButton *button, gpointer app) {
    app_show_page(app, g_object_get_data(G_OBJECT(button), "page"));
}

/*
 * Thêm một nút vào thanh menu app->nav.
 * Tham số: text     - chữ trên nút.
 *          page     - tên trang (PAGE_*) gắn vào nút; app_show_page dùng nó để tô sáng mục
 *                     đang mở. Chuỗi là hằng nên gắn thẳng con trỏ, không cần sao chép.
 *          callback - hàm xử lý riêng (vd. tải lại vé trước khi mở trang);
 *                     NULL = chỉ chuyển trang bằng on_nav_page.
 * Trả về: nút vừa tạo (để main giữ lại khi cần, vd. nút Thông báo cần cập nhật số đếm).
 */
static GtkWidget *add_nav(App *app, const char *text, const char *page, GCallback callback) {
    GtkWidget *button = ui_button(text, "nav-link", callback ? callback : G_CALLBACK(on_nav_page), app);
    g_object_set_data(G_OBJECT(button), "page", (gpointer)page);
    gtk_box_append(GTK_BOX(app->nav), button);
    return button;
}

/* Nút kính lúp trên header: về trang chủ và đặt con trỏ vào form tìm chuyến. */
static void on_header_search(GtkButton *button, gpointer app) {
    (void)button;  /* Không dùng, chỉ để khớp chữ ký callback "clicked". */
    home_page_focus_search(app);
}

/*
 * Dựng thanh header gồm 3 phần trái → phải:
 *   logo | menu điều hướng (căn giữa, giãn hết chỗ trống) | tìm kiếm + nút tài khoản.
 * Các widget cần đổi trạng thái về sau (menu, nút đăng nhập/xuất, lời chào) được lưu vào
 * App để app_set_logged_in() và app_show_page() điều khiển.
 * Trả về: hộp ngang chứa cả header.
 */
static GtkWidget *build_header(App *app) {
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_widget_add_css_class(header, "topbar");

    /* Logo nhúng trong GResource (resources/ltm.gresource.xml), không đọc file ngoài. */
    GtkWidget *logo = gtk_picture_new_for_resource("/vn/ltm/flight/logo.png");
    gtk_picture_set_content_fit(GTK_PICTURE(logo), GTK_CONTENT_FIT_CONTAIN);  /* Giữ tỉ lệ ảnh. */
    gtk_widget_set_size_request(logo, 160, 50);
    gtk_widget_set_valign(logo, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(header), logo);

    /* Thanh menu: hexpand để chiếm phần giữa, halign CENTER để các nút nằm chính giữa. */
    app->nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_hexpand(app->nav, TRUE);
    gtk_widget_set_halign(app->nav, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(app->nav, GTK_ALIGN_CENTER);
    add_nav(app, "Trang chủ", PAGE_HOME, NULL);
    add_nav(app, "Chuyến bay", PAGE_FLIGHTS, NULL);
    /* Ba trang dưới cần tải dữ liệu từ server mỗi lần mở nên có callback riêng. */
    add_nav(app, "Vé của tôi", PAGE_TICKETS, G_CALLBACK(tickets_page_open));
    app->nav_notify = add_nav(app, "Thông báo", PAGE_NOTIFY, G_CALLBACK(notify_page_open));
    add_nav(app, "Tài khoản", PAGE_ACCOUNT, G_CALLBACK(account_page_open));
    gtk_box_append(GTK_BOX(header), app->nav);

    /* Cụm bên phải: nút tìm kiếm + các nút tài khoản. */
    GtkWidget *account = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_valign(account, GTK_ALIGN_CENTER);
    GtkWidget *search = gtk_button_new();
    gtk_widget_add_css_class(search, "header-search");
    gtk_button_set_child(GTK_BUTTON(search), ui_icon("search", FALSE));
    g_signal_connect(search, "clicked", G_CALLBACK(on_header_search), app);
    gtk_widget_set_tooltip_text(search, "Tìm chuyến bay");
    gtk_box_append(GTK_BOX(account), search);

    /* "Đăng nhập"/"Đăng ký" dùng chung on_nav_page, trang đích gắn qua data "page". */
    app->header_login = ui_button("Đăng nhập", "header-btn-login", G_CALLBACK(on_nav_page), app);
    g_object_set_data(G_OBJECT(app->header_login), "page", (gpointer)PAGE_LOGIN);
    app->header_signup = ui_button("Đăng ký", "header-btn-signup", G_CALLBACK(on_nav_page), app);
    g_object_set_data(G_OBJECT(app->header_signup), "page", (gpointer)PAGE_SIGNUP);
    app->header_user = ui_label("", "header-user");  /* Lời chào, chữ điền bởi app_set_logged_in. */
    gtk_widget_set_valign(app->header_user, GTK_ALIGN_CENTER);
    /* Tên dài thì cắt bằng "...", không xuống dòng làm header cao lên. */
    gtk_label_set_wrap(GTK_LABEL(app->header_user), FALSE);
    gtk_label_set_ellipsize(GTK_LABEL(app->header_user), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(app->header_user), 14);
    gtk_label_set_max_width_chars(GTK_LABEL(app->header_user), 22);
    app->header_logout = ui_button("Đăng xuất", "header-btn-login", G_CALLBACK(auth_logout_clicked), app);
    /* Thêm cả 4 nút; nút nào hiện do app_set_logged_in quyết định theo trạng thái đăng nhập. */
    gtk_box_append(GTK_BOX(account), app->header_login);
    gtk_box_append(GTK_BOX(account), app->header_signup);
    gtk_box_append(GTK_BOX(account), app->header_user);
    gtk_box_append(GTK_BOX(account), app->header_logout);
    gtk_box_append(GTK_BOX(header), account);
    return header;
}

/*
 * Nhận phản hồi MSG_HEALTH (chạy trên main thread).
 * reply->error != NULL: lỗi mạng (không kết nối được gateway);
 * reply->status != 0:   server trả mã lỗi. Cả hai đều hiện câu lỗi tiếng Việt.
 * Thành công: body dạng {"status":"..."}; hiện trạng thái đó, thiếu thì ghi "ok".
 */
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

/* Nút "Kiểm tra kết nối": gửi MSG_HEALTH với payload rỗng "{}".
 * g_strdup vì net_request nhận quyền sở hữu chuỗi và tự g_free sau khi gửi. */
static void on_health_clicked(GtkButton *button, gpointer app) {
    (void)button;
    app_set_status(app, "Đang kiểm tra kết nối...");
    net_request(app, MSG_HEALTH, g_strdup("{}"), on_health_reply);
}

/* Thanh trạng thái cuối cửa sổ: nhãn thông báo (giãn ngang) + nút kiểm tra kết nối.
 * Nhãn được lưu vào app->status để mọi trang gọi app_set_status(). */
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

/*
 * Tín hiệu "activate" của GtkApplication: dựng cửa sổ chính.
 * GTK có thể phát "activate" nhiều lần (vd. người dùng mở app lần nữa khi app đang chạy,
 * GApplication chuyển yêu cầu về tiến trình cũ) nên chỉ dựng một lần, lần sau đưa cửa sổ
 * cũ lên trước.
 * Tham số: data - con trỏ App (khai báo trong main), sống suốt vòng đời chương trình.
 */
static void activate(GtkApplication *gtk_app, gpointer data) {
    App *app = data;
    if (app->window) {
        gtk_window_present(GTK_WINDOW(app->window));
        return;
    }

    /* Nạp style.css từ GResource và áp cho toàn màn hình (display), ưu tiên APPLICATION
     * để đè lên theme mặc định. Provider đã được display giữ tham chiếu nên unref ngay. */
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_resource(css, "/vn/ltm/flight/style.css");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    app->window = gtk_application_window_new(gtk_app);
    /* Weak pointer: khi cửa sổ bị hủy, GLib tự gán app->window = NULL, nên lần "activate"
     * sau sẽ dựng lại thay vì present một con trỏ đã chết. */
    g_object_add_weak_pointer(G_OBJECT(app->window), (gpointer *)&app->window);
    gtk_window_set_title(GTK_WINDOW(app->window), "QAirline · Đặt vé máy bay");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 1280, 860);

    /* Bố cục dọc: header / stack các trang (giãn hết chiều cao) / thanh trạng thái. */
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(root, "app-shell");
    gtk_box_append(GTK_BOX(root), build_header(app));

    app->stack = gtk_stack_new();
    gtk_widget_set_vexpand(app->stack, TRUE);
    /* Hiệu ứng mờ dần khi đổi trang, tắt nếu cài đặt gtk-enable-animations đang tắt. */
    gtk_stack_set_transition_type(GTK_STACK(app->stack), ui_animations_enabled()
        ? GTK_STACK_TRANSITION_TYPE_CROSSFADE : GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_stack_set_transition_duration(GTK_STACK(app->stack), 220);  /* mili giây */
    /* Mỗi trang dựng một lần và giữ sống trong stack; tên trang là khóa để chuyển qua lại. */
    gtk_stack_add_named(GTK_STACK(app->stack), home_page_new(app), PAGE_HOME);
    gtk_stack_add_named(GTK_STACK(app->stack), auth_page_new(app, FALSE), PAGE_LOGIN);   /* FALSE = form đăng nhập */
    gtk_stack_add_named(GTK_STACK(app->stack), auth_page_new(app, TRUE), PAGE_SIGNUP);   /* TRUE  = form đăng ký */
    gtk_stack_add_named(GTK_STACK(app->stack), flights_page_new(app), PAGE_FLIGHTS);
    gtk_stack_add_named(GTK_STACK(app->stack), booking_page_new(app), PAGE_BOOKING);
    gtk_stack_add_named(GTK_STACK(app->stack), tickets_page_new(app), PAGE_TICKETS);
    gtk_stack_add_named(GTK_STACK(app->stack), notify_page_new(app), PAGE_NOTIFY);
    gtk_stack_add_named(GTK_STACK(app->stack), account_page_new(app), PAGE_ACCOUNT);
    gtk_box_append(GTK_BOX(root), app->stack);
    gtk_box_append(GTK_BOX(root), build_status_bar(app));

    /* Bọc root trong lớp overlay để hiện toast (thông báo nổi) khi có push. */
    gtk_window_set_child(GTK_WINDOW(app->window), notify_wrap_with_toast(app, root));
    /* Trạng thái ban đầu luôn là "chưa đăng nhập"; nếu có phiên cũ, bước resume bên dưới
     * sẽ chuyển sang đăng nhập khi server xác nhận. */
    app_set_logged_in(app, FALSE, NULL);
    app_show_page(app, PAGE_HOME);
    gtk_window_present(GTK_WINDOW(app->window));

    /* Hai request đầu tiên, gửi sau khi cửa sổ đã hiện nên người dùng không phải chờ mạng. */
    home_page_load_airports(app);     /* MSG_AIRPORT_LIST: gợi ý + kiểm tra mã sân bay */
    auth_resume_saved_session(app);   /* MSG_RESUME nếu có sessionId đã lưu */
}

/*
 * Đọc cổng server từ biến môi trường LTM_SERVER_PORT.
 * Trả về: 9000 nếu không đặt biến; số cổng nếu hợp lệ (1..65535, toàn chữ số);
 *         0 nếu giá trị sai (vd. "abc", "90a", "70000") để main báo lỗi và thoát.
 */
static uint16_t server_port(void) {
    const char *text = g_getenv("LTM_SERVER_PORT");
    if (!text || !*text) return 9000;
    char *end = NULL;
    unsigned long port = strtoul(text, &end, 10);
    /* *end == '\0' nghĩa là strtoul đã đọc hết chuỗi, không còn ký tự rác phía sau. */
    return (end && *end == '\0' && port > 0 && port <= 65535) ? (uint16_t)port : 0;
}

/*
 * Hàm main: chuẩn bị mạng trước, rồi giao quyền điều khiển cho vòng lặp GTK.
 * Thứ tự dọn dẹp khi thoát ngược với thứ tự khởi tạo: dừng media → dừng worker (đợi
 * request dở dang xong) → đóng socket → giải phóng dữ liệu App.
 * Trả về: mã thoát của g_application_run, hoặc 1 nếu cấu hình/khởi tạo mạng lỗi.
 */
int main(int argc, char **argv) {
#ifdef HAVE_GST
    gst_init(&argc, &argv);  /* GStreamer phải khởi tạo trước khi tạo bất kỳ pipeline video nào. */
#endif
    const char *host = g_getenv("LTM_SERVER_HOST");
    if (!host || !*host) host = "127.0.0.1";
    uint16_t port = server_port();
    if (!port) {
        g_printerr("LTM_SERVER_PORT phải là số từ 1 đến 65535.\n");
        return 1;
    }

    /* App sống trên stack của main suốt chương trình; {0} để mọi con trỏ bắt đầu là NULL. */
    App app = {0};
    /* Chỉ tạo client, chưa kết nối: net_client kết nối lười ở request đầu tiên. Trả NULL
     * khi khởi tạo Winsock (WSAStartup) thất bại trên Windows. */
    app.network = net_client_new(host, port);
    if (!app.network) {
        g_printerr("Không khởi tạo được Winsock/TCP client.\n");
        return 1;
    }
    /* Nạp phiên cũ TRƯỚC khi bật worker, để nếu worker tự kết nối lại thì đã biết phiên
     * mà gửi resume. app.session_id nhận quyền sở hữu chuỗi saved. */
    char *saved = app_load_session();
    if (saved) {
        app.session_id = saved;
        net_client_set_session(app.network, saved);
    }
    net_worker_start(&app);  /* Tạo hàng đợi request + worker thread "tcp-client". */

    /* "vn.ltm.flight" là application id: GApplication dùng nó để chỉ cho chạy một tiến trình. */
    GtkApplication *gtk_app = gtk_application_new("vn.ltm.flight", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(gtk_app, "activate", G_CALLBACK(activate), &app);
    /* Chặn ở đây cho tới khi đóng cửa sổ cuối cùng. */
    int rc = g_application_run(G_APPLICATION(gtk_app), argc, argv);

    hero_media_shutdown();
#ifdef HAVE_GST
    gst_deinit();
#endif
    net_worker_stop(&app);           /* Gửi tín hiệu dừng và join worker thread. */
    net_client_free(app.network);    /* Worker đã dừng nên đóng socket an toàn. */
    g_free(app.session_id);
    if (app.airport_codes) g_hash_table_destroy(app.airport_codes);
    g_object_unref(gtk_app);
    return rc;
}
