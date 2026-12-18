/*
 * lossy_proxy.c - Proxy TCP "mạng xấu": đứng giữa client và server, chuyển tiếp byte
 *                 hai chiều nhưng có thể cố ý LÀM MẤT, LÀM HỎNG hoặc LÀM CHẬM dữ liệu.
 *
 * Mục đích:
 *   Chứng minh cơ chế chịu lỗi của giao thức khung 32 byte:
 *     - mất trả lời  -> client hết giờ, gửi lại cùng req_id, server không xử lý trùng;
 *     - hỏng 1 byte  -> bên nhận phát hiện sai CRC (ECHO_RECV_BAD_CRC);
 *     - trễ          -> thấy được tác dụng của timeout và PING/PONG.
 *
 * Ý tưởng hoạt động:
 *
 *     client ──> [proxy :listen_port] ──> server 127.0.0.1:server_port
 *            <──                       <──
 *
 *   - Mỗi client kết nối vào proxy được phục vụ bởi một luồng relay(). Luồng mở một
 *     kết nối "upstream" tới server thật rồi dùng poll() chờ đồng thời trên cả hai socket:
 *     bên nào có dữ liệu thì recv() rồi send() sang bên kia.
 *   - Các lỗi chỉ áp dụng cho chiều server -> client, và mỗi loại chỉ xảy ra MỘT lần
 *     cho mỗi kết nối (drop_reply_once, corrupt_reply_once).
 *   - Proxy không hiểu khung: nó làm việc trên từng mẩu byte recv() được.
 *
 * Biên dịch (Linux/WSL, thư mục backend/netcore):
 *   make bin/lossy_proxy
 * Chạy:
 *   ./bin/lossy_proxy listen_port server_port [drop_reply_once] [corrupt_reply_once] [delay_ms]
 * Ví dụ:
 *   ./bin/lossy_proxy 9002 9001 1        # mất trả lời đầu tiên
 *   ./bin/lossy_proxy 9002 9001 0 1      # hỏng 1 byte payload của trả lời đầu tiên
 *   ./bin/lossy_proxy 9001 9000 0 0 500  # mỗi mẩu dữ liệu trễ 500 ms
 */

#include "echo_transport.h"  /* ECHO_HEADER_SIZE: vị trí byte payload đầu tiên để làm hỏng. */

#include <arpa/inet.h>    /* inet_pton(), htons(), htonl(). */
#include <netinet/in.h>   /* struct sockaddr_in, INADDR_ANY. */
#include <poll.h>         /* poll(), struct pollfd: chờ đồng thời trên hai socket. */
#include <pthread.h>      /* pthread_create(), pthread_detach(): mỗi kết nối một luồng. */
#include <stdint.h>       /* uint16_t. */
#include <stdio.h>        /* printf(), fprintf(), perror(). */
#include <stdlib.h>       /* atoi(), calloc(), free(). */
#include <string.h>       /* strcpy(). */
#include <sys/socket.h>   /* socket(), setsockopt(), bind(), listen(), accept(), connect(), send(), recv(), shutdown(). */
#include <unistd.h>       /* close(), usleep(). */

#define RELAY_BUF_SIZE 8192  /* Kích thước mẩu dữ liệu chuyển tiếp mỗi lần. */

/*
 * Thông tin truyền cho luồng relay() của một kết nối (cấp phát động, luồng tự free).
 */
typedef struct {
    int client;        /* socket phía client (đã accept) */
    char host[64];     /* địa chỉ server thật, luôn "127.0.0.1" */
    int server_port;   /* cổng server thật */
    int drop_reply;    /* khác 0: bỏ mẩu trả lời đầu tiên từ server */
    int corrupt;       /* khác 0: lật 1 bit ở byte payload đầu tiên của trả lời đầu tiên */
    int delay_ms;      /* trễ thêm trước khi chuyển mỗi mẩu (cả hai chiều) */
} proxy_args;

/*
 * Mở kết nối TCP tới host:port.
 * Kết quả: socket đã kết nối; -1 nếu lỗi.
 */
static int dial(const char *host, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/*
 * Gửi hết @p length byte sang @p to (send() có thể chỉ gửi một phần).
 * Kết quả: 0 nếu đủ; -1 nếu kết nối lỗi.
 */
static int forward_all(int to, const unsigned char *buf, size_t length) {
    size_t off = 0;
    while (off < length) {
        ssize_t sent = send(to, buf + off, length - off, 0);
        if (sent <= 0) return -1;
        off += (size_t)sent;
    }
    return 0;
}

/*
 * Luồng chuyển tiếp của một client: client <-> proxy <-> server.
 *
 * Đầu vào:
 *   v : proxy_args* do main() cấp phát; hàm này giải phóng khi kết thúc.
 * Kết quả:
 *   Luôn NULL. Khi một bên đóng hoặc lỗi, đóng cả hai socket.
 */
static void *relay(void *v) {
    proxy_args *a = v;
    int upstream = dial(a->host, a->server_port);  /* kết nối tới server thật */
    if (upstream < 0) {
        close(a->client);
        free(a);
        return NULL;
    }

    int c = a->client;
    unsigned char buf[RELAY_BUF_SIZE];
    int drop = a->drop_reply;   /* bản sao cục bộ: dùng xong thì tắt, chỉ gây lỗi một lần */
    int corrupt = a->corrupt;

    for (;;) {
        /* p[0] = phía client, p[1] = phía server. Chờ đến khi một trong hai có dữ liệu. */
        struct pollfd p[2] = {{.fd = c, .events = POLLIN}, {.fd = upstream, .events = POLLIN}};
        int n = poll(p, 2, -1);
        if (n <= 0) break;

        for (int i = 0; i < 2; ++i) {
            if (!(p[i].revents & POLLIN)) continue;

            int from = p[i].fd;
            int to = i ? c : upstream;  /* từ server thì gửi cho client, và ngược lại */
            ssize_t got = recv(from, buf, sizeof(buf), 0);
            if (got <= 0) goto done;    /* một bên đóng/lỗi: kết thúc phiên */

            if (a->delay_ms) usleep((useconds_t)a->delay_ms * 1000u);

            /* Lỗi 1: nuốt mẩu trả lời đầu tiên của server (client sẽ phải gửi lại). */
            if (i == 1 && drop) {
                drop = 0;
                fprintf(stderr, "proxy: dropped one server reply chunk\n");
                continue;
            }
            /* Lỗi 2: lật bit thấp của byte ngay sau header 32 byte = byte payload đầu tiên,
             * nên CRC bên nhận sẽ không khớp. */
            if (i == 1 && corrupt && got > (ssize_t)ECHO_HEADER_SIZE) {
                buf[ECHO_HEADER_SIZE] ^= 1;
                corrupt = 0;
                fprintf(stderr, "proxy: corrupted one payload byte\n");
            }
            if (forward_all(to, buf, (size_t)got) < 0) goto done;
        }
        /* Socket báo lỗi / bị treo máy (HUP) / không hợp lệ: dừng chuyển tiếp. */
        if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL) || p[1].revents & (POLLERR | POLLHUP | POLLNVAL))
            break;
    }

done:
    shutdown(c, SHUT_RDWR);
    shutdown(upstream, SHUT_RDWR);
    close(c);
    close(upstream);
    free(a);
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s listen_port server_port [drop_reply_once] [corrupt_reply_once] [delay_ms]\n", argv[0]);
        return 2;
    }
    int listen_port = atoi(argv[1]);
    int server_port = atoi(argv[2]);
    int drop    = argc > 3 ? atoi(argv[3]) : 0;
    int corrupt = argc > 4 ? atoi(argv[4]) : 0;
    int delay   = argc > 5 ? atoi(argv[5]) : 0;

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));  /* chạy lại ngay trên cổng cũ */
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons((uint16_t)listen_port),
    };
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(listener, 128) < 0) {
        perror("listen");
        return 1;
    }
    printf("Lossy proxy :%d -> 127.0.0.1:%d\n", listen_port, server_port);

    for (;;) {
        int c = accept(listener, NULL, NULL);
        if (c < 0) continue;

        /* calloc: các trường chưa gán đều bằng 0. */
        proxy_args *x = calloc(1, sizeof(*x));
        if (!x) {
            close(c);
            continue;
        }
        x->client = c;
        strcpy(x->host, "127.0.0.1");
        x->server_port = server_port;
        x->drop_reply = drop;
        x->corrupt = corrupt;
        x->delay_ms = delay;

        pthread_t t;
        if (pthread_create(&t, NULL, relay, x)) {
            close(c);
            free(x);
            continue;
        }
        pthread_detach(t);  /* luồng tự dọn khi xong, main không join */
    }
}
