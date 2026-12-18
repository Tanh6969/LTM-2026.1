/*
 * bridge_gateway.c - C gateway: client (khung 32 byte, CRC) <-> Go (khung bridge 24 byte).
 *
 * Vị trí trong hệ thống:
 *
 *   app GTK ──TCP :9000──> [ gateway ] ──TCP :9100──> server Go ──> PostgreSQL
 *            khung 32 byte              khung bridge 24 byte
 *            (echo_transport.h)         (bridge.h)
 *
 * Mô hình: concurrent server, mỗi client một luồng (pthread, detach).
 *   - main() accept() client, gán conn_id tăng dần, tạo luồng serve_client().
 *   - serve_client() mở MỘT kết nối bridge riêng sang Go cho client đó (bfd), báo
 *     CONN_OPEN kèm IP client, rồi dùng select() theo dõi đồng thời 2 socket:
 *       + cfd (client) có dữ liệu -> đọc khung 32 byte, kiểm CRC, đổi sang khung
 *         bridge (thêm conn_id) rồi gửi sang Go;
 *       + bfd (Go) có dữ liệu      -> đọc khung bridge, RESPONSE/PUSH thì đổi sang
 *         khung 32 byte gửi về client; KICK thì đóng kết nối.
 *   - Client ngắt hoặc lỗi -> gửi CONN_CLOSE cho Go rồi đóng cả hai socket.
 *
 * Gateway chỉ đọc header, payload JSON chuyển nguyên vẹn (không cần sửa khi thêm message mới).
 * Mỗi client chỉ được có tối đa 1 yêu cầu đang chờ phản hồi (pending_id).
 *
 * Log: xem include/log.h. Gateway ghi những gì phía Go không thấy được: IP client,
 * lý do ngắt kết nối, khung hỏng (sai header/CRC), mất kết nối tới Go; cùng với
 * header của mỗi khung IN/OUT/PUSH và thời gian xử lý. Không ghi payload (có thể
 * chứa mật khẩu, thông tin cá nhân).
 *
 * Biên dịch (Linux/WSL, thư mục backend/netcore): make bin/bridge_gateway
 * Chạy: bridge_gateway <client_port=9000> <bridge_ip=127.0.0.1> <bridge_port=9100>
 */
#define _POSIX_C_SOURCE 200809L  /* bật clock_gettime(), CLOCK_MONOTONIC trong chuẩn POSIX. */

#include "bridge.h"          /* bridge_connect(), bridge_send_frame(), bridge_recv_frame(), BRIDGE_*: phía Go. */
#include "echo_transport.h"  /* echo_recv_frame(), echo_send_frame(), ECHO_*: phía client. */
#include "log.h"             /* log_init_from_env(), log_write(), LOG_*. */

#include <arpa/inet.h>    /* inet_ntop() đổi IP client sang chuỗi; htons(), ntohs(), htonl(). */
#include <errno.h>        /* errno, EINTR. */
#include <inttypes.h>     /* PRIu64 để in uint64_t (req_id) bằng printf. */
#include <netinet/in.h>   /* struct sockaddr_in, INADDR_ANY, INET_ADDRSTRLEN. */
#include <pthread.h>      /* pthread_create(), pthread_detach(): mỗi client một luồng. */
#include <signal.h>       /* signal(SIGPIPE, SIG_IGN). */
#include <stdatomic.h>    /* atomic_uint, atomic_fetch_add/sub: bộ đếm dùng chung không cần mutex. */
#include <stdint.h>       /* uint16_t, uint32_t, uint64_t. */
#include <stdio.h>        /* snprintf(). */
#include <stdlib.h>       /* atoi(), calloc(), free(). */
#include <string.h>       /* strlen(), strerror(). */
#include <sys/select.h>   /* select(), fd_set, FD_ZERO/FD_SET/FD_ISSET: chờ trên 2 socket cùng lúc. */
#include <sys/socket.h>   /* socket(), setsockopt(), bind(), listen(), accept(), shutdown(). */
#include <time.h>         /* clock_gettime() đo thời gian xử lý. */
#include <unistd.h>       /* close(). */

/*
 * Thông tin main() truyền cho luồng serve_client() (cấp phát động, luồng tự free).
 */
typedef struct {
    int      client_fd;       /* socket của client vừa accept() */
    uint32_t conn_id;         /* mã kết nối gateway tự gán, gửi kèm mọi khung sang Go */
    char     peer[64];        /* "ip:port" của client, lấy từ accept() */
    char     bridge_ip[64];   /* địa chỉ server Go */
    int      bridge_port;     /* cổng bridge của Go (mặc định 9100) */
} client_arg;

/* Biến atomic: nhiều luồng cùng tăng/giảm mà không cần mutex, không bị mất cập nhật. */
static atomic_uint next_conn_id   = 1;   /* conn_id cho client kế tiếp (0 dành cho sự kiện chung) */
static atomic_int  active_clients = 0;   /* số client đang kết nối, chỉ để ghi log */

/* Thời gian đơn điệu (không bị ảnh hưởng khi đổi giờ hệ thống), đơn vị ms. Dùng để đo khoảng thời gian. */
static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/*
 * Gửi cho client một RESPONSE báo lỗi do chính gateway tạo (vd Go không chạy -> 503).
 *
 * Đầu vào:
 *   fd      : socket client.
 *   seq/req : seq và req_id để client ghép với yêu cầu (0 nếu chưa có yêu cầu nào).
 *   status  : mã lỗi, đặt trong trường app_type của RESPONSE.
 *   message : nội dung lỗi (chuỗi kết thúc '\0').
 */
static void send_client_error(int fd, uint32_t seq, uint64_t req, uint16_t status, const char *message) {
    echo_header h = {
        .type = ECHO_TYPE_RESPONSE, .app_type = status,
        .seq = seq, .req_id = req, .length = (uint32_t)strlen(message)
    };
    (void)echo_send_frame(fd, &h, message);   /* (void): gửi lỗi thất bại cũng không làm gì thêm được */
}

/*
 * Đổi mã lỗi của echo_recv_frame thành lý do ngắt kết nối để ghi log (và ghi WARN cho khung hỏng).
 *
 * Đầu vào:
 *   rc          : mã trả về ECHO_RECV_*.
 *   cid         : conn_id để ghi log.
 *   saved_errno : errno ngay sau khi đọc lỗi (lưu lại vì log_write có thể làm đổi errno).
 *   buf, cap    : bộ đệm để tạo chuỗi lý do có kèm strerror.
 * Kết quả:
 *   Chuỗi lý do (hằng hoặc trỏ vào buf).
 */
static const char *client_recv_reason(int rc, uint32_t cid, int saved_errno, char *buf, size_t cap) {
    switch (rc) {
    case ECHO_RECV_EOF:
        return "client_closed";
    case ECHO_RECV_TIMEOUT:
        return "timeout_mid_frame";
    case ECHO_RECV_BAD_HEADER:
        log_write(LOG_WARN, cid, "BAD_FRAME header khong hop le (magic/version/length)");
        return "bad_header";
    case ECHO_RECV_BAD_CRC:
        log_write(LOG_WARN, cid, "BAD_FRAME sai CRC32");
        return "bad_crc";
    default:
        snprintf(buf, cap, "client_error(%s)", saved_errno ? strerror(saved_errno) : "dong giua khung");
        return buf;
    }
}

/*
 * Luồng phục vụ một client: nối client với Go và chuyển khung hai chiều cho tới khi ngắt.
 *
 * Đầu vào:
 *   opaque : client_arg* do main() cấp phát; hàm chép dữ liệu ra biến cục bộ rồi free ngay.
 * Kết quả:
 *   Luôn NULL. Trước khi thoát: báo CONN_CLOSE cho Go, đóng 2 socket, ghi log DISCONNECT.
 */
static void *serve_client(void *opaque) {
    client_arg *a = opaque;
    int      cfd = a->client_fd;
    uint32_t cid = a->conn_id;
    char     peer[64], bridge_ip[64];
    int      bridge_port = a->bridge_port;
    snprintf(peer, sizeof peer, "%s", a->peer);
    snprintf(bridge_ip, sizeof bridge_ip, "%s", a->bridge_ip);
    free(a);

    long long   started = now_ms();            /* để tính thời lượng phiên khi ngắt */
    unsigned    n_in = 0, n_out = 0, n_push = 0; /* đếm số khung để ghi log tổng kết */
    const char *reason = "unknown";            /* lý do ngắt, ghi vào log DISCONNECT */
    char        reason_buf[128];

    /* Mỗi client một kết nối riêng sang Go: phản hồi của client này không lẫn với client khác. */
    int bfd = bridge_connect(bridge_ip, bridge_port);
    if (bfd < 0) {
        log_write(LOG_ERROR, cid, "BRIDGE_DOWN khong ket noi duoc Go %s:%d, tra 503", bridge_ip, bridge_port);
        send_client_error(cfd, 0, 0, 503, "Go bridge unavailable");
        reason = "bridge_down";
        goto close_client;
    }

    /* Báo cho Go biết có client mới, kèm địa chỉ thật (Go không thấy được IP client vì đi qua gateway). */
    char open_json[128];
    snprintf(open_json, sizeof open_json, "{\"remote\":\"%s\",\"transport\":\"tcp\"}", peer);
    bridge_header meta = {0};
    meta.kind = BRIDGE_CONN_OPEN;
    meta.conn_id = cid;
    if (bridge_send_frame(bfd, &meta, open_json, strlen(open_json)) < 0) {
        reason = "bridge_send_failed";
        goto close_both;
    }

    /* Mỗi client chỉ có tối đa 1 yêu cầu đang chờ phản hồi. */
    uint64_t  pending_id = 0;       /* req_id đang chờ; 0 = không chờ gì */
    uint32_t  pending_seq = 0;      /* seq của yêu cầu đó, để trả lại đúng seq cho client */
    long long pending_since = 0;    /* lúc gửi sang Go, để đo thời gian xử lý */

    for (;;) {
        /* select() chặn tới khi ít nhất một trong hai socket có dữ liệu để đọc.
         * fd_set bị select() sửa nên phải dựng lại mỗi vòng. */
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(cfd, &ready);
        FD_SET(bfd, &ready);
        int maxfd = cfd > bfd ? cfd : bfd;   /* select cần fd lớn nhất + 1 */
        if (select(maxfd + 1, &ready, NULL, NULL, NULL) < 0) {   /* NULL timeout = chờ mãi */
            if (errno == EINTR) continue;
            snprintf(reason_buf, sizeof reason_buf, "select_error(%s)", strerror(errno));
            reason = reason_buf;
            break;
        }

        /* ---- Client -> Go ---- */
        if (FD_ISSET(cfd, &ready)) {
            echo_frame request;
            errno = 0;   /* xóa errno cũ để client_recv_reason biết lỗi có phải do socket không */
            /* select đã báo có dữ liệu; 60 s chỉ là giới hạn an toàn nếu client gửi nửa khung rồi im. */
            int rc = echo_recv_frame(cfd, &request, 60000);
            if (rc != ECHO_RECV_OK) {
                reason = client_recv_reason(rc, cid, errno, reason_buf, sizeof reason_buf);
                break;
            }
            const echo_header *rh = &request.header;

            /* PING của client: gateway tự trả PONG, không cần làm phiền Go. */
            if (rh->type == ECHO_TYPE_PING) {
                log_write(LOG_DEBUG, cid, "PING seq=%u -> PONG", rh->seq);
                echo_header pong = {.type = ECHO_TYPE_PONG, .seq = rh->seq};
                (void)echo_send_frame(cfd, &pong, NULL);
                echo_frame_free(&request);
                continue;
            }
            /* Client chỉ được gửi PING hoặc REQUEST; loại khác là sai giao thức. */
            if (rh->type != ECHO_TYPE_REQUEST) {
                log_write(LOG_WARN, cid, "PROTOCOL kind=%u khong mong doi tu client", rh->type);
                echo_frame_free(&request);
                reason = "unexpected_kind";
                break;
            }
            /* Đang chờ phản hồi mà lại gửi yêu cầu mới: app viết đúng thì không bao giờ xảy ra. */
            if (pending_id) {
                log_write(LOG_WARN, cid, "PROTOCOL REQUEST req=%" PRIu64 " gui khi req=%" PRIu64 " chua co phan hoi",
                          rh->req_id, pending_id);
                echo_frame_free(&request);
                reason = "request_while_pending";
                break;
            }

            n_in++;
            log_write(LOG_INFO, cid, "IN   type=0x%04x req=%" PRIu64 " seq=%u %uB",
                      rh->app_type, rh->req_id, rh->seq, rh->length);

            /* Dịch header 32 byte -> header bridge 24 byte. Payload JSON giữ nguyên. */
            bridge_header h = {0};
            h.kind = BRIDGE_REQUEST;
            h.type = rh->app_type;   /* mã nghiệp vụ, vd FLIGHT_SEARCH */
            h.conn_id = cid;         /* để Go biết yêu cầu đến từ client nào */
            h.req_id = rh->req_id;
            h.length = rh->length;
            /* Nhớ yêu cầu đang chờ để ghép với RESPONSE của Go. */
            pending_id = rh->req_id;
            pending_seq = rh->seq;
            pending_since = now_ms();

            rc = bridge_send_frame(bfd, &h, (const char *)request.payload, rh->length);
            echo_frame_free(&request);
            if (rc < 0) {
                log_write(LOG_ERROR, cid, "BRIDGE_DOWN gui sang Go that bai");
                reason = "bridge_send_failed";
                break;
            }
        }

        /* ---- Go -> Client ---- */
        if (FD_ISSET(bfd, &ready)) {
            bridge_frame response;
            int rc = bridge_recv_frame(bfd, &response);
            if (rc != 0) {
                log_write(LOG_ERROR, cid, "BRIDGE_DOWN Go %s ket noi", rc == 1 ? "da dong" : "loi");
                reason = rc == 1 ? "bridge_closed" : "bridge_error";
                break;
            }
            const bridge_header *bh = &response.hdr;
            int send_failed = 0;

            if (bh->kind == BRIDGE_RESPONSE && pending_id && bh->req_id == pending_id) {
                /* Đúng phản hồi đang chờ: đổi sang khung 32 byte, mã trạng thái đặt vào app_type. */
                echo_header out = {
                    .type = ECHO_TYPE_RESPONSE, .app_type = bh->status,
                    .seq = pending_seq, .req_id = bh->req_id, .length = bh->length
                };
                n_out++;
                log_write(LOG_INFO, cid, "OUT  type=0x%04x req=%" PRIu64 " status=%u %uB %lldms",
                          bh->type, bh->req_id, bh->status, bh->length, now_ms() - pending_since);
                send_failed = echo_send_frame(cfd, &out, response.payload) < 0;
                pending_id = 0;   /* hết chờ, client được gửi yêu cầu tiếp theo */
            } else if (bh->kind == BRIDGE_RESPONSE) {
                /* Phản hồi không khớp yêu cầu đang chờ (vd đến muộn): bỏ, chỉ ghi cảnh báo. */
                log_write(LOG_WARN, cid, "DROP RESPONSE req=%" PRIu64 " (dang cho req=%" PRIu64 ")",
                          bh->req_id, pending_id);
            } else if (bh->kind == BRIDGE_PUSH) {
                /* Tin Go chủ động gửi (vd SEAT_MAP_CHANGED): chuyển ngay cho client, không cần chờ yêu cầu. */
                echo_header out = {.type = ECHO_TYPE_PUSH, .app_type = bh->type, .length = bh->length};
                n_push++;
                log_write(LOG_INFO, cid, "PUSH type=0x%04x %uB", bh->type, bh->length);
                send_failed = echo_send_frame(cfd, &out, response.payload) < 0;
            } else if (bh->kind == BRIDGE_KICK) {
                /* Go yêu cầu đuổi client này (vd phiên bị thu hồi). */
                log_write(LOG_INFO, cid, "KICK Go yeu cau dong ket noi");
                bridge_frame_free(&response);
                reason = "kicked";
                break;
            } else {
                log_write(LOG_DEBUG, cid, "bo qua khung bridge kind=%s", bridge_kind_name(bh->kind));
            }
            bridge_frame_free(&response);
            if (send_failed) {
                reason = "client_send_failed";
                break;
            }
        }
    }

    /* Dọn dẹp. Hai nhãn vì khi chưa nối được Go thì chỉ cần đóng socket client. */
close_both: {
    /* Báo Go client đã ngắt để Go xóa phiên/kết nối tương ứng với conn_id. */
    bridge_header close_h = {0};
    close_h.kind = BRIDGE_CONN_CLOSE;
    close_h.conn_id = cid;
    (void)bridge_send_frame(bfd, &close_h, NULL, 0);
    shutdown(bfd, SHUT_RDWR);
    close(bfd);
}
close_client:
    shutdown(cfd, SHUT_RDWR);
    close(cfd);
    int left = atomic_fetch_sub(&active_clients, 1) - 1;   /* fetch_sub trả giá trị TRƯỚC khi trừ */
    log_write(LOG_INFO, cid, "DISCONNECT %s reason=%s dur=%lldms in=%u out=%u push=%u active=%d",
              peer, reason, now_ms() - started, n_in, n_out, n_push, left);
    return NULL;
}

/*
 * Điểm vào: mở cổng cho client, mỗi client accept() được thì tạo một luồng serve_client().
 *
 * Tham số dòng lệnh (đều không bắt buộc):
 *   argv[1] : cổng cho client (mặc định 9000)
 *   argv[2] : IP server Go (mặc định 127.0.0.1)
 *   argv[3] : cổng bridge của Go (mặc định 9100)
 */
int main(int argc, char **argv) {
    int client_port = argc > 1 ? atoi(argv[1]) : 9000;
    const char *bridge_ip = argc > 2 ? argv[2] : "127.0.0.1";
    int bridge_port = argc > 3 ? atoi(argv[3]) : 9100;

    /* Ghi vào socket client vừa ngắt thì nhận lỗi, thay vì SIGPIPE giết cả gateway. */
    signal(SIGPIPE, SIG_IGN);
    log_init_from_env();

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) {
        log_write(LOG_ERROR, 0, "socket: %s", strerror(errno));
        return 1;
    }
    int one = 1;
    /* Cho phép khởi động lại gateway ngay trên cổng cũ, không phải chờ TIME_WAIT. */
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons((uint16_t)client_port)
    };
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(listener, 128) < 0) {
        log_write(LOG_ERROR, 0, "bind/listen cong %d: %s", client_port, strerror(errno));
        close(listener);
        return 1;
    }
    log_write(LOG_INFO, 0, "START gateway lang nghe :%d, Go bridge %s:%d", client_port, bridge_ip, bridge_port);

    for (;;) {
        /* accept() điền địa chỉ client vào peer_addr để ghi log và báo cho Go. */
        struct sockaddr_in peer_addr;
        socklen_t peer_len = sizeof(peer_addr);
        int fd = accept(listener, (struct sockaddr *)&peer_addr, &peer_len);
        if (fd < 0) {
            if (errno != EINTR) log_write(LOG_ERROR, 0, "accept: %s", strerror(errno));
            continue;
        }

        /* Dữ liệu cho luồng phải nằm trên heap: biến cục bộ của vòng lặp sẽ bị ghi đè ở client sau. */
        client_arg *a = calloc(1, sizeof(*a));
        if (!a) {
            log_write(LOG_ERROR, 0, "calloc that bai, tu choi ket noi");
            close(fd);
            continue;
        }
        char ip[INET_ADDRSTRLEN] = "?";
        inet_ntop(AF_INET, &peer_addr.sin_addr, ip, sizeof ip);   /* IP nhị phân -> "192.168.1.5" */
        snprintf(a->peer, sizeof a->peer, "%s:%u", ip, (unsigned)ntohs(peer_addr.sin_port));
        a->client_fd = fd;
        a->conn_id = atomic_fetch_add(&next_conn_id, 1);   /* lấy số hiện tại rồi tăng, an toàn đa luồng */
        snprintf(a->bridge_ip, sizeof a->bridge_ip, "%s", bridge_ip);
        a->bridge_port = bridge_port;

        int now_active = atomic_fetch_add(&active_clients, 1) + 1;
        log_write(LOG_INFO, a->conn_id, "CONNECT %s active=%d", a->peer, now_active);

        pthread_t t;
        int err = pthread_create(&t, NULL, serve_client, a);
        if (err) {
            log_write(LOG_ERROR, a->conn_id, "pthread_create: %s, dong ket noi", strerror(err));
            atomic_fetch_sub(&active_clients, 1);
            close(fd);
            free(a);
            continue;
        }
        pthread_detach(t);   /* luồng tự giải phóng khi xong, main không cần join */
    }
}
