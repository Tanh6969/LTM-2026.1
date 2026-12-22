/**
 * @file app.c
 * @brief Cài đặt các hàm dùng chung: điều hướng, thanh trạng thái, phiên đăng nhập, push.
 *
 * Vai trò trong ứng dụng:
 *   - Mọi trang (pages/) và luồng đặt vé (booking/) đều nhận con trỏ App* và gọi các hàm
 *     ở đây để chuyển trang, báo trạng thái, cập nhật header đăng nhập.
 *   - Lưu/đọc sessionId xuống đĩa để lần mở app sau không phải đăng nhập lại.
 *   - Là điểm vào duy nhất cho tin PUSH từ server: net_client nhận frame push ở luồng
 *     worker, request.c chuyển về GTK main thread rồi gọi app_handle_push() để phân phối tới trang
 *     cần cập nhật (sơ đồ ghế, hộp thông báo...).
 *
 * Luồng phiên đăng nhập:
 *   đăng nhập thành công → app_save_session(id) → ghi file + net_client_set_session()
 *   mở app lần sau       → app_load_session()   → gửi MSG_RESUME để nối lại phiên
 *   đăng xuất            → app_save_session(NULL) → xóa file phiên
 *
 * Tất cả hàm trong file chạy trên GTK main thread (đụng tới widget), không gọi từ
 * worker thread mạng.
 */
#include "core/app.h"            /* App, PAGE_*, khai báo các hàm của file này */

#include <string.h>              /* strlen: kiểm tra độ dài sessionId (64 ký tự hex) */
#include <glib/gstdio.h>         /* g_remove, g_mkdir_with_parents: xóa file / tạo thư mục phiên */

#include "net/protocol.h"        /* PUSH_SEAT_MAP_CHANGED, PUSH_FLIGHT_NOTICE, LOCAL_SESSION_RESUMED */
#include "util/json_util.h"      /* json_parse_object, json_str: đọc body JSON của tin push */
#include "booking/booking_flow.h"/* booking_on_seat_map_changed: tải lại màn chọn ghế */
#include "pages/auth_page.h"     /* auth_resume_saved_session: lấy lại tên người dùng sau resume */
#include "pages/notify_page.h"   /* notify_refresh, notify_clear, notify_on_push: hộp thông báo */

/*
 * Chuyển GtkStack chính sang trang có tên @p page và tô sáng nút menu tương ứng.
 * Tham số: app  - trạng thái chung (cần app->stack, app->nav).
 *          page - tên trang, một trong các hằng PAGE_* trong app.h.
 * Không trả về giá trị. Nếu chưa dựng thanh menu (app->nav == NULL) thì chỉ đổi trang.
 */
void app_show_page(App *app, const char *page) {
    gtk_stack_set_visible_child_name(GTK_STACK(app->stack), page);
    if (!app->nav) return;  /* Lúc khởi động header có thể chưa dựng xong. */

    /* Duyệt từng nút con của thanh menu. Mỗi nút lưu tên trang đích trong data "page"
     * (gán lúc dựng menu ở main.c); nút trùng trang hiện tại được thêm lớp CSS
     * "nav-active" để tô sáng, các nút còn lại bỏ lớp đó. Vòng lặp dừng khi hết anh em. */
    for (GtkWidget *child = gtk_widget_get_first_child(app->nav); child;
         child = gtk_widget_get_next_sibling(child)) {
        const char *target = g_object_get_data(G_OBJECT(child), "page");
        /* g_strcmp0 chịu được NULL: nút không gắn "page" (vd. nhãn) không bao giờ khớp. */
        if (g_strcmp0(target, page) == 0) gtk_widget_add_css_class(child, "nav-active");
        else gtk_widget_remove_css_class(child, "nav-active");
    }
}

/*
 * Hiện một dòng thông báo ở thanh trạng thái cuối cửa sổ.
 * Tham số: message - nội dung; NULL được coi như chuỗi rỗng (xóa thông báo).
 */
void app_set_status(App *app, const char *message) {
    /* app->status có thể chưa tồn tại khi hàm được gọi rất sớm lúc khởi động. */
    if (app->status) gtk_label_set_text(GTK_LABEL(app->status), message ? message : "");
}

/*
 * Hiện/ẩn nhãn báo lỗi nằm ngay trong form (vd. "Sai mật khẩu" dưới ô nhập).
 * Tham số: label   - GtkLabel lỗi của form; NULL thì bỏ qua.
 *          message - nội dung lỗi; NULL hoặc "" thì ẩn nhãn để form không chừa khoảng trống.
 */
void app_set_inline_error(GtkWidget *label, const char *message) {
    if (!label) return;
    gtk_label_set_text(GTK_LABEL(label), message ? message : "");
    gtk_widget_set_visible(label, message && *message);  /* Chỉ hiện khi có chữ. */
}

/*
 * Cập nhật trạng thái đăng nhập và các nút trên header cho khớp.
 * Tham số: logged_in    - TRUE sau khi đăng nhập/resume thành công, FALSE khi đăng xuất
 *                         hoặc phiên hết hạn.
 *          display_name - tên hiển thị trong lời chào; NULL/"" thì dùng "bạn".
 * Hệ quả phụ: đăng nhập thì tải hộp thông báo từ server, đăng xuất thì xóa hộp thông báo
 * cục bộ để người dùng sau không thấy thông báo của người trước.
 */
void app_set_logged_in(App *app, gboolean logged_in, const char *display_name) {
    app->logged_in = logged_in;
    /* Đăng xuất thì luôn bỏ cờ admin; khi đăng nhập, cờ này do auth_page gán riêng
     * theo dữ liệu server trả về nên ở đây không bật lên. */
    if (!logged_in) app->is_admin = FALSE;

    /* Chưa đăng nhập: hiện "Đăng nhập"/"Đăng ký". Đã đăng nhập: hiện lời chào + "Đăng xuất". */
    gtk_widget_set_visible(app->header_login, !logged_in);
    gtk_widget_set_visible(app->header_signup, !logged_in);
    gtk_widget_set_visible(app->header_logout, logged_in);
    gtk_widget_set_visible(app->header_user, logged_in);

    if (logged_in) {
        /* g_strdup_printf cấp phát chuỗi mới, phải g_free sau khi GTK đã sao chép vào nhãn. */
        char *text = g_strdup_printf("Xin chào, %s", display_name && *display_name ? display_name : "bạn");
        gtk_label_set_text(GTK_LABEL(app->header_user), text);
        g_free(text);
    } else {
        gtk_label_set_text(GTK_LABEL(app->header_user), "");
    }

    /* Hộp thông báo gắn với tài khoản: tải lại khi vào, dọn sạch khi ra. */
    if (logged_in) notify_refresh(app);
    else notify_clear(app);
}

/*
 * Tạo đường dẫn file lưu phiên: <thư mục cấu hình người dùng>/ltm-flight/session
 *   - Windows: %LOCALAPPDATA%\ltm-flight\session
 *   - Linux:   ~/.config/ltm-flight/session
 * Thư mục được tạo nếu chưa có, quyền 0700 để người dùng khác trên máy không đọc được
 * sessionId (ai có sessionId là dùng được phiên đăng nhập).
 * Trả về: chuỗi cấp phát mới, người gọi phải g_free.
 */
static char *session_path(void) {
    char *dir = g_build_filename(g_get_user_config_dir(), "ltm-flight", NULL);
    g_mkdir_with_parents(dir, 0700);
    char *path = g_build_filename(dir, "session", NULL);
    g_free(dir);
    return path;
}

/*
 * Ghi nhớ sessionId mới (hoặc quên phiên cũ).
 * Tham số: session_id - chuỗi 64 ký tự hex server trả về sau MSG_LOGIN/MSG_RESUME;
 *                       NULL (hoặc chuỗi sai độ dài) nghĩa là xóa phiên.
 * Làm 3 việc: cập nhật app->session_id, báo cho net_client để các request sau tự đính
 * kèm phiên và để net_client tự resume khi nối lại mạng, rồi ghi/xóa file phiên trên đĩa.
 */
void app_save_session(App *app, const char *session_id) {
    g_free(app->session_id);
    /* Chỉ chấp nhận đúng 64 ký tự: chặn trường hợp server trả chuỗi rỗng/hỏng bị lưu lại
     * rồi lần sau gửi resume vô ích. */
    app->session_id = (session_id && strlen(session_id) == 64) ? g_strdup(session_id) : NULL;
    net_client_set_session(app->network, app->session_id);

    char *path = session_path();
    /* Có phiên thì ghi đè file (-1: độ dài tính bằng strlen); không có thì xóa file để
     * lần mở sau không thử resume một phiên đã đăng xuất. Lỗi ghi/xóa được bỏ qua vì
     * phiên vẫn dùng được trong lần chạy này. */
    if (app->session_id) g_file_set_contents(path, app->session_id, -1, NULL);
    else g_remove(path);
    g_free(path);
}

/*
 * Đọc sessionId đã lưu từ lần chạy trước.
 * Trả về: chuỗi 64 ký tự (người gọi g_free) hoặc NULL nếu không có file / file hỏng.
 */
char *app_load_session(void) {
    char *path = session_path();
    char *saved = NULL;
    /* Không đọc được file, hoặc nội dung không đúng 64 ký tự (bị sửa tay, ghi dở) thì coi
     * như chưa có phiên. g_free(NULL) an toàn nên không cần kiểm tra trước. */
    if (!g_file_get_contents(path, &saved, NULL, NULL) || strlen(saved) != 64) {
        g_free(saved);
        saved = NULL;
    }
    g_free(path);
    return saved;
}

/*
 * Phân phối một tin push từ server tới đúng nơi xử lý.
 * Được deliver_push() trong net/request.c gọi trên GTK main thread (worker chuyển sang
 * bằng g_main_context_invoke), nên được phép đụng widget.
 * Tham số: type - mã PUSH_* trong protocol.h, hoặc LOCAL_SESSION_RESUMED (sự kiện nội bộ
 *                 do net_client tự sinh, không đến từ mạng).
 *          body - payload JSON dạng chuỗi; có thể rỗng với sự kiện nội bộ.
 */
void app_handle_push(App *app, guint16 type, const char *body) {
    JsonParser *parser = NULL;  /* Giữ cây JSON sống tới cuối hàm vì obj trỏ vào bên trong. */
    JsonObject *obj = json_parse_object(body, &parser);

    if (type == PUSH_SEAT_MAP_CHANGED) {
        /* Người khác vừa giữ/nhả/chốt ghế: màn chọn ghế đang mở tự tải lại.
         * booking_flow tự so flightId, chuyến khác thì bỏ qua. */
        booking_on_seat_map_changed(app, json_str(obj, "flightId"));
    } else if (type == PUSH_FLIGHT_NOTICE) {
        /* Admin báo trễ/đổi giờ/hủy chuyến mà người dùng có vé: thêm vào hộp thông báo
         * và tăng số đếm chưa đọc trên menu. */
        notify_on_push(app, json_str(obj, "title"), json_str(obj, "message"));
    } else if (type == LOCAL_SESSION_RESUMED) {
        /* App mở lúc server tắt thì giao diện chưa kịp ở trạng thái đăng nhập: lấy lại tên
         * người dùng. Ngược lại chỉ cần tải các thông báo đã lỡ. */
        if (app->logged_in) notify_refresh(app);
        else auth_resume_saved_session(app);
    } else {
        /* Loại push chưa biết (server mới hơn app): không bỏ qua im lặng mà hiện nội dung
         * lên thanh trạng thái. json_str trả "" khi thiếu khóa nên dùng *message an toàn. */
        const char *message = json_str(obj, "message");
        const char *title = json_str(obj, "title");
        app_set_status(app, *message ? message : (*title ? title : "Có thông báo mới."));
    }
    if (parser) g_object_unref(parser);  /* Giải phóng cây JSON; obj không còn dùng được. */
}
