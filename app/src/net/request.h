/**
 * @file request.h
 * @brief Gửi request bất đồng bộ: GTK không bao giờ chờ socket.
 *
 * Luồng xử lý một request:
 *
 *   GTK main thread                worker thread                 server
 *   net_request(type, json, cb) -> hàng đợi -> net_client_request -> TCP ->
 *                                             <- NetReply          <-
 *   cb(app, reply) <- g_main_context_invoke -
 *
 * Callback @c ReplyHandler luôn chạy trên GTK main thread nên được phép sửa widget.
 * Tin push nhận được lúc rảnh cũng được chuyển về main thread rồi gọi app_handle_push().
 */
#ifndef LTM_REQUEST_H
#define LTM_REQUEST_H

#include "core/app.h"

/** Hàm nhận kết quả request, chạy trên GTK main thread. */
typedef void (*ReplyHandler)(App *app, const NetReply *reply);

/** Khởi động worker thread (gọi một lần trong main). */
void net_worker_start(App *app);

/** Yêu cầu worker dừng và chờ nó kết thúc (gọi khi thoát app). */
void net_worker_stop(App *app);

/**
 * @brief Xếp một request vào hàng đợi.
 * @param json chuỗi JSON đã cấp phát bằng g_malloc; hàm này nhận quyền sở hữu và tự giải phóng.
 * @param handler hàm nhận kết quả (không được NULL).
 */
void net_request(App *app, guint16 type, char *json, ReplyHandler handler);

#endif /* LTM_REQUEST_H */
