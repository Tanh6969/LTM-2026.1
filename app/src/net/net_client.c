/**
 * @file net_client.c
 * @brief Cài đặt TCP client của app: Winsock (Windows) hoặc POSIX socket, khung 32 byte, CRC-32.
 *
 * Ý tưởng hoạt động:
 *   - Kết nối "lười": chưa nối khi tạo client, chỉ nối khi gửi request đầu tiên
 *     (connect_client). Mất kết nối thì đóng socket, lần gửi sau tự nối lại.
 *   - TCP là luồng byte, không giữ ranh giới thông điệp, nên read_all/write_all lặp
 *     tới khi đủ số byte. Mỗi khung nhận được đều kiểm tra magic, version, độ dài và
 *     CRC trước khi dùng (read_frame).
 *   - net_client_request() gửi REQUEST rồi chờ đúng RESPONSE có cùng req_id
 *     (wait_response). Trong lúc chờ: PING thì trả PONG, PUSH thì chuyển cho push
 *     handler, khung khác thì bỏ.
 *   - Nối lại phiên: server nhận diện người dùng theo KẾT NỐI. Kết nối mới thì server
 *     chưa biết ta là ai, nên nếu đã đăng nhập (có sessionId) thì gửi AUTH_RESUME
 *     trước request đầu tiên trên kết nối mới (cờ must_resume).
 *
 * Luồng: mọi hàm ở đây CHẶN (blocking), chỉ worker thread trong request.c gọi tới.
 * Riêng session_id/must_resume có thể bị GTK main thread sửa (đăng nhập/đăng xuất)
 * qua net_client_set_session(), nên được bảo vệ bằng session_mu.
 *
 * Bố cục header: xem net_client.h (giống backend/netcore/include/echo_transport.h).
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L  /* bật getaddrinfo(), freeaddrinfo() trên Linux. */
#endif
#include "net_client.h"   /* NetClient, NetReply, NetPushHandler và khai báo hàm công khai. */
#include "protocol.h"     /* MSG_RESUME: gửi lại sessionId khi kết nối mới. */

#include <stdio.h>        /* snprintf() tạo chuỗi cổng và payload JSON. */
#include <stdlib.h>       /* malloc(), calloc(), free(). */
#include <string.h>       /* strlen(), memcpy(), memset(). */
#include <time.h>         /* time() giới hạn tần suất thử kết nối lại. */
#include <glib.h>         /* GMutex bảo vệ session_id giữa hai luồng. */

#ifdef _WIN32
/* Windows: socket nằm trong Winsock, có kiểu và tên hàm đóng riêng. */
#define WIN32_LEAN_AND_MEAN       /* bỏ bớt phần windows.h không dùng, biên dịch nhanh hơn */
#include <winsock2.h>             /* socket(), connect(), send(), recv(), select(), WSAStartup(). */
#include <ws2tcpip.h>             /* getaddrinfo(), freeaddrinfo(), struct addrinfo. */
typedef SOCKET socket_t;
#define BAD_SOCKET INVALID_SOCKET
#define close_socket closesocket
#else
/* Linux/macOS: socket POSIX, socket là một số nguyên (file descriptor). */
#include <errno.h>                /* errno. */
#include <sys/socket.h>           /* socket(), connect(), send(), recv(), setsockopt(). */
#include <arpa/inet.h>            /* htons(), htonl(), ntohs(), ntohl(). */
#include <netdb.h>                /* getaddrinfo(), freeaddrinfo(), struct addrinfo. */
#include <sys/time.h>             /* struct timeval cho SO_RCVTIMEO và select(). */
#include <unistd.h>               /* close(). */
typedef int socket_t;
#define BAD_SOCKET (-1)
#define close_socket close
#endif

#define HEADER_SIZE 32u                /* header cố định 32 byte */
#define MAX_PAYLOAD (1024u * 1024u)    /* payload tối đa 1 MiB (khớp gateway) */
#define MAGIC 0x4c54u                  /* "LT" */
#define VERSION 1u
/* Trường kind (offset 4) của khung */
#define KIND_REQUEST 1u
#define KIND_RESPONSE 2u
#define KIND_PING 3u
#define KIND_PONG 4u
#define KIND_PUSH 5u

/** Trạng thái của một client (một kết nối TCP tới gateway). */
struct NetClient {
    char *host;                 /**< tên máy/IP gateway */
    uint16_t port;              /**< cổng gateway (9000) */
    socket_t fd;                /**< socket; BAD_SOCKET = chưa nối hoặc đã mất kết nối */
    uint32_t seq;               /**< số thứ tự khung gửi đi, tăng dần */
    uint64_t next_id;           /**< req_id cho request kế tiếp, tăng dần */
    char session_id[65];        /**< 64 ký tự hex + '\0'; rỗng = chưa đăng nhập */
    int must_resume;            /**< 1 = kết nối hiện tại chưa gửi AUTH_RESUME */
    NetPushHandler push_handler;/**< hàm nhận tin PUSH (gọi trên worker thread) */
    void *push_data;            /**< tham số người dùng cho push_handler */
    time_t last_reconnect;      /**< lần thử nối lại gần nhất (net_client_poll) */
    GMutex session_mu;          /**< bảo vệ session_id và must_resume */
#ifdef _WIN32
    int winsock_ready;          /**< WSAStartup thành công, cần WSACleanup khi giải phóng */
#endif
};

/* Sao chép chuỗi bằng malloc (người nhận free). NULL nếu hết bộ nhớ. */
static char *copy_text(const char *s) {
    size_t n = strlen(s) + 1;
    char *out = malloc(n);
    if (out) memcpy(out, s, n);
    return out;
}

/* ========================================================================= */
/* Ghi/đọc số nguyên big-endian (thứ tự byte mạng)                            */
/* ========================================================================= */

/*
 * Giống bài 8 (net.c): đổi sang thứ tự byte mạng bằng htons/htonl rồi memcpy vào
 * header; khi đọc thì memcpy ra rồi ntohs/ntohl. Dùng memcpy (không ép kiểu con trỏ)
 * vì các trường nằm ở vị trí lẻ trong header (offset 6, 20...).
 */
static void put16(unsigned char *p, uint16_t v) {
    uint16_t n = htons(v);   /* máy -> mạng (big-endian) */
    memcpy(p, &n, 2);
}

static void put32(unsigned char *p, uint32_t v) {
    uint32_t n = htonl(v);
    memcpy(p, &n, 4);
}

/* req_id 64 bit: không có htonll chuẩn nên ghi 32 bit cao trước, 32 bit thấp sau. */
static void put64(unsigned char *p, uint64_t v) {
    put32(p, (uint32_t)(v >> 32));
    put32(p + 4, (uint32_t)v);
}

static uint16_t get16(const unsigned char *p) {
    uint16_t n;
    memcpy(&n, p, 2);
    return ntohs(n);         /* mạng -> máy */
}

static uint32_t get32(const unsigned char *p) {
    uint32_t n;
    memcpy(&n, p, 4);
    return ntohl(n);
}

static uint64_t get64(const unsigned char *p) {
    return ((uint64_t)get32(p) << 32) | get32(p + 4);
}

/*
 * Cộng dồn @p len byte vào CRC-32 đang tính (đa thức 0xEDB88320, giống gateway và Go).
 * Bắt đầu với 0xFFFFFFFF, XOR 0xFFFFFFFF ở cuối để ra CRC chuẩn.
 */
static uint32_t crc32_update(uint32_t crc, const unsigned char *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (unsigned j = 0; j < 8; j++)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return crc;
}

/* ========================================================================= */
/* Kết nối                                                                    */
/* ========================================================================= */

/*
 * Đóng socket (nếu đang mở). Nếu đã đăng nhập thì bật must_resume: kết nối sau phải
 * gửi AUTH_RESUME vì server gắn phiên với kết nối cũ, không phải với app.
 */
static void disconnect_client(NetClient *c) {
    if (c->fd != BAD_SOCKET) {
        close_socket(c->fd);
        c->fd = BAD_SOCKET;
    }
    g_mutex_lock(&c->session_mu);
    if (c->session_id[0]) c->must_resume = 1;
    g_mutex_unlock(&c->session_mu);
}

/*
 * Nối tới gateway nếu chưa nối.
 * Kết quả: 0 nếu đã có kết nối; -1 nếu không nối được.
 *
 * getaddrinfo() đổi tên máy ("localhost", "192.168.1.5") thành danh sách địa chỉ
 * (có thể cả IPv4 lẫn IPv6); thử lần lượt tới khi một địa chỉ nối được.
 */
static int connect_client(NetClient *c) {
    if (c->fd != BAD_SOCKET) return 0;
    char port[8];
    snprintf(port, sizeof port, "%u", c->port);
    struct addrinfo hints = {0}, *list = NULL, *it;
    hints.ai_family = AF_UNSPEC;        /* IPv4 hoặc IPv6 đều được */
    hints.ai_socktype = SOCK_STREAM;    /* TCP */
    if (getaddrinfo(c->host, port, &hints, &list) != 0) return -1;

    for (it = list; it; it = it->ai_next) {
        socket_t fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (fd == BAD_SOCKET) continue;
        /* Giới hạn 5 giây cho mỗi lần send/recv: server treo thì app báo lỗi thay vì
         * worker thread bị kẹt mãi. Windows nhận DWORD mili giây, POSIX nhận struct timeval. */
#ifdef _WIN32
        DWORD timeout = 5000;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof timeout);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof timeout);
#else
        struct timeval timeout = {.tv_sec = 5, .tv_usec = 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
#endif
        if (connect(fd, it->ai_addr, (int)it->ai_addrlen) == 0) {
            c->fd = fd;
            break;
        }
        close_socket(fd);   /* địa chỉ này không nối được, thử địa chỉ tiếp theo */
    }
    freeaddrinfo(list);
    return c->fd == BAD_SOCKET ? -1 : 0;
}

/* ========================================================================= */
/* Gửi/nhận khung                                                             */
/* ========================================================================= */

/*
 * Gửi hết @p n byte (send() có thể chỉ gửi một phần). Mỗi lần gửi tối đa 64 KiB vì
 * send() của Winsock nhận độ dài kiểu int.
 * Kết quả: 0 nếu đủ; -1 nếu lỗi, hết giờ hoặc kết nối đóng.
 */
static int write_all(socket_t fd, const unsigned char *p, size_t n) {
    while (n) {
        int chunk = n > 65536 ? 65536 : (int)n;
        int sent = send(fd, (const char *)p, chunk, 0);
        if (sent <= 0) return -1;
        p += sent;
        n -= (size_t)sent;
    }
    return 0;
}

/*
 * Đọc đủ @p n byte (recv() có thể trả về từng mẩu).
 * Kết quả: 0 nếu đủ; -1 nếu lỗi, hết 5 giây (SO_RCVTIMEO) hoặc server đóng (recv = 0).
 */
static int read_all(socket_t fd, unsigned char *p, size_t n) {
    while (n) {
        int chunk = n > 65536 ? 65536 : (int)n;
        int got = recv(fd, (char *)p, chunk, 0);
        if (got <= 0) return -1;
        p += got;
        n -= (size_t)got;
    }
    return 0;
}

/*
 * Đóng khung và gửi.
 *
 * Đầu vào:
 *   kind : KIND_REQUEST / KIND_PONG...
 *   type : mã thông điệp (vd MSG_FLIGHT_SEARCH); 0 với PONG.
 *   id   : req_id; 0 với PONG.
 *   seq  : số thứ tự khung (PONG lặp lại seq của PING).
 *   body, len : payload JSON (len = 0 thì body có thể NULL).
 * Kết quả: 0 nếu gửi đủ; -1 nếu lỗi.
 */
static int send_frame(NetClient *c, uint16_t kind, uint16_t type, uint64_t id,
                      uint32_t seq, const char *body, size_t len) {
    if (len > MAX_PAYLOAD) return -1;
    unsigned char header[HEADER_SIZE] = {0};   /* flags, ack, crc đều = 0 */
    put16(header, MAGIC);
    header[2] = VERSION;
    put16(header + 4, kind);
    put16(header + 6, type);
    put32(header + 8, seq);
    put32(header + 16, (uint32_t)len);
    put64(header + 24, id);
    /* CRC tính trên header (lúc này ô crc ở offset 20 vẫn = 0) nối với payload,
     * rồi mới ghi vào offset 20. */
    uint32_t crc = crc32_update(0xffffffffu, header, HEADER_SIZE);
    crc = crc32_update(crc, (const unsigned char *)body, len) ^ 0xffffffffu;
    put32(header + 20, crc);
    if (write_all(c->fd, header, HEADER_SIZE) != 0) return -1;
    return len ? write_all(c->fd, (const unsigned char *)body, len) : 0;
}

/*
 * Đọc một khung hoàn chỉnh và kiểm tra.
 *
 * Đầu ra:
 *   [OUT] kind : loại khung (KIND_*).
 *   [OUT] type : mã thông điệp; trong RESPONSE là mã trạng thái.
 *   [OUT] id   : req_id.
 *   [OUT] seq  : số thứ tự khung.
 *   [OUT] body : payload malloc, có '\0' ở cuối (người gọi free).
 * Kết quả: 0 nếu khung hợp lệ; -1 nếu lỗi mạng, sai header hoặc sai CRC.
 */
static int read_frame(NetClient *c, uint16_t *kind, uint16_t *type, uint64_t *id,
                      uint32_t *seq, char **body) {
    unsigned char header[HEADER_SIZE];
    if (read_all(c->fd, header, HEADER_SIZE) != 0) return -1;
    uint32_t len = get32(header + 16);
    /* Kiểm tra trước khi malloc: header rác có thể khai length rất lớn. */
    if (get16(header) != MAGIC || header[2] != VERSION || len > MAX_PAYLOAD) return -1;
    uint32_t expected = get32(header + 20);
    memset(header + 20, 0, 4);   /* đặt ô crc về 0 để tính lại giống bên gửi */
    char *payload = malloc((size_t)len + 1);
    if (!payload) return -1;
    if (len && read_all(c->fd, (unsigned char *)payload, len) != 0) {
        free(payload);
        return -1;
    }
    payload[len] = 0;   /* JSON dùng như chuỗi C */
    uint32_t crc = crc32_update(0xffffffffu, header, HEADER_SIZE);
    crc = crc32_update(crc, (const unsigned char *)payload, len) ^ 0xffffffffu;
    if (crc != expected) {   /* dữ liệu hỏng trên đường truyền */
        free(payload);
        return -1;
    }
    *kind = get16(header + 4);
    *type = get16(header + 6);
    *seq = get32(header + 8);
    *id = get64(header + 24);
    *body = payload;
    return 0;
}

/*
 * Đọc khung cho tới khi gặp RESPONSE có req_id = @p id.
 * Trong lúc chờ: PING -> trả PONG; PUSH -> gọi push handler; khung khác -> bỏ.
 *
 * Đầu ra:
 *   [OUT] status : mã trạng thái của RESPONSE (0 = thành công).
 *   [OUT] body   : payload JSON (người gọi free hoặc giao cho NetReply).
 * Kết quả: 0 nếu nhận được; -1 nếu lỗi mạng (người gọi cần ngắt kết nối).
 */
static int wait_response(NetClient *c, uint64_t id, uint16_t *status, char **body) {
    for (;;) {
        uint16_t kind, type;
        uint64_t got_id;
        uint32_t seq;
        char *payload = NULL;
        if (read_frame(c, &kind, &type, &got_id, &seq, &payload) != 0) return -1;

        if (kind == KIND_PING) {
            /* Gateway hỏi còn sống không: trả PONG cùng seq rồi chờ tiếp. */
            int rc = send_frame(c, KIND_PONG, 0, 0, seq, NULL, 0);
            free(payload);
            if (rc != 0) return -1;
            continue;
        }
        if (kind == KIND_PUSH) {
            /* Tin đẩy đến giữa lúc chờ (vd SEAT_MAP_CHANGED): không được làm mất. */
            if (c->push_handler) c->push_handler(type, payload, c->push_data);
            free(payload);
            continue;
        }
        if (kind == KIND_RESPONSE && got_id == id) {
            *status = type;
            *body = payload;
            return 0;
        }
        free(payload);   /* RESPONSE của yêu cầu khác (đến muộn): bỏ qua */
    }
}

/* ========================================================================= */
/* API công khai                                                              */
/* ========================================================================= */

/*
 * Tạo client cho gateway @p host:@p port. Chưa mở socket (kết nối lười).
 * seq và next_id bắt đầu từ 1: req_id = 0 dành cho khung không gắn request (PONG, PUSH).
 * Kết quả: client mới; NULL nếu hết bộ nhớ hoặc (Windows) WSAStartup thất bại.
 */
NetClient *net_client_new(const char *host, uint16_t port) {
    NetClient *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->host = copy_text(host);
    c->port = port;
    c->fd = BAD_SOCKET;   /* kết nối lười: chưa nối ở đây */
    c->seq = 1;
    c->next_id = 1;
    g_mutex_init(&c->session_mu);
#ifdef _WIN32
    /* Windows bắt buộc khởi động Winsock (phiên bản 2.2) trước khi dùng bất kỳ hàm socket nào. */
    WSADATA data;
    c->winsock_ready = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    if (!c->winsock_ready) {
        net_client_free(c);
        return NULL;
    }
#endif
    if (!c->host) {
        net_client_free(c);
        return NULL;
    }
    return c;
}

/* Đóng socket, dọn Winsock (Windows), hủy mutex và giải phóng client. NULL thì bỏ qua.
 * Chỉ gọi sau khi worker thread đã dừng (net_worker_stop), vì không còn ai dùng socket. */
void net_client_free(NetClient *c) {
    if (!c) return;
    disconnect_client(c);
#ifdef _WIN32
    if (c->winsock_ready) WSACleanup();
#endif
    g_mutex_clear(&c->session_mu);
    free(c->host);
    free(c);
}

/*
 * Báo cho giao diện biết phiên vừa được nối lại. Trong lúc mất mạng server không push tới
 * được, nên giao diện phải chủ động tải lại dữ liệu. Dùng chung đường với push vì push
 * handler đã lo việc chuyển từ worker thread sang GTK main thread.
 */
static void notify_resumed(NetClient *c) {
    if (c->push_handler) c->push_handler(LOCAL_SESSION_RESUMED, "{}", c->push_data);
}

/*
 * Gửi một request và chờ phản hồi (CHẶN, chỉ gọi trên worker thread).
 * Đầu vào: type - mã MSG_*; json - payload, không được NULL, tối đa 1 MiB.
 * Kết quả: NetReply, hoặc .error != NULL (lỗi tham số / không nối được / mất kết nối),
 *          hoặc .status + .body do server trả về. Người gọi giải phóng bằng net_reply_clear.
 * Gồm hai bước: (1) nếu kết nối mới mà đang có phiên thì gửi AUTH_RESUME trước;
 *               (2) gửi request thật rồi chờ RESPONSE cùng req_id.
 */
NetReply net_client_request(NetClient *c, uint16_t type, const char *json) {
    NetReply reply = {0};
    if (!c || !json || strlen(json) > MAX_PAYLOAD) {
        reply.error = copy_text("Yêu cầu không hợp lệ hoặc quá lớn.");
        return reply;
    }
    if (connect_client(c) != 0) {
        reply.error = copy_text("Không kết nối được TCP server.");
        return reply;
    }

    /* Chụp sessionId dưới khóa: main thread có thể đăng xuất giữa chừng. */
    char saved_session[65];
    int must_resume;
    g_mutex_lock(&c->session_mu);
    memcpy(saved_session, c->session_id, sizeof saved_session);
    must_resume = c->must_resume;
    g_mutex_unlock(&c->session_mu);

    /* ---- Bước 1 (nếu cần): kết nối mới mà đang đăng nhập -> gửi AUTH_RESUME trước ---- */
    if (must_resume && saved_session[0] && type != MSG_RESUME) {
        char payload[96];
        snprintf(payload, sizeof payload, "{\"sessionId\":\"%s\"}", saved_session);
        uint64_t resume_id = c->next_id++;
        if (send_frame(c, KIND_REQUEST, MSG_RESUME, resume_id, c->seq++, payload, strlen(payload)) != 0)
            goto network_error;

        uint16_t status;
        char *body = NULL;
        if (wait_response(c, resume_id, &status, &body) != 0) goto network_error;
        if (status != 0) {
            /* Phiên đã hết hạn/bị thu hồi: quên phiên và trả lỗi này cho người gọi
             * (vd 401 -> app chuyển về trạng thái chưa đăng nhập). */
            g_mutex_lock(&c->session_mu);
            c->session_id[0] = 0;
            c->must_resume = 0;
            g_mutex_unlock(&c->session_mu);
            reply.status = status;
            reply.body = body;
            return reply;
        }
        free(body);
        g_mutex_lock(&c->session_mu);
        c->must_resume = 0;   /* kết nối này đã được gắn lại phiên */
        g_mutex_unlock(&c->session_mu);
        notify_resumed(c);
    }

    /* ---- Bước 2: gửi request thật và chờ đúng phản hồi ---- */
    uint64_t id = c->next_id++;
    if (send_frame(c, KIND_REQUEST, type, id, c->seq++, json, strlen(json)) != 0) goto network_error;

    uint16_t status;
    char *body = NULL;
    if (wait_response(c, id, &status, &body) != 0) goto network_error;
    if (type == MSG_RESUME && status == 0) {
        /* Chính request này là AUTH_RESUME (từ net_client_poll) và thành công. */
        g_mutex_lock(&c->session_mu);
        c->must_resume = 0;
        g_mutex_unlock(&c->session_mu);
    }
    reply.status = status;
    reply.body = body;
    return reply;

network_error:
    /* Kết nối hỏng: đóng để lần gửi sau nối lại từ đầu (và tự gửi AUTH_RESUME). */
    disconnect_client(c);
    reply.error = copy_text("Kết nối bị ngắt hoặc phản hồi TCP không hợp lệ.");
    return reply;
}

/* Đăng ký hàm nhận PUSH; request.c gọi một lần lúc khởi động worker (trước khi có kết nối). */
void net_client_set_push_handler(NetClient *c, NetPushHandler handler, void *data) {
    if (!c) return;
    c->push_handler = handler;
    c->push_data = data;
}

/*
 * Việc làm lúc rảnh của worker (gọi mỗi ~100 ms khi hàng đợi trống):
 *   - Mất kết nối + có phiên: thử nối lại bằng MSG_RESUME, không quá một lần mỗi 5 giây
 *     để không dội server khi nó đang tắt. Chưa đăng nhập thì không nối, chờ request sau.
 *   - Đang kết nối: dùng select() timeout 0 xem có khung chờ sẵn (PUSH/PING) không;
 *     có thì đọc một khung và xử lý, không có thì trả về ngay, không chặn.
 */
void net_client_poll(NetClient *c) {
    if (!c) return;

    /* ---- Đang mất kết nối: nếu đã đăng nhập thì thử nối lại, tối đa 5 giây một lần ---- */
    if (c->fd == BAD_SOCKET) {
        time_t now = time(NULL);
        char saved_session[65];
        g_mutex_lock(&c->session_mu);
        memcpy(saved_session, c->session_id, sizeof saved_session);
        g_mutex_unlock(&c->session_mu);
        if (saved_session[0] && now - c->last_reconnect >= 5) {
            c->last_reconnect = now;
            char payload[96];
            snprintf(payload, sizeof payload, "{\"sessionId\":\"%s\"}", saved_session);
            /* Nối lại ngay để kịp nhận PUSH, không đợi người dùng bấm gì. */
            NetReply reply = net_client_request(c, MSG_RESUME, payload);
            if (reply.status == 401) {   /* phiên không còn hợp lệ */
                g_mutex_lock(&c->session_mu);
                c->session_id[0] = 0;
                c->must_resume = 0;
                g_mutex_unlock(&c->session_mu);
            }
            if (!reply.error && reply.status == 0) notify_resumed(c);
            net_reply_clear(&reply);
        }
        return;
    }

    /* ---- Đang kết nối: xem có khung nào đang chờ không, KHÔNG chặn ---- */
    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(c->fd, &readfds);
    struct timeval timeout = {.tv_sec = 0, .tv_usec = 0};   /* timeout 0: select trả về ngay */
    int ready = select((int)c->fd + 1, &readfds, NULL, NULL, &timeout);
    if (ready <= 0) return;   /* không có gì để đọc */

    uint16_t kind, type;
    uint64_t id;
    uint32_t seq;
    char *body = NULL;
    if (read_frame(c, &kind, &type, &id, &seq, &body) != 0) {
        disconnect_client(c);   /* recv() = 0: gateway đã đóng, hoặc khung hỏng */
        return;
    }
    if (kind == KIND_PING) {
        if (send_frame(c, KIND_PONG, 0, 0, seq, NULL, 0) != 0) disconnect_client(c);
    } else if (kind == KIND_PUSH && c->push_handler) {
        c->push_handler(type, body, c->push_data);
    }
    free(body);
}

/*
 * Ghi nhớ sessionId (gọi trên GTK main thread khi đăng nhập/đăng xuất, nên phải khóa
 * session_mu vì worker đọc cùng dữ liệu). Phiên mới bật must_resume = 1: request kế tiếp
 * sẽ gửi AUTH_RESUME trước để chắc chắn kết nối hiện tại gắn đúng phiên này (thừa một lượt
 * nếu vừa LOGIN trên chính kết nối đó, nhưng vô hại). Nếu request kế tiếp chính là
 * MSG_RESUME thì bỏ bước gửi thêm, và cờ được xóa khi resume thành công.
 */
void net_client_set_session(NetClient *c, const char *session_id) {
    if (!c) return;
    g_mutex_lock(&c->session_mu);
    if (!session_id || strlen(session_id) != 64) {
        /* NULL hoặc sai độ dài = đăng xuất: quên phiên. */
        c->session_id[0] = 0;
        c->must_resume = 0;
        g_mutex_unlock(&c->session_mu);
        return;
    }
    memcpy(c->session_id, session_id, 65);
    c->must_resume = 1;
    g_mutex_unlock(&c->session_mu);
}

/* Giải phóng body/error của NetReply (cả hai cấp phát bằng malloc). */
void net_reply_clear(NetReply *reply) {
    if (!reply) return;
    free(reply->body);
    free(reply->error);
    *reply = (NetReply){0};   /* tránh free hai lần nếu gọi lại */
}
