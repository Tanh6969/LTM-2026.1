/**
 * @file net_client.h
 * @brief TCP client của ứng dụng: kết nối C gateway, gửi/nhận frame 32 byte.
 *
 * Định dạng frame (big-endian), giống backend/netcore/include/echo_transport.h:
 *
 *   offset 0  magic   (2)  0x4C54 "LT"
 *   offset 2  version (1)  1
 *   offset 3  flags   (1)
 *   offset 4  kind    (2)  1=REQUEST 2=RESPONSE 3=PING 4=PONG 5=PUSH
 *   offset 6  type    (2)  mã thông điệp (request/push) hoặc mã trạng thái (response)
 *   offset 8  seq     (4)
 *   offset 12 ack     (4)
 *   offset 16 length  (4)  số byte payload JSON, tối đa 1 MiB
 *   offset 20 crc32   (4)  CRC của header (trường crc = 0) + payload
 *   offset 24 req_id  (8)  response mang lại đúng req_id của request
 *
 * Module này KHÔNG biết gì về GTK. Mọi hàm đều chặn (blocking) nên chỉ được gọi từ
 * worker thread (xem request.c), không bao giờ gọi trên GTK main thread.
 */
#ifndef LTM_NET_CLIENT_H
#define LTM_NET_CLIENT_H

#include <stdint.h>

typedef struct NetClient NetClient;

/** Kết quả một request. Hoặc @c error khác NULL (lỗi mạng), hoặc có @c status + @c body. */
typedef struct {
    uint16_t status; /**< 0 = thành công, còn lại giống mã HTTP (400, 401, 404, 409...) */
    char *body;      /**< payload JSON của response (malloc) */
    char *error;     /**< thông báo lỗi mạng tiếng Việt (malloc) */
} NetReply;

/**
 * @brief Hàm nhận tin push. Được gọi TRÊN WORKER THREAD.
 * @param type mã push (vd 0x0601 SEAT_MAP_CHANGED)
 * @param body payload JSON
 */
typedef void (*NetPushHandler)(uint16_t type, const char *body, void *user_data);

/** Tạo client (chưa kết nối; kết nối lười khi gửi request đầu tiên). */
NetClient *net_client_new(const char *host, uint16_t port);

/** Đóng socket và giải phóng. */
void net_client_free(NetClient *client);

/**
 * @brief Gửi một request và chờ đúng response có cùng req_id.
 *        Trong lúc chờ, PING được trả PONG và PUSH được chuyển cho push handler.
 *        Nếu kết nối vừa được nối lại và có phiên đã lưu, tự gửi AUTH_RESUME trước.
 */
NetReply net_client_request(NetClient *client, uint16_t type, const char *json);

/** Giải phóng body/error của một NetReply. */
void net_reply_clear(NetReply *reply);

/** Ghi nhớ sessionId (64 ký tự hex) để tự nối lại phiên; NULL = quên phiên. */
void net_client_set_session(NetClient *client, const char *session_id);

/** Đăng ký hàm nhận push. */
void net_client_set_push_handler(NetClient *client, NetPushHandler handler, void *user_data);

/**
 * @brief Gọi định kỳ khi rảnh: đọc push/PING đang chờ (không chặn),
 *        và thử kết nối lại mỗi 5 giây nếu đang có phiên đăng nhập.
 */
void net_client_poll(NetClient *client);

#endif /* LTM_NET_CLIENT_H */
