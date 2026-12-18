/*
 * bridge.h - Giao thức "bridge" giữa netcore (C gateway) và server nghiệp vụ (Go).
 *
 * Vị trí trong hệ thống:
 *
 *   app GTK ──(khung 32 byte, CRC)──> C gateway :9000 ──(khung bridge 24 byte)──> Go :9100 ──> PostgreSQL
 *
 * Mỗi thông điệp trên đường nội bộ C <-> Go là một KHUNG (frame):
 *   [ header 24 byte ][ payload JSON UTF-8, "length" byte ]
 *
 * TCP chỉ là dòng byte, không có ranh giới thông điệp, nên header có trường
 * "length" để bên nhận biết cần đọc bao nhiêu byte tiếp theo.
 * Đường nội bộ chạy trên localhost nên không cần CRC như phía client.
 *
 * Cấu trúc header (big-endian = byte cao trước, còn gọi là "thứ tự byte mạng"):
 *
 *   offset  size  trường     ý nghĩa
 *   ------  ----  ---------  ---------------------------------------------
 *      0     2    magic      0x4C54 ("LT"), để nhận ra khung hợp lệ
 *      2     1    version    phiên bản giao thức (hiện là 1)
 *      3     1    kind       REQUEST / RESPONSE / PUSH / ... (enum bridge_kind)
 *      4     2    type       loại thông điệp nghiệp vụ (AUTH_LOGIN, ...)
 *      6     2    status     mã kết quả (0 = OK), chỉ có nghĩa trong RESPONSE
 *      8     4    conn_id    kết nối client nào phía gateway (Go dùng để trả đúng chỗ)
 *     12     8    req_id     số yêu cầu, bên nhận trả lại nguyên vẹn
 *     20     4    length     số byte payload
 *
 * Đặc tả đầy đủ: docs/BRIDGE-PROTOCOL.md. Phía Go: internal/infra/bridge/protocol.go.
 */

#ifndef BRIDGE_H
#define BRIDGE_H

#include <stddef.h>  /* size_t. */
#include <stdint.h>  /* uint8_t, uint16_t, uint32_t, uint64_t. */

#define BRIDGE_MAGIC        0x4C54
#define BRIDGE_VERSION      1
#define BRIDGE_HEADER_SIZE  24
#define BRIDGE_MAX_PAYLOAD  (1024 * 1024)   /* 1 MiB, phải khớp với phía Go */

/* Vai trò của khung (trường kind) */
enum bridge_kind {
    BRIDGE_REQUEST    = 1,  /* C -> Go: yêu cầu nghiệp vụ của một client */
    BRIDGE_RESPONSE   = 2,  /* Go -> C: phản hồi cho một REQUEST */
    BRIDGE_PUSH       = 3,  /* Go -> C: tin đẩy chủ động (conn_id = 0: gửi mọi kết nối) */
    BRIDGE_CONN_OPEN  = 4,  /* C -> Go: có client mới kết nối */
    BRIDGE_CONN_CLOSE = 5,  /* C -> Go: client đã ngắt */
    BRIDGE_PING       = 6,  /* kiểm tra đường nối còn sống */
    BRIDGE_PONG       = 7,  /* trả lời PING, giữ nguyên payload */
    BRIDGE_KICK       = 8   /* Go -> C: yêu cầu đóng kết nối conn_id */
};

/* Mã kết quả trong RESPONSE (khớp với phía Go, mượn ý nghĩa mã HTTP) */
enum bridge_status {
    BRIDGE_OK               = 0,
    BRIDGE_ERR_BAD_REQUEST  = 400,  /* dữ liệu gửi lên sai */
    BRIDGE_ERR_UNAUTHORIZED = 401,  /* chưa đăng nhập */
    BRIDGE_ERR_FORBIDDEN    = 403,  /* không có quyền */
    BRIDGE_ERR_NOT_FOUND    = 404,
    BRIDGE_ERR_CONFLICT     = 409,  /* vd ghế vừa bị người khác giữ */
    BRIDGE_ERR_INTERNAL     = 500,
    BRIDGE_ERR_UNKNOWN_TYPE = 501,  /* Go chưa hỗ trợ loại thông điệp này */
    BRIDGE_ERR_UNAVAILABLE  = 503,  /* gateway không nối được tới Go */
    BRIDGE_ERR_TIMEOUT      = 504
};

/* Loại thông điệp nghiệp vụ (khớp với internal/infra/bridge/types.go).
 * Chỉ liệt kê những mã công cụ C cần dùng; gateway chuyển nguyên mọi mã khác. */
enum bridge_msg_type {
    MSG_SYS_HEALTH     = 0x0001,
    MSG_AUTH_REGISTER  = 0x0101,
    MSG_AUTH_LOGIN     = 0x0102,
    MSG_AUTH_LOGOUT    = 0x0103,
    MSG_AUTH_TOKEN     = 0x0104,
    MSG_AUTH_RESUME    = 0x0105,
    MSG_AUTH_PROFILE   = 0x0106,
    MSG_AUTH_UPDATE    = 0x0107,
    MSG_AUTH_PASSWORD  = 0x0108,
    MSG_FLIGHT_SEARCH  = 0x0201,
    MSG_FLIGHT_GET     = 0x0202,
    MSG_FLIGHT_LIST    = 0x0203,
    MSG_AIRPORT_LIST   = 0x0204,
    MSG_BOOKING_HISTORY = 0x0502
};

/* Header đã giải mã (dạng số nguyên của máy, không còn là byte mạng) */
typedef struct {
    uint8_t  kind;
    uint16_t type;
    uint16_t status;
    uint32_t conn_id;
    uint64_t req_id;
    uint32_t length;
} bridge_header;

/* Một khung đầy đủ. payload do malloc, luôn có thêm '\0' ở cuối để in như chuỗi;
 * payload = NULL khi length = 0. Giải phóng bằng bridge_frame_free(). */
typedef struct {
    bridge_header hdr;
    char         *payload;
} bridge_frame;

/* Mã trả về của bridge_decode_header */
#define BRIDGE_DECODE_OK            0
#define BRIDGE_DECODE_BAD_MAGIC    -1
#define BRIDGE_DECODE_BAD_VERSION  -2
#define BRIDGE_DECODE_TOO_LARGE    -3

/* Ghi header thành 24 byte big-endian. */
void bridge_encode_header(const bridge_header *h, uint8_t out[BRIDGE_HEADER_SIZE]);
/* Giải mã + kiểm tra 24 byte header; trả BRIDGE_DECODE_*. */
int  bridge_decode_header(const uint8_t in[BRIDGE_HEADER_SIZE], bridge_header *h);

/* Kết nối TCP tới Go; trả fd hoặc -1. */
int  bridge_connect(const char *ip, int port);
/* Gửi một khung; 0 = thành công, -1 = lỗi. */
int  bridge_send_frame(int fd, const bridge_header *h, const char *payload, size_t len);
/* Nhận một khung; 0 = có khung, 1 = bên kia đóng gọn, -1 = lỗi. */
int  bridge_recv_frame(int fd, bridge_frame *f);
/* Giải phóng payload của khung. */
void bridge_frame_free(bridge_frame *f);

/* Chờ socket có dữ liệu tối đa timeout_ms; 1 = có, 0 = hết giờ, -1 = lỗi. */
int  bridge_wait_readable(int fd, int timeout_ms);

/* Tên dễ đọc của kind / type, dùng khi in log. */
const char *bridge_kind_name(uint8_t kind);
const char *bridge_type_name(uint16_t type);

#endif /* BRIDGE_H */
