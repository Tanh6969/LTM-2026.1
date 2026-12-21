/**
 * @file app.h
 * @brief Trạng thái dùng chung của toàn ứng dụng (struct App) và các hàm tiện ích chung:
 *        chuyển trang, thanh trạng thái, đăng nhập/đăng xuất, lưu phiên.
 *
 * Quy ước tổ chức mã (giống bài tập môn Lập trình mạng: mỗi chức năng một cặp .h/.c):
 *   core/      App + điều hướng            net/      socket, frame, hàng đợi request
 *   util/      JSON, định dạng, dịch lỗi   ui/       widget dùng lại nhiều nơi
 *   pages/     từng trang (trang chủ, đăng nhập, kết quả tìm kiếm, vé của tôi...)
 *   booking/   luồng đặt vé 5 bước: chuyến bay → hành khách → ghế → thanh toán → hoàn tất
 *
 * Mỗi trang giữ widget riêng của nó trong biến static ở file .c của trang; App chỉ chứa
 * những gì nhiều trang cùng cần.
 */
#ifndef LTM_APP_H
#define LTM_APP_H

#include <gtk/gtk.h>
#include "net/net_client.h"

/* Tên các trang trong GtkStack chính. */
#define PAGE_HOME     "home"
#define PAGE_LOGIN    "login"
#define PAGE_SIGNUP   "signup"
#define PAGE_FLIGHTS  "flights"
#define PAGE_BOOKING  "booking"
#define PAGE_TICKETS  "tickets"
#define PAGE_ACCOUNT  "account"
#define PAGE_NOTIFY   "notify"

typedef struct App {
    /* ---- Cửa sổ và điều hướng ---- */
    GtkWidget *window;
    GtkWidget *stack;   /**< GtkStack chứa các trang */
    GtkWidget *nav;     /**< hàng nút menu trên header */
    GtkWidget *nav_notify; /**< nút "Thông báo (n)" trong nav */
    GtkWidget *status;  /**< nhãn thanh trạng thái dưới cùng */

    /* ---- Header tài khoản ---- */
    GtkWidget *header_login, *header_signup, *header_logout, *header_user;

    /* ---- Mạng (xem net/request.h) ---- */
    NetClient   *network;
    GAsyncQueue *queue;   /**< hàng đợi request cho worker thread */
    GThread     *worker;

    /* ---- Phiên đăng nhập ---- */
    char     *session_id; /**< 64 ký tự hex, lưu trong thư mục cấu hình người dùng */
    gboolean  logged_in;
    gboolean  is_admin;   /**< chỉ để ẩn/hiện giao diện; quyền thật do server kiểm tra */

    /* ---- Form tìm chuyến ở trang chủ (luồng đặt vé đọc số khách và hạng ghế) ---- */
    GtkWidget *from, *to, *date, *return_date;
    GtkWidget *adults, *children, *infants, *flight_class;
    GHashTable *airport_codes; /**< tập mã IATA hợp lệ lấy từ server */

    /** Tham số của lần tìm gần nhất (chụp lại lúc bấm Tìm, người dùng có sửa form sau đó cũng không sai). */
    struct {
        int  adults, children, infants;
        char flight_class[16];
    } last_search;
} App;

/** Chuyển sang trang @p page và tô sáng mục menu tương ứng. */
void app_show_page(App *app, const char *page);

/** Hiện thông báo ở thanh trạng thái. */
void app_set_status(App *app, const char *message);

/** Hiện/ẩn nhãn lỗi ngay trong form (NULL hoặc "" = ẩn). */
void app_set_inline_error(GtkWidget *label, const char *message);

/** Cập nhật trạng thái đăng nhập + header. @p display_name có thể NULL. */
void app_set_logged_in(App *app, gboolean logged_in, const char *display_name);

/** Lưu (hoặc xóa nếu NULL) sessionId vào file và báo cho net client. */
void app_save_session(App *app, const char *session_id);

/** Đọc sessionId đã lưu từ lần chạy trước; NULL nếu không có. Trả về chuỗi cần g_free. */
char *app_load_session(void);

/** Xử lý tin push từ server (đã ở GTK main thread). */
void app_handle_push(App *app, guint16 type, const char *body);

#endif /* LTM_APP_H */
