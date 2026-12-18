/*
 * echo_client.c - Client dòng lệnh: gửi từng dòng nhập từ bàn phím thành khung REQUEST
 *                 và in RESPONSE nhận được. Dùng để thử gateway / echo_server bằng tay.
 *
 * Ý tưởng hoạt động:
 *   - Kết nối TCP tới ip:port. Mỗi dòng nhập (thường là JSON) được gửi trong một khung
 *     REQUEST có app_type do người dùng chọn (vd 0x0101) và một req_id mới.
 *   - Chờ RESPONSE tối đa 2 giây. Hết giờ thì GỬI LẠI cùng req_id, bật cờ
 *     ECHO_FLAG_RETRANS (tối đa 4 lần gửi). Server thấy req_id đã xử lý sẽ trả lại kết
 *     quả cũ nên gửi lại không gây xử lý trùng (vd không đặt vé hai lần).
 *   - Trong lúc chờ, nếu server gửi PING thì trả PONG ngay rồi chờ tiếp.
 *   - Mã trạng thái nằm trong trường app_type của RESPONSE (0 = thành công).
 *
 * Biên dịch (Linux/WSL, thư mục backend/netcore):
 *   make bin/echo_client
 * Chạy:
 *   ./bin/echo_client [ip] [port] [app_type]
 * Ví dụ:
 *   ./bin/echo_client 127.0.0.1 9000 0x0101
 *   gõ: {"departureCity":"HAN"}   ... gõ /quit để thoát
 */

#include "echo_transport.h"  /* echo_header, echo_frame, echo_send_frame(), echo_recv_frame(), echo_frame_free(). */

#include <arpa/inet.h>    /* inet_pton() đổi "127.0.0.1" sang địa chỉ nhị phân; htons(). */
#include <errno.h>        /* errno cho perror(). */
#include <netinet/in.h>   /* struct sockaddr_in. */
#include <stdint.h>       /* uint16_t, uint32_t, uint64_t. */
#include <stdio.h>        /* printf(), fprintf(), perror(), getline(), fwrite(), putchar(). */
#include <stdlib.h>       /* atoi(), strtoul(), free(). */
#include <string.h>       /* strlen(), strcmp(). */
#include <sys/socket.h>   /* socket(), connect(). */
#include <time.h>         /* clock_gettime() lấy thời gian nano giây để sinh req_id. */
#include <unistd.h>       /* close(), getpid(). */

#define MAX_SENDS        4     /* Gửi tối đa 4 lần (1 lần đầu + 3 lần gửi lại). */
#define REPLY_TIMEOUT_MS 2000  /* Chờ RESPONSE bao lâu trước khi gửi lại. */

/*
 * Mở kết nối TCP tới ip:port.
 *
 * Đầu vào:
 *   ip   : địa chỉ IPv4 dạng chuỗi, vd "127.0.0.1".
 *   port : cổng server.
 * Kết quả:
 *   Socket đã kết nối; -1 nếu địa chỉ sai hoặc không kết nối được.
 */
static int connect_to(const char *ip, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/*
 * Sinh req_id gần như duy nhất: trộn giây, nano giây và PID tiến trình.
 * Hai client chạy cùng lúc (khác PID) hoặc hai yêu cầu liên tiếp (khác nano giây)
 * sẽ ra mã khác nhau.
 */
static uint64_t make_id(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return ((uint64_t)t.tv_sec << 32) ^ (uint64_t)t.tv_nsec ^ (uint64_t)getpid();
}

/* Kết quả của một lần chờ trả lời. */
enum wait_result {
    WAIT_DONE,     /* đã nhận RESPONSE đúng req_id */
    WAIT_RETRY,    /* hết giờ hoặc nhận khung không khớp -> gửi lại */
    WAIT_FATAL     /* lỗi kết nối/giao thức -> thoát chương trình */
};

/*
 * Chờ RESPONSE của yêu cầu @p req_id sau một lần gửi.
 *
 * Đầu vào:
 *   fd     : socket đã kết nối.
 *   req_id : mã yêu cầu vừa gửi.
 *   send_no: lần gửi thứ mấy (0 = lần đầu), chỉ để in thông báo.
 * Kết quả:
 *   WAIT_DONE / WAIT_RETRY / WAIT_FATAL (xem enum wait_result).
 */
static enum wait_result wait_reply(int fd, uint64_t req_id, unsigned send_no) {
    for (;;) {
        echo_frame r;
        int rc = echo_recv_frame(fd, &r, REPLY_TIMEOUT_MS);

        if (rc == ECHO_RECV_OK) {
            if (r.header.type == ECHO_TYPE_PING) {
                /* Server hỏi kết nối còn sống: trả PONG cùng seq/payload rồi chờ tiếp. */
                echo_header pong = {.type = ECHO_TYPE_PONG, .seq = r.header.seq, .req_id = 0,
                                    .length = r.header.length};
                echo_send_frame(fd, &pong, r.payload);
                echo_frame_free(&r);
                continue;
            }
            int done = 0;
            if (r.header.type == ECHO_TYPE_RESPONSE && r.header.req_id == req_id) {
                printf("Response (status=%u): ", r.header.app_type);
                if (r.header.length) fwrite(r.payload, 1, r.header.length, stdout);
                putchar('\n');
                done = 1;
            }
            /* Khung khác (vd RESPONSE muộn của yêu cầu trước) không phải thứ đang chờ:
             * bỏ qua và chuyển sang lần gửi kế tiếp. */
            echo_frame_free(&r);
            return done ? WAIT_DONE : WAIT_RETRY;
        }
        if (rc != ECHO_RECV_TIMEOUT) {
            fprintf(stderr, "connection/protocol error\n");
            return WAIT_FATAL;
        }
        fprintf(stderr, "timeout; retry %u/3\n", send_no + 1);
        return WAIT_RETRY;
    }
}

int main(int argc, char **argv) {
    const char *ip = argc > 1 ? argv[1] : "127.0.0.1";
    int port = argc > 2 ? atoi(argv[2]) : 9000;
    /* strtoul cơ số 0: nhận cả "257" lẫn "0x0101". */
    uint16_t app_type = argc > 3 ? (uint16_t)strtoul(argv[3], NULL, 0) : 1;

    int fd = connect_to(ip, port);
    if (fd < 0) {
        perror("connect");
        return 1;
    }
    printf("Connected to %s:%d; app type=%u; enter JSON (\"/quit\" to exit)\n", ip, port, app_type);

    char *line = NULL;   /* getline() tự cấp phát/mở rộng vùng nhớ này */
    size_t cap = 0;
    uint32_t seq = 1;    /* số thứ tự yêu cầu, tăng sau mỗi dòng */

    while (getline(&line, &cap, stdin) > 0) {
        size_t len = strlen(line);
        if (len && line[len - 1] == '\n') line[--len] = '\0';  /* bỏ ký tự xuống dòng */
        if (strcmp(line, "/quit") == 0) break;
        if (len > ECHO_MAX_PAYLOAD) {
            fprintf(stderr, "message too long\n");
            continue;
        }

        /* Một req_id cho mọi lần gửi lại của CÙNG một dòng, để server nhận ra là trùng. */
        uint64_t req_id = make_id();
        int done = 0;
        for (unsigned attempt = 0; attempt < MAX_SENDS && !done; ++attempt) {
            echo_header h = {
                .type = ECHO_TYPE_REQUEST,
                .app_type = app_type,
                .flags = attempt ? ECHO_FLAG_RETRANS : 0,  /* từ lần thứ 2 đánh dấu là gửi lại */
                .seq = seq,
                .req_id = req_id,
                .length = (uint32_t)len,
            };
            if (echo_send_frame(fd, &h, line) < 0) {
                perror("send");
                goto out;
            }
            enum wait_result w = wait_reply(fd, req_id, attempt);
            if (w == WAIT_FATAL) goto out;
            done = (w == WAIT_DONE);
        }
        if (!done) fprintf(stderr, "no response after retries\n");
        ++seq;
    }

out:
    free(line);
    close(fd);
    return 0;
}
