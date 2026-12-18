/*
 * echo_transport.c - Đóng khung / mở khung 32 byte cho kết nối TCP client <-> gateway.
 *
 * Ý tưởng hoạt động:
 *   - Gửi: encode() ghi header thành 32 byte big-endian, tính CRC-32 trên
 *     (header có ô crc = 0) + payload, ghi CRC vào header rồi send_all() cả header
 *     lẫn payload. send_all() lặp vì send() có thể chỉ gửi được một phần.
 *   - Nhận: recv_exact() đọc ĐÚNG 32 byte header (lặp vì recv() có thể trả về từng
 *     mẩu), kiểm tra magic/version/length, đọc tiếp đúng `length` byte payload,
 *     tính lại CRC và so với CRC trong header. Sai thì báo ECHO_RECV_BAD_CRC.
 *   - poll() được dùng để chờ có dữ liệu với thời gian chờ giới hạn, nhờ đó bên gọi
 *     phân biệt được "im lặng quá lâu" (timeout) với "mất kết nối".
 *
 * Xem bố cục header ở include/echo_transport.h.
 */

#include "echo_transport.h"  /* echo_header, echo_frame, ECHO_* và khai báo các hàm công khai. */

#include <errno.h>        /* errno, EINTR để thử lại khi lời gọi hệ thống bị tín hiệu ngắt. */
#include <poll.h>         /* poll(), struct pollfd, POLLIN để chờ socket có dữ liệu có giới hạn thời gian. */
#include <stdlib.h>       /* malloc(), free() cho payload. */
#include <string.h>       /* memset() xóa header trước khi ghi. */
#include <sys/socket.h>   /* send(), recv(), MSG_NOSIGNAL. */

#define CRC_INIT 0xFFFFFFFFu  /* Giá trị khởi đầu và giá trị XOR cuối của CRC-32 chuẩn. */
#define CRC_POLY 0xEDB88320u  /* Đa thức CRC-32 dạng đảo bit (giống zlib và hash/crc32 của Go). */
#define CRC_OFFSET 20         /* Vị trí ô crc32 trong header (xem bảng ở echo_transport.h). */

/* ========================================================================= */
/* Ghi/đọc số nguyên big-endian (thứ tự byte mạng)                            */
/* ========================================================================= */
/*
 * Ghi từng byte bằng phép dịch bit thay vì memcpy(&v) để kết quả không phụ thuộc
 * máy là little-endian (x86) hay big-endian: byte cao nhất luôn đứng trước.
 */

static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void put64(uint8_t *p, uint64_t v) {
    put32(p, (uint32_t)(v >> 32));  /* 4 byte cao trước */
    put32(p + 4, (uint32_t)v);      /* 4 byte thấp sau */
}

static uint16_t get16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t get32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint64_t get64(const uint8_t *p) {
    return ((uint64_t)get32(p) << 32) | get32(p + 4);
}

/* ========================================================================= */
/* CRC-32                                                                     */
/* ========================================================================= */

/*
 * Cộng dồn @p length byte vào CRC đang tính (chưa XOR cuối).
 *
 * Đầu vào:
 *   crc    : giá trị đang tính dở (bắt đầu bằng CRC_INIT).
 *   data   : vùng byte cần đưa vào.
 *   length : số byte.
 * Kết quả:
 *   Giá trị CRC mới, dùng để gọi tiếp cho vùng nhớ sau (vd header rồi payload).
 *
 * Thuật toán bitwise: mỗi byte XOR vào 8 bit thấp, rồi 8 lần dịch phải; bit bị đẩy
 * ra là 1 thì XOR thêm đa thức. Chậm hơn dùng bảng tra nhưng ngắn, dễ đối chiếu.
 */
static uint32_t crc_update(uint32_t crc, const uint8_t *data, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? CRC_POLY : 0u);
    }
    return crc;
}

uint32_t echo_crc32(const uint8_t *data, size_t length) {
    return crc_update(CRC_INIT, data, length) ^ CRC_INIT;
}

/*
 * Ghi header thành 32 byte theo đúng bố cục giao thức.
 *
 * Đầu vào:
 *   h   : header cần ghi.
 *   crc : giá trị đặt vào ô crc32 (0 khi đang tính CRC).
 * Đầu ra:
 *   [OUT] out : 32 byte header (byte dự phòng = 0).
 */
static void encode(const echo_header *h, uint8_t out[ECHO_HEADER_SIZE], uint32_t crc) {
    memset(out, 0, ECHO_HEADER_SIZE);
    put16(out + 0, ECHO_MAGIC);
    out[2] = ECHO_VERSION;
    out[3] = h->flags;
    put16(out + 4, h->type);
    put16(out + 6, h->app_type);
    put32(out + 8, h->seq);
    put32(out + 12, h->ack);
    put32(out + 16, h->length);
    put32(out + CRC_OFFSET, crc);
    put64(out + 24, h->req_id);
}

/*
 * CRC của cả khung: header (với ô crc bằng 0) nối với payload.
 * Ô crc phải bằng 0 lúc tính vì CRC chưa biết khi đang tính chính nó.
 */
static uint32_t frame_crc(const echo_header *h, const uint8_t *payload) {
    uint8_t raw[ECHO_HEADER_SIZE];
    encode(h, raw, 0);
    uint32_t crc = crc_update(CRC_INIT, raw, ECHO_HEADER_SIZE);
    if (h->length) crc = crc_update(crc, payload, h->length);
    return crc ^ CRC_INIT;
}

/* ========================================================================= */
/* Gửi/nhận đủ byte                                                           */
/* ========================================================================= */

/*
 * Gửi hết @p length byte. send() trên TCP có thể chỉ gửi một phần (bộ đệm gửi
 * đầy), nên phải lặp cho tới khi đủ.
 *
 * Kết quả: 0 nếu gửi đủ; -1 nếu lỗi hoặc kết nối đã đóng.
 */
static int send_all(int fd, const uint8_t *data, size_t length) {
    size_t sent = 0;
    while (sent < length) {
        /* MSG_NOSIGNAL: bên kia đã đóng thì send() trả lỗi EPIPE thay vì phát SIGPIPE giết tiến trình. */
        ssize_t n = send(fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;  /* bị tín hiệu ngắt giữa chừng: gửi lại phần còn thiếu */
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

/*
 * Đọc ĐÚNG @p length byte (TCP có thể trả về từng mẩu nhỏ).
 *
 * Đầu vào:
 *   fd              : socket.
 *   timeout_ms      : thời gian chờ mẩu ĐẦU TIÊN; -1 = chờ mãi.
 *   allow_clean_eof : 1 nếu bên kia đóng kết nối TRƯỚC byte đầu tiên thì coi là kết
 *                     thúc bình thường (dùng khi đọc header của khung mới).
 * Đầu ra:
 *   [OUT] data : vùng nhớ nhận đủ length byte.
 * Kết quả:
 *   0 = đủ; ECHO_RECV_EOF = đóng gọn; ECHO_RECV_TIMEOUT = hết giờ; ECHO_RECV_ERROR = lỗi
 *   hoặc bị đóng giữa chừng.
 */
static int recv_exact(int fd, uint8_t *data, size_t length, int timeout_ms, int allow_clean_eof) {
    size_t got = 0;
    while (got < length) {
        /* Chờ socket có dữ liệu, tối đa timeout_ms. poll() bị tín hiệu ngắt thì chờ lại. */
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        int ready;
        do {
            ready = poll(&pfd, 1, timeout_ms);
        } while (ready < 0 && errno == EINTR);
        if (ready == 0) return ECHO_RECV_TIMEOUT;
        if (ready < 0) return ECHO_RECV_ERROR;

        ssize_t n = recv(fd, data + got, length - got, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return ECHO_RECV_ERROR;
        if (n == 0) {
            /* recv() = 0 nghĩa là bên kia đã đóng. Đóng khi chưa nhận byte nào của khung
             * mới là bình thường; đóng giữa khung là lỗi (khung bị cụt). */
            return (got == 0 && allow_clean_eof) ? ECHO_RECV_EOF : ECHO_RECV_ERROR;
        }
        got += (size_t)n;
        /* Đã bắt đầu nhận khung: các mẩu còn lại chỉ được chờ tối đa 5 giây, để một bên
         * gửi nửa khung rồi treo không giữ luồng nhận mãi mãi. */
        timeout_ms = 5000;
    }
    return ECHO_RECV_OK;
}

/* ========================================================================= */
/* API công khai                                                              */
/* ========================================================================= */

int echo_send_frame(int fd, const echo_header *input, const void *payload) {
    /* Từ chối khung quá lớn hoặc khai báo có payload mà con trỏ rỗng. */
    if (!input || input->length > ECHO_MAX_PAYLOAD || (input->length && !payload)) return -1;

    const uint8_t *body = payload;
    uint8_t raw[ECHO_HEADER_SIZE];
    encode(input, raw, frame_crc(input, body));  /* header hoàn chỉnh, đã có CRC */

    if (send_all(fd, raw, sizeof(raw)) < 0) return -1;
    return input->length ? send_all(fd, body, input->length) : 0;
}

int echo_recv_frame(int fd, echo_frame *frame, int timeout_ms) {
    uint8_t raw[ECHO_HEADER_SIZE];
    memset(frame, 0, sizeof(*frame));

    /* 1. Đọc đủ 32 byte header. */
    int rc = recv_exact(fd, raw, sizeof(raw), timeout_ms, 1);
    if (rc != ECHO_RECV_OK) return rc;

    /* 2. Kiểm tra sớm: sai magic/version tức là không phải khung của giao thức này;
     *    length quá lớn thì không cấp phát (tránh bị gửi số rác làm cạn bộ nhớ). */
    if (get16(raw) != ECHO_MAGIC || raw[2] != ECHO_VERSION || get32(raw + 16) > ECHO_MAX_PAYLOAD)
        return ECHO_RECV_BAD_HEADER;

    /* 3. Giải mã các trường sang số của máy. */
    frame->header.flags    = raw[3];
    frame->header.type     = get16(raw + 4);
    frame->header.app_type = get16(raw + 6);
    frame->header.seq      = get32(raw + 8);
    frame->header.ack      = get32(raw + 12);
    frame->header.length   = get32(raw + 16);
    frame->header.crc32    = get32(raw + CRC_OFFSET);
    frame->header.req_id   = get64(raw + 24);

    /* 4. Đọc đủ payload. */
    if (frame->header.length) {
        frame->payload = malloc(frame->header.length);
        if (!frame->payload) return ECHO_RECV_ERROR;
        rc = recv_exact(fd, frame->payload, frame->header.length, timeout_ms, 0);
        if (rc != ECHO_RECV_OK) {
            echo_frame_free(frame);
            return rc;
        }
    }

    /* 5. Tính lại CRC và so sánh: khác nhau nghĩa là dữ liệu bị hỏng trên đường. */
    if (frame_crc(&frame->header, frame->payload) != frame->header.crc32) {
        echo_frame_free(frame);
        return ECHO_RECV_BAD_CRC;
    }
    return ECHO_RECV_OK;
}

void echo_frame_free(echo_frame *frame) {
    free(frame->payload);
    frame->payload = NULL;  /* gọi lại lần nữa cũng không free hai lần */
}
