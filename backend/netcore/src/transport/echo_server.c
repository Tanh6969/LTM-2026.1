/*
 * echo_server.c - TCP echo server dùng khung 32 byte (echo_transport), mỗi client một luồng.
 *
 * Mục đích:
 *   Kiểm tra riêng tầng giao vận (đóng khung, CRC, req_id, ping/pong) mà KHÔNG cần
 *   server Go. Server chỉ trả lại nguyên payload nhận được (echo).
 *
 * Ý tưởng hoạt động:
 *   - main() tạo socket TCP, bind vào cổng (mặc định 9000), listen().
 *   - Mỗi lần accept() được một client, server tạo một pthread chạy handle_client()
 *     rồi quay lại chờ client tiếp theo (mô hình "thread per client").
 *   - handle_client() đọc từng khung bằng echo_recv_frame():
 *       + PING     -> trả PONG kèm cùng seq và payload.
 *       + PONG     -> bỏ qua (chỉ là trả lời cho PING của server).
 *       + REQUEST  -> trả RESPONSE cùng seq, req_id và payload.
 *       + loại khác -> coi là client sai giao thức, đóng kết nối.
 *   - Quá 5 giây không nhận được gì, server chủ động gửi PING để giữ/kiểm tra kết nối.
 *
 * Chống xử lý trùng (dedupe theo req_id):
 *   Khi mạng chập chờn (thử bằng lossy_proxy), client không nhận được RESPONSE sẽ gửi
 *   lại REQUEST với CÙNG req_id. Server lưu các RESPONSE gần đây vào bảng vòng
 *   cache[DEDUPE_SLOTS]; gặp lại req_id đã có thì gửi lại kết quả cũ thay vì xử lý lần
 *   hai. Mục quá DEDUPE_TTL giây bị xóa. Bảng dùng chung mọi luồng nên có mutex bảo vệ.
 *
 * Biên dịch (Linux/WSL, từ thư mục backend/netcore):
 *   make bin/echo_server
 * Chạy:
 *   ./bin/echo_server [port]
 * Ví dụ:
 *   ./bin/echo_server 9001
 *   ./bin/echo_client 127.0.0.1 9001
 */

#include "echo_transport.h"  /* echo_header, echo_frame, echo_send_frame(), echo_recv_frame(), echo_frame_free(), ECHO_TYPE_*, ECHO_RECV_*. */

#include <arpa/inet.h>    /* htonl(), htons() đổi số sang thứ tự byte mạng. */
#include <errno.h>        /* errno, EINTR để biết accept() bị tín hiệu ngắt. */
#include <netinet/in.h>   /* struct sockaddr_in, INADDR_ANY cho địa chỉ IPv4. */
#include <pthread.h>      /* pthread_create(), pthread_detach(), pthread_mutex_* cho luồng và khóa bảng dedupe. */
#include <signal.h>       /* signal(), SIGPIPE, SIG_IGN để ghi vào socket đã đóng không làm chết tiến trình. */
#include <stdint.h>       /* uint8_t, uint16_t, uint32_t, uint64_t có độ rộng cố định. */
#include <stdio.h>        /* printf(), perror() in thông báo và lỗi. */
#include <stdlib.h>       /* atoi(), malloc(), free(). */
#include <string.h>       /* memcpy(), memset() sao chép/xóa mục trong bảng dedupe. */
#include <sys/socket.h>   /* socket(), setsockopt(), bind(), listen(), accept(), shutdown(). */
#include <sys/time.h>     /* struct timeval cho tùy chọn SO_RCVTIMEO. */
#include <time.h>         /* time(), time_t để tính tuổi của mục trong bảng dedupe. */
#include <unistd.h>       /* close() đóng socket. */

#define DEFAULT_PORT    9000  /* Cổng nghe khi không truyền tham số. */
#define LISTEN_BACKLOG  128   /* Số kết nối tối đa xếp hàng chờ accept(). */
#define IDLE_TIMEOUT_MS 5000  /* Không nhận được gì sau ngần này mili giây thì gửi PING. */
#define DEDUPE_SLOTS    256   /* Số RESPONSE gần nhất được nhớ để chống xử lý trùng. */
#define DEDUPE_TTL      300   /* Thời gian giữ một mục trong bảng dedupe (giây). */

/*
 * Một mục trong bảng dedupe: RESPONSE đã gửi cho một req_id.
 */
typedef struct {
    uint64_t req_id;    /* Mã yêu cầu do client sinh; gửi lại thì vẫn giữ nguyên mã này. */
    uint32_t length;    /* Số byte của payload đã lưu. */
    uint8_t *payload;   /* Bản sao payload của RESPONSE (NULL nếu length = 0). */
    time_t saved_at;    /* Thời điểm lưu, để xóa mục quá DEDUPE_TTL. */
    int valid;          /* Khác 0 nếu mục đang dùng; 0 nếu slot trống. */
} cache_entry;

static cache_entry cache[DEDUPE_SLOTS];                         /* Bảng vòng các RESPONSE gần đây, dùng chung mọi luồng. */
static pthread_mutex_t cache_mutex = PTHREAD_MUTEX_INITIALIZER; /* Khóa bảo vệ cache và cache_cursor. */
static size_t cache_cursor;                                     /* Slot sẽ bị ghi đè tiếp theo (tăng dần, lấy modulo). */

/*
 * Đóng gói và gửi một khung tới client.
 *
 * Đầu vào:
 *   fd      : socket của client.
 *   type    : loại khung (ECHO_TYPE_RESPONSE, ECHO_TYPE_PING, ECHO_TYPE_PONG...).
 *   flags   : cờ khung (ECHO_FLAG_*), server luôn gửi 0.
 *   seq     : số thứ tự; khi trả lời thì lặp lại seq của khung nhận được.
 *   req_id  : mã yêu cầu; 0 với PING/PONG.
 *   payload : dữ liệu gửi kèm (có thể NULL nếu length = 0).
 *   length  : số byte của payload.
 * Kết quả:
 *   Giá trị trả về của echo_send_frame(): 0 nếu gửi đủ, âm nếu lỗi.
 */
static int send_echo(int fd, uint16_t type, uint8_t flags, uint32_t seq, uint64_t req_id,
                     const void *payload, uint32_t length) {
    echo_header h = {.type = type, .flags = flags, .seq = seq, .req_id = req_id, .length = length};
    return echo_send_frame(fd, &h, payload);  /* Hàm này tự điền magic, version và CRC. */
}

/*
 * Trả lời một khung REQUEST, có chống xử lý trùng theo req_id.
 *
 * Đầu vào:
 *   fd : socket của client.
 *   f  : khung REQUEST vừa nhận (payload vẫn thuộc về người gọi, hàm không giải phóng).
 * Kết quả:
 *   Gửi RESPONSE cho client: lấy từ bảng dedupe nếu req_id đã gặp, ngược lại echo
 *   payload và lưu lại vào bảng.
 *
 * Toàn bộ hàm chạy trong cache_mutex (kể cả lúc gửi) để hai luồng cùng nhận một
 * req_id không cùng lúc coi đó là yêu cầu mới.
 */
static void handle_request(int fd, const echo_frame *f) {
    int replayed = 0;  /* 1 nếu đã gửi lại RESPONSE cũ từ bảng. */

    pthread_mutex_lock(&cache_mutex);
    time_t now = time(NULL);

    /* Quét bảng một lần: vừa dọn mục hết hạn, vừa tìm req_id trùng. */
    for (size_t i = 0; i < DEDUPE_SLOTS; ++i) {
        cache_entry *e = &cache[i];
        if (e->valid && now - e->saved_at > DEDUPE_TTL) {
            free(e->payload);           /* Mục quá hạn: trả bộ nhớ và đánh dấu slot trống. */
            memset(e, 0, sizeof(*e));
        }
        if (e->valid && e->req_id == f->header.req_id) {
            /* Client gửi lại yêu cầu đã xử lý: trả đúng kết quả cũ, không xử lý lần hai. */
            send_echo(fd, ECHO_TYPE_RESPONSE, 0, f->header.seq, e->req_id, e->payload, e->length);
            replayed = 1;
            break;
        }
    }

    if (!replayed) {
        /* Yêu cầu mới: ghi đè slot cũ nhất trong bảng vòng. */
        cache_entry *e = &cache[cache_cursor++ % DEDUPE_SLOTS];
        free(e->payload);
        memset(e, 0, sizeof(*e));

        e->payload = f->header.length ? malloc(f->header.length) : NULL;
        /* Hết bộ nhớ thì chỉ bỏ qua việc lưu; client vẫn nhận được RESPONSE bên dưới. */
        if (!f->header.length || e->payload) {
            if (f->header.length) memcpy(e->payload, f->payload, f->header.length);
            e->req_id = f->header.req_id;
            e->length = f->header.length;
            e->saved_at = now;
            e->valid = 1;
        }
        /* Echo: RESPONSE mang lại nguyên payload, cùng seq và req_id của REQUEST. */
        send_echo(fd, ECHO_TYPE_RESPONSE, 0, f->header.seq, f->header.req_id, f->payload, f->header.length);
    }
    pthread_mutex_unlock(&cache_mutex);
}

/*
 * Hàm chạy trong luồng riêng của một client: đọc khung và trả lời cho tới khi ngắt kết nối.
 *
 * Đầu vào:
 *   arg : con trỏ tới int chứa socket client (cấp phát bằng malloc trong main(),
 *         hàm này chịu trách nhiệm free).
 * Kết quả:
 *   Luôn trả NULL. Trước khi kết thúc, đóng socket của client.
 */
static void *handle_client(void *arg) {
    int fd = *(int *)arg;
    free(arg);  /* Đã lấy xong fd; giải phóng ngay để không rò bộ nhớ. */

    /* Đặt thời gian chờ ở mức socket làm lớp bảo vệ thêm: recv() không bị treo mãi. */
    struct timeval tv = {.tv_sec = 5, .tv_usec = 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    for (;;) {
        echo_frame f;
        int rc = echo_recv_frame(fd, &f, IDLE_TIMEOUT_MS);

        if (rc == ECHO_RECV_EOF) break;  /* Client đóng kết nối gọn gàng. */
        if (rc == ECHO_RECV_TIMEOUT) {
            /* Client im lặng quá lâu: gửi PING để kiểm tra kết nối còn sống không. */
            (void)send_echo(fd, ECHO_TYPE_PING, 0, 0, 0, NULL, 0);
            continue;
        }
        if (rc < 0) break;  /* Lỗi socket, sai header hoặc sai CRC: không đọc tiếp được, đóng. */

        switch (f.header.type) {
        case ECHO_TYPE_PING:
            /* Trả PONG với cùng seq và payload để client đo được thời gian khứ hồi. */
            send_echo(fd, ECHO_TYPE_PONG, 0, f.header.seq, 0, f.payload, f.header.length);
            break;
        case ECHO_TYPE_PONG:
            break;  /* Client trả lời PING của server: kết nối còn sống, không cần làm gì. */
        case ECHO_TYPE_REQUEST:
            handle_request(fd, &f);
            break;
        default:
            /* Loại khung server không chờ đợi: coi là sai giao thức, đóng kết nối. */
            echo_frame_free(&f);
            goto disconnect;
        }
        echo_frame_free(&f);
    }

disconnect:
    shutdown(fd, SHUT_RDWR);  /* Báo cho client biết hai chiều đều đã đóng. */
    close(fd);
    return NULL;
}

/*
 * Tạo socket TCP nghe trên mọi địa chỉ IPv4 của máy tại cổng @p port.
 *
 * Đầu vào:
 *   port : cổng cần nghe.
 * Kết quả:
 *   Socket đang ở trạng thái listen; -1 nếu lỗi (đã in lỗi bằng perror).
 */
static int create_listener(int port) {
    int listener = socket(AF_INET, SOCK_STREAM, 0);  /* IPv4 + TCP. */
    if (listener < 0) {
        perror("socket");
        return -1;
    }

    /* Cho phép chạy lại server ngay trên cổng cũ, không phải chờ hết TIME_WAIT. */
    int one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),   /* Nhận kết nối tới mọi card mạng của máy. */
        .sin_port = htons((uint16_t)port),      /* Cổng phải ở thứ tự byte mạng. */
    };
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(listener, LISTEN_BACKLOG) < 0) {
        perror("bind/listen");
        close(listener);
        return -1;
    }
    return listener;
}

/*
 * Điểm vào: mở cổng nghe rồi lặp vô hạn, mỗi client được phục vụ bởi một luồng riêng.
 *
 * Tham số dòng lệnh:
 *   argv[1] : cổng nghe (không bắt buộc, mặc định DEFAULT_PORT).
 * Kết quả:
 *   1 nếu không mở được cổng; bình thường vòng lặp không bao giờ kết thúc.
 */
int main(int argc, char **argv) {
    int port = argc > 1 ? atoi(argv[1]) : DEFAULT_PORT;

    /* Client ngắt giữa chừng mà server vẫn gửi thì send() trả lỗi, thay vì SIGPIPE giết cả server. */
    signal(SIGPIPE, SIG_IGN);

    int listener = create_listener(port);
    if (listener < 0) return 1;
    printf("Echo transport listening on %d (pthread per client)\n", port);

    for (;;) {
        int fd = accept(listener, NULL, NULL);  /* Chờ tới khi có client kết nối. */
        if (fd < 0) {
            if (errno == EINTR) continue;  /* Bị tín hiệu ngắt, không phải lỗi thật: chờ tiếp. */
            perror("accept");
            continue;
        }

        /* Truyền fd cho luồng qua vùng nhớ riêng: biến cục bộ sẽ bị ghi đè ở vòng lặp sau. */
        int *arg = malloc(sizeof(*arg));
        if (!arg) {
            close(fd);
            continue;
        }
        *arg = fd;

        pthread_t tid;
        if (pthread_create(&tid, NULL, handle_client, arg) != 0) {
            close(fd);
            free(arg);
            continue;
        }
        pthread_detach(tid);  /* Luồng tự giải phóng tài nguyên khi kết thúc, main không cần join. */
    }
}
