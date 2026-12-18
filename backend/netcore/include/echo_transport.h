/*
 * echo_transport.h - Giao thức khung (frame) 32 byte giữa app/client và C gateway.
 *
 * TCP là một DÒNG BYTE liên tục, không có ranh giới tin nhắn: một lần send() 100 byte
 * có thể đến bên kia thành 2 lần recv() 60 + 40 byte, hoặc 2 tin dính vào nhau. Vì vậy
 * mỗi tin được bọc thành một KHUNG: header cố định 32 byte + payload dài `length` byte.
 * Bên nhận đọc đủ 32 byte trước, lấy `length`, rồi đọc tiếp đúng `length` byte.
 *
 * Bố cục header (mọi số nguyên đều big-endian = thứ tự byte mạng):
 *
 *   offset  size  trường     ý nghĩa
 *   ------  ----  ---------  -----------------------------------------------------
 *     0      2    magic      0x4C54 ("LT") - nhận diện đúng giao thức, chống rác
 *     2      1    version    phiên bản giao thức (1)
 *     3      1    flags      ECHO_FLAG_RETRANS nếu đây là lần gửi lại
 *     4      2    type       REQUEST / RESPONSE / PING / PONG / PUSH (enum echo_type)
 *     6      2    app_type   mã nghiệp vụ (vd FLIGHT_SEARCH); trong RESPONSE là mã trạng thái
 *     8      4    seq        số thứ tự khung của người gửi
 *    12      4    ack        số thứ tự đã nhận (dự phòng)
 *    16      4    length     số byte payload theo sau header
 *    20      4    crc32      CRC-32 của (header với ô crc = 0) + payload
 *    24      8    req_id     mã yêu cầu duy nhất; gửi lại vẫn giữ nguyên để server chống trùng
 *
 * Cài đặt: src/protocol/echo_transport.c.
 */
#ifndef ECHO_TRANSPORT_H
#define ECHO_TRANSPORT_H

#include <stddef.h>  /* size_t. */
#include <stdint.h>  /* uint8_t, uint16_t, uint32_t, uint64_t. */

#define ECHO_MAGIC        0x4C54u              /* 2 byte đầu mỗi khung: 'L' 'T'. */
#define ECHO_VERSION      1u                   /* Phiên bản giao thức hiện tại. */
#define ECHO_HEADER_SIZE  32u                  /* Kích thước header cố định (byte). */
#define ECHO_MAX_PAYLOAD  (1024u * 1024u)      /* Payload tối đa 1 MiB, chặn length rác làm cạn bộ nhớ. */

/* Loại khung (trường type). */
enum echo_type {
    ECHO_TYPE_REQUEST  = 1,  /* client -> server: yêu cầu nghiệp vụ */
    ECHO_TYPE_RESPONSE = 2,  /* server -> client: trả lời, cùng seq/req_id với REQUEST */
    ECHO_TYPE_PING     = 3,  /* hỏi "còn sống không?" (cả hai phía đều có thể gửi) */
    ECHO_TYPE_PONG     = 4,  /* trả lời PING */
    ECHO_TYPE_PUSH     = 5   /* server -> client chủ động, không có REQUEST tương ứng */
};

/* Cờ trong trường flags (có thể OR nhiều cờ). */
enum echo_flag {
    ECHO_FLAG_RETRANS = 1u << 0  /* khung gửi lại do lần trước không nhận được trả lời */
};

/* Header đã giải mã sang số của máy (không còn big-endian). */
typedef struct {
    uint8_t  flags;     /* ECHO_FLAG_* */
    uint16_t type;      /* enum echo_type */
    uint16_t app_type;  /* mã nghiệp vụ / mã trạng thái */
    uint32_t seq;       /* số thứ tự khung */
    uint32_t ack;       /* dự phòng */
    uint64_t req_id;    /* mã yêu cầu để chống xử lý trùng */
    uint32_t length;    /* số byte payload */
    uint32_t crc32;     /* CRC đọc được trong khung (chỉ có nghĩa ở phía nhận) */
} echo_header;

/* Một khung nhận được: header + payload cấp phát động. */
typedef struct {
    echo_header header;
    uint8_t *payload;   /* malloc; NULL nếu length = 0; giải phóng bằng echo_frame_free() */
} echo_frame;

/*
 * CRC-32 (đa thức 0xEDB88320, giống zlib/Go hash/crc32) của một vùng nhớ.
 * Kết quả: mã CRC 32-bit.
 */
uint32_t echo_crc32(const uint8_t *data, size_t length);

/*
 * Đóng khung rồi gửi hết header + payload lên socket.
 *
 * Đầu vào:
 *   fd      : socket TCP đã kết nối.
 *   header  : các trường cần gửi (magic, version, crc do hàm tự điền).
 *   payload : dữ liệu `header->length` byte (được NULL nếu length = 0).
 * Kết quả:
 *   0 nếu gửi đủ; -1 nếu tham số sai hoặc lỗi socket.
 */
int echo_send_frame(int fd, const echo_header *header, const void *payload);

/* Mã trả về của echo_recv_frame() */
#define ECHO_RECV_OK          0   /* nhận đủ một khung hợp lệ */
#define ECHO_RECV_EOF         1   /* bên kia đóng gọn gàng trước khi gửi khung mới */
#define ECHO_RECV_ERROR      -1   /* lỗi socket, đóng giữa khung, hết bộ nhớ */
#define ECHO_RECV_TIMEOUT    -2   /* hết thời gian chờ mà chưa có byte nào */
#define ECHO_RECV_BAD_HEADER -3   /* sai magic / version / length quá lớn */
#define ECHO_RECV_BAD_CRC    -4   /* dữ liệu bị hỏng trên đường truyền */

/*
 * Đọc một khung hoàn chỉnh và kiểm tra CRC.
 *
 * Đầu vào:
 *   fd         : socket TCP đã kết nối.
 *   timeout_ms : thời gian chờ byte đầu tiên (mili giây); -1 = chờ mãi.
 * Đầu ra:
 *   [OUT] frame : khung nhận được khi trả về ECHO_RECV_OK; người gọi phải echo_frame_free().
 * Kết quả:
 *   Một trong các mã ECHO_RECV_* ở trên.
 */
int echo_recv_frame(int fd, echo_frame *frame, int timeout_ms);

/* Giải phóng payload của khung (gọi nhiều lần vẫn an toàn). */
void echo_frame_free(echo_frame *frame);

#endif
