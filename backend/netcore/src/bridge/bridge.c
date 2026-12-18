/*
 * bridge.c - Đọc/ghi khung trên đường nội bộ netcore (C) <-> Go.
 *
 * Chức năng: đóng gói và giải mã header 24 byte, gửi/nhận ĐÚNG MỘT khung trên socket TCP.
 * Dùng bởi: bridge_gateway.c (mỗi client một kết nối sang Go), tools/bridge_cli.c,
 * tests/test_bridge.c.
 *
 * Điểm mấu chốt của file này (TCP là dòng byte):
 *   - send() có thể chỉ gửi ĐƯỢC MỘT PHẦN dữ liệu  -> phải lặp cho đến khi gửi hết.
 *   - recv() có thể trả về ít hơn số byte cần đọc  -> phải lặp cho đến khi đủ.
 * Hai hàm send_all / recv_all bên dưới xử lý việc đó.
 *
 * Khác với echo_transport.c (phía client): ở đây recv() chặn, không có timeout,
 * vì gateway dùng select() để chỉ gọi recv khi chắc chắn đã có dữ liệu.
 */

#include <stdio.h>       /* fprintf(), perror() in lỗi. */
#include <stdlib.h>      /* malloc(), free() cho payload. */
#include <string.h>      /* memset() xóa struct sockaddr_in. */
#include <errno.h>       /* errno, EINTR để thử lại khi bị tín hiệu ngắt. */
#include <unistd.h>      /* close() đóng socket. */
#include <poll.h>        /* poll() trong bridge_wait_readable(). */
#include <sys/types.h>   /* ssize_t. */
#include <sys/socket.h>  /* socket(), connect(), send(), recv(), setsockopt(), MSG_NOSIGNAL. */
#include <netinet/in.h>  /* struct sockaddr_in, htons(), IPPROTO_TCP. */
#include <netinet/tcp.h> /* TCP_NODELAY tắt thuật toán Nagle. */
#include <arpa/inet.h>   /* inet_pton() đổi "127.0.0.1" sang dạng nhị phân. */

#include "bridge.h"      /* bridge_header, bridge_frame, BRIDGE_* và khai báo hàm công khai. */

/* ---------- Đóng gói số nguyên vào byte theo thứ tự byte mạng (big-endian) ----------
 * Ghi từng byte bằng phép dịch bit để kết quả giống nhau trên mọi máy
 * (x86 là little-endian, nếu memcpy thẳng thì thứ tự byte sẽ bị ngược). */

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v);
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static void put_u64(uint8_t *p, uint64_t v) {
    put_u32(p, (uint32_t)(v >> 32));
    put_u32(p + 4, (uint32_t)(v));
}

static uint16_t get_u16(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t get_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

static uint64_t get_u64(const uint8_t *p) {
    return ((uint64_t)get_u32(p) << 32) | get_u32(p + 4);
}

/*
 * bridge_encode_header
 * Ý nghĩa : Chuyển header (số nguyên của máy) thành 24 byte theo thứ tự byte mạng.
 *           Tự viết thay cho htonl/htons để rõ từng byte nằm ở đâu (xem bảng trong bridge.h).
 * Đầu vào : h   - header cần đóng gói
 * Đầu ra  : [OUT] out - mảng 24 byte nhận kết quả
 */
void bridge_encode_header(const bridge_header *h, uint8_t out[BRIDGE_HEADER_SIZE]) {
    put_u16(out + 0, BRIDGE_MAGIC);
    out[2] = BRIDGE_VERSION;
    out[3] = h->kind;
    put_u16(out + 4, h->type);
    put_u16(out + 6, h->status);
    put_u32(out + 8, h->conn_id);
    put_u64(out + 12, h->req_id);
    put_u32(out + 20, h->length);
}

/*
 * bridge_decode_header
 * Ý nghĩa : Giải mã 24 byte nhận được thành header, đồng thời kiểm tra hợp lệ.
 * Đầu vào : in - 24 byte vừa đọc từ socket
 * Đầu ra  : [OUT] h - header đã giải mã (chỉ dùng khi trả về BRIDGE_DECODE_OK)
 *           Trả về BRIDGE_DECODE_OK, hoặc BAD_MAGIC / BAD_VERSION / TOO_LARGE.
 */
int bridge_decode_header(const uint8_t in[BRIDGE_HEADER_SIZE], bridge_header *h) {
    /* Kiểm tra magic/version trước: sai nghĩa là bên kia không nói cùng giao thức. */
    if (get_u16(in) != BRIDGE_MAGIC) return BRIDGE_DECODE_BAD_MAGIC;
    if (in[2] != BRIDGE_VERSION)     return BRIDGE_DECODE_BAD_VERSION;

    h->kind    = in[3];
    h->type    = get_u16(in + 4);
    h->status  = get_u16(in + 6);
    h->conn_id = get_u32(in + 8);
    h->req_id  = get_u64(in + 12);
    h->length  = get_u32(in + 20);
    /* Chặn length quá lớn TRƯỚC khi malloc, tránh bị số rác làm cạn bộ nhớ. */
    if (h->length > BRIDGE_MAX_PAYLOAD) return BRIDGE_DECODE_TOO_LARGE;
    return BRIDGE_DECODE_OK;
}

/*
 * send_all
 * Ý nghĩa : Gửi hết "len" byte. send() có thể chỉ gửi được một phần nên phải lặp.
 * Đầu vào : fd  - socket đã kết nối
 *           buf - dữ liệu cần gửi
 *           len - số byte
 * Đầu ra  : 0 nếu đã gửi hết; -1 nếu lỗi (đã in perror).
 */
static int send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        /* MSG_NOSIGNAL: nếu bên kia đã đóng thì nhận lỗi EPIPE thay vì bị hệ điều hành kill bằng SIGPIPE */
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;   /* bị tín hiệu ngắt giữa chừng, thử lại */
            perror("send");
            return -1;
        }
        p   += n;           /* tiến con trỏ qua phần đã gửi */
        len -= (size_t)n;   /* còn lại bao nhiêu byte */
    }
    return 0;
}

/*
 * recv_all
 * Ý nghĩa : Đọc ĐÚNG "len" byte. recv() có thể trả về ít hơn nên phải lặp cho đến khi đủ.
 * Đầu vào : fd  - socket đã kết nối
 *           len - số byte cần đọc
 * Đầu ra  : [OUT] buf - vùng nhớ nhận dữ liệu
 *           1  nếu đã đọc đủ len byte
 *           0  nếu bên kia đóng kết nối NGAY TRƯỚC byte đầu tiên (đóng sạch sẽ, không mất dữ liệu)
 *           -1 nếu lỗi, hoặc bên kia đóng khi mới đọc được một phần (khung bị cắt ngang)
 */
static int recv_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(fd, p + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("recv");
            return -1;
        }
        if (n == 0) {                        /* recv() = 0: bên kia đã đóng kết nối */
            if (got == 0) return 0;
            fprintf(stderr, "recv: ket noi dong khi dang doc do (%zu/%zu byte)\n", got, len);
            return -1;
        }
        got += (size_t)n;
    }
    return 1;
}

/*
 * bridge_connect
 * Ý nghĩa : Tạo socket TCP và kết nối tới server Go (Bước 1-3 của client TCP).
 * Đầu vào : ip   - địa chỉ IPv4 dạng chuỗi (vd "127.0.0.1")
 *           port - cổng của bridge (mặc định 9100)
 * Đầu ra  : file descriptor (>= 0) nếu thành công; -1 nếu thất bại (đã in lỗi).
 */
int bridge_connect(const char *ip, int port) {
    /* Bước 1: tạo socket TCP (AF_INET = IPv4, SOCK_STREAM = TCP) */
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == -1) {
        perror("socket");
        return -1;
    }

    /* Bước 2: khai báo địa chỉ server; cổng phải đổi sang thứ tự byte mạng bằng htons() */
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        fprintf(stderr, "dia chi IP khong hop le: %s\n", ip);
        close(sock);
        return -1;
    }

    /* Bước 3: kết nối (bắt tay 3 bước TCP diễn ra trong connect) */
    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("connect");
        close(sock);
        return -1;
    }

    /* Khung nhỏ, cần gửi ngay: tắt thuật toán Nagle (gom nhiều gói nhỏ trước khi gửi) để giảm độ trễ */
    int one = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    return sock;
}

/*
 * bridge_send_frame
 * Ý nghĩa : Gửi một khung (header + payload) lên đường nội bộ.
 * Đầu vào : fd      - socket đã kết nối
 *           h       - header (trường length sẽ được ghi đè bằng "len")
 *           payload - dữ liệu JSON, có thể NULL nếu len = 0
 *           len     - số byte payload
 * Đầu ra  : 0 nếu thành công; -1 nếu lỗi hoặc payload quá lớn.
 */
int bridge_send_frame(int fd, const bridge_header *h, const char *payload, size_t len) {
    if (len > BRIDGE_MAX_PAYLOAD) {
        fprintf(stderr, "payload qua lon: %zu byte\n", len);
        return -1;
    }

    bridge_header copy = *h;        /* chép ra để không sửa header của người gọi */
    copy.length = (uint32_t)len;    /* length luôn khớp với số byte thật sự gửi */

    uint8_t hdr[BRIDGE_HEADER_SIZE];
    bridge_encode_header(&copy, hdr);

    /* Gửi header trước rồi payload; bên nhận đọc theo đúng thứ tự này. */
    if (send_all(fd, hdr, sizeof(hdr)) < 0) return -1;
    if (len > 0 && send_all(fd, payload, len) < 0) return -1;
    return 0;
}

/*
 * bridge_recv_frame
 * Ý nghĩa : Đọc đúng một khung: đọc đủ 24 byte header, kiểm tra, rồi đọc đủ "length" byte payload.
 * Đầu vào : fd - socket đã kết nối
 * Đầu ra  : [OUT] f - khung nhận được (nhớ gọi bridge_frame_free sau khi dùng)
 *           Trả về 0 nếu thành công; 1 nếu server đóng kết nối sạch sẽ; -1 nếu lỗi.
 */
int bridge_recv_frame(int fd, bridge_frame *f) {
    uint8_t hdr[BRIDGE_HEADER_SIZE];
    f->payload = NULL;

    /* 1. Header */
    int rc = recv_all(fd, hdr, sizeof(hdr));
    if (rc == 0) return 1;
    if (rc < 0)  return -1;

    int dec = bridge_decode_header(hdr, &f->hdr);
    if (dec != BRIDGE_DECODE_OK) {
        fprintf(stderr, "header khong hop le (ma %d)\n", dec);
        return -1;
    }

    /* 2. Payload: đã biết chính xác cần đọc bao nhiêu byte nhờ trường length. */
    if (f->hdr.length > 0) {
        f->payload = (char *)malloc((size_t)f->hdr.length + 1);   /* +1 cho '\0' */
        if (f->payload == NULL) {
            perror("malloc");
            return -1;
        }
        if (recv_all(fd, f->payload, f->hdr.length) != 1) {
            free(f->payload);
            f->payload = NULL;
            return -1;
        }
        f->payload[f->hdr.length] = '\0';   /* để in/so sánh như chuỗi C */
    }
    return 0;
}

/*
 * bridge_frame_free
 * Ý nghĩa : Giải phóng payload của khung (an toàn khi payload = NULL, gọi hai lần cũng không sao).
 */
void bridge_frame_free(bridge_frame *f) {
    free(f->payload);
    f->payload = NULL;
}

/*
 * bridge_wait_readable
 * Ý nghĩa : Chờ tối đa timeout_ms mili-giây cho đến khi socket có dữ liệu để đọc.
 *           Dùng để không bị "treo" mãi ở recv() khi chỉ muốn đợi tin PUSH trong một khoảng thời gian.
 * Đầu vào : fd, timeout_ms (-1 = chờ mãi)
 * Đầu ra  : 1 nếu có dữ liệu (hoặc bên kia đóng), 0 nếu hết thời gian, -1 nếu lỗi.
 */
int bridge_wait_readable(int fd, int timeout_ms) {
    struct pollfd pfd;
    pfd.fd      = fd;
    pfd.events  = POLLIN;
    pfd.revents = 0;

    int rc;
    do {
        rc = poll(&pfd, 1, timeout_ms);
    } while (rc < 0 && errno == EINTR);   /* bị tín hiệu ngắt thì chờ lại */

    if (rc < 0) {
        perror("poll");
        return -1;
    }
    return rc > 0 ? 1 : 0;
}

/* Tên của kind để in log, vd BRIDGE_PUSH -> "PUSH". */
const char *bridge_kind_name(uint8_t kind) {
    switch (kind) {
    case BRIDGE_REQUEST:    return "REQUEST";
    case BRIDGE_RESPONSE:   return "RESPONSE";
    case BRIDGE_PUSH:       return "PUSH";
    case BRIDGE_CONN_OPEN:  return "CONN_OPEN";
    case BRIDGE_CONN_CLOSE: return "CONN_CLOSE";
    case BRIDGE_PING:       return "PING";
    case BRIDGE_PONG:       return "PONG";
    case BRIDGE_KICK:       return "KICK";
    default:                return "UNKNOWN";
    }
}

/* Tên của một số loại thông điệp để in log; loại không có trong danh sách -> "?". */
const char *bridge_type_name(uint16_t type) {
    switch (type) {
    case MSG_SYS_HEALTH:    return "SYS_HEALTH";
    case MSG_AUTH_REGISTER: return "AUTH_REGISTER";
    case MSG_AUTH_LOGIN:    return "AUTH_LOGIN";
    case MSG_AUTH_LOGOUT:   return "AUTH_LOGOUT";
    case MSG_AUTH_TOKEN:    return "AUTH_TOKEN";
    case MSG_FLIGHT_SEARCH: return "FLIGHT_SEARCH";
    case MSG_FLIGHT_GET:    return "FLIGHT_GET";
    case MSG_FLIGHT_LIST:   return "FLIGHT_LIST";
    default:                return "?";
    }
}
