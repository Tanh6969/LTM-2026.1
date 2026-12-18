/*
 * bridge_cli.c - Client console để thử đường nội bộ netcore <-> Go (không qua gateway).
 *
 * Chức năng: kết nối thẳng tới server Go (cổng bridge 9100), gửi yêu cầu nghiệp vụ bằng
 * khung 24 byte theo docs/BRIDGE-PROTOCOL.md và in phản hồi. Đóng vai "gateway" cho một
 * client duy nhất (conn_id = 1), dùng để kiểm tra Go + usecase + DB hoạt động độc lập.
 *
 * Luồng hoạt động:
 *   connect() -> gửi CONN_OPEN -> lặp: đọc lệnh -> gửi REQUEST -> đợi RESPONSE -> in ra
 *             -> gửi CONN_CLOSE -> close()
 *
 * Biên dịch: make            (từ thư mục netcore)
 * Chạy     : ./bin/bridge_cli [-q] [ip] [port]   (mặc định 127.0.0.1 9100)
 *            -q : không in lời nhắc/nhắc lệnh, tiện cho chạy bằng kịch bản (pipe)
 * Lệnh     : gõ "help" khi đang chạy
 */

#include <stdio.h>        /* printf(), fgets(), snprintf(), fflush(). */
#include <stdlib.h>       /* atoi(), strtol(), strtoul(). */
#include <string.h>       /* strcmp(), strncmp(), strlen(), strcspn(), memset(). */
#include <unistd.h>       /* close(), usleep() tạo độ trễ khi gửi từng byte. */
#include <time.h>         /* clock_gettime() đo độ trễ phản hồi. */
#include <ctype.h>        /* isspace() khi tách lệnh thành từ. */
#include <sys/types.h>    /* ssize_t. */
#include <sys/socket.h>   /* send() gửi byte lẻ (lệnh slow, badframe). */

#include "bridge.h"       /* bridge_connect(), bridge_send_frame(), bridge_recv_frame(), MSG_*, BRIDGE_*. */

#define DEFAULT_ADDR "127.0.0.1"
#define DEFAULT_PORT 9100
#define LINE_SIZE    4096   /* độ dài tối đa một dòng lệnh */
#define MAX_ARGS     16     /* số từ tối đa trong một lệnh */
#define JSON_SIZE    8192   /* đủ cho 4 trường x 1024 byte đã escape + khung JSON */

static int      g_fd       = -1;    /* socket tới Go */
static uint32_t g_conn_id  = 1;     /* một client duy nhất nên chọn conn_id cố định */
static uint64_t g_next_req = 1;     /* số yêu cầu tăng dần, để ghép REQUEST với RESPONSE */
static int      g_quiet    = 0;     /* 1 = chế độ -q */

/*
 * now_ms
 * Ý nghĩa : Lấy thời gian hiện tại theo mili-giây (đồng hồ đơn điệu, không bị lùi khi chỉnh giờ).
 */
static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/*
 * json_escape
 * Ý nghĩa : Chuyển chuỗi thành dạng an toàn để nhúng vào JSON (thêm \ trước dấu " và \, mã hóa ký tự điều khiển).
 *           Nếu không làm bước này, mật khẩu có dấu " sẽ làm hỏng JSON.
 * Đầu vào : in - chuỗi gốc; cap - kích thước bộ đệm out
 * Đầu ra  : [OUT] out - chuỗi đã escape, luôn kết thúc bằng '\0'
 */
static void json_escape(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (; *in && o + 7 < cap; in++) {   /* chừa 7 byte: đủ cho "\u00XX" + '\0' */
        unsigned char c = (unsigned char)*in;
        if (c == '"' || c == '\\') {
            out[o++] = '\\';
            out[o++] = (char)c;
        } else if (c < 0x20) {
            o += (size_t)snprintf(out + o, cap - o, "\\u%04x", c);
        } else {
            out[o++] = (char)c;
        }
    }
    out[o] = '\0';
}

/*
 * send_request
 * Ý nghĩa : Gửi một REQUEST lên Go, trả về req_id để đợi phản hồi tương ứng.
 * Đầu vào : type - loại thông điệp; json - payload (NULL = rỗng)
 * Đầu ra  : req_id (>= 1), hoặc 0 nếu gửi lỗi.
 */
static uint64_t send_request(uint16_t type, const char *json) {
    bridge_header h;
    memset(&h, 0, sizeof(h));
    h.kind    = BRIDGE_REQUEST;
    h.type    = type;
    h.conn_id = g_conn_id;
    h.req_id  = g_next_req++;

    size_t len = json ? strlen(json) : 0;
    if (bridge_send_frame(g_fd, &h, json, len) < 0) return 0;
    return h.req_id;
}

/*
 * print_frame
 * Ý nghĩa : In một khung nhận được theo định dạng dễ đọc (dòng đầu là tóm tắt, dòng sau là payload).
 * Đầu vào : f - khung; elapsed_ms - độ trễ để in kèm (-1 = không in)
 */
static void print_frame(const bridge_frame *f, long elapsed_ms) {
    const bridge_header *h = &f->hdr;
    printf("<< %s %s", bridge_kind_name(h->kind), bridge_type_name(h->type));
    if (h->kind == BRIDGE_RESPONSE) printf(" status=%u", h->status);
    if (h->req_id) printf(" req=%llu", (unsigned long long)h->req_id);
    if (h->kind == BRIDGE_PUSH || h->kind == BRIDGE_KICK) printf(" conn=%u", h->conn_id);
    if (elapsed_ms >= 0) printf(" (%ldms)", elapsed_ms);
    printf("\n");
    if (f->payload) printf("%s\n", f->payload);
    fflush(stdout);
}

/*
 * await_response
 * Ý nghĩa : Đọc khung cho đến khi gặp RESPONSE có req_id đúng như đã gửi.
 *           Các tin PUSH đến giữa chừng được in ra luôn (không làm mất tin đẩy).
 * Đầu vào : req_id - số yêu cầu đang đợi; started - thời điểm bắt đầu (ms) để đo độ trễ
 * Đầu ra  : status của RESPONSE (>= 0); -1 nếu mất kết nối hoặc lỗi.
 */
static int await_response(uint64_t req_id, long started) {
    for (;;) {
        bridge_frame f;
        int rc = bridge_recv_frame(g_fd, &f);
        if (rc == 1) {
            printf("!! server da dong ket noi\n");
            return -1;
        }
        if (rc < 0) return -1;

        if (f.hdr.kind == BRIDGE_RESPONSE && f.hdr.req_id == req_id) {
            int status = f.hdr.status;
            print_frame(&f, now_ms() - started);
            bridge_frame_free(&f);
            return status;
        }
        print_frame(&f, -1);          /* PUSH hoặc khung không ghép được */
        bridge_frame_free(&f);
    }
}

/*
 * do_request
 * Ý nghĩa : Gửi REQUEST rồi đợi RESPONSE. Hàm dùng chung cho mọi lệnh nghiệp vụ.
 * Đầu ra  : status của phản hồi, hoặc -1 nếu lỗi kết nối.
 */
static int do_request(uint16_t type, const char *json) {
    long started = now_ms();
    uint64_t id = send_request(type, json);
    if (id == 0) return -1;
    return await_response(id, started);
}

/*
 * do_slow_request
 * Ý nghĩa : Gửi REQUEST nhưng chia nhỏ thành TỪNG BYTE, cách nhau vài mili-giây.
 *           Dùng để chứng minh bên nhận ghép đúng khung dù TCP chia nhỏ dữ liệu (bài học "framing").
 * Đầu vào : type, json
 * Đầu ra  : status của phản hồi, hoặc -1 nếu lỗi.
 */
static int do_slow_request(uint16_t type, const char *json) {
    bridge_header h;
    memset(&h, 0, sizeof(h));
    h.kind    = BRIDGE_REQUEST;
    h.type    = type;
    h.conn_id = g_conn_id;
    h.req_id  = g_next_req++;
    h.length  = (uint32_t)strlen(json);

    uint8_t hdr[BRIDGE_HEADER_SIZE];
    bridge_encode_header(&h, hdr);

    long started = now_ms();
    for (size_t i = 0; i < sizeof(hdr); i++) {
        if (send(g_fd, hdr + i, 1, 0) != 1) return -1;
        usleep(3000);   /* 3 ms giữa hai byte: bên nhận chắc chắn nhận thành nhiều lần recv() */
    }
    for (size_t i = 0; i < h.length; i++) {
        if (send(g_fd, json + i, 1, 0) != 1) return -1;
        usleep(3000);
    }
    return await_response(h.req_id, started);
}

/*
 * wait_pushes
 * Ý nghĩa : Lắng nghe tin PUSH từ server trong "seconds" giây (vd thông báo trễ chuyến bay).
 *           Dùng poll() có thời hạn để không bị kẹt mãi trong recv() nếu không có tin nào.
 */
static void wait_pushes(int seconds) {
    long deadline = now_ms() + (long)seconds * 1000;
    for (;;) {
        long left = deadline - now_ms();
        if (left <= 0) break;
        int rc = bridge_wait_readable(g_fd, (int)left);
        if (rc <= 0) break;

        bridge_frame f;
        rc = bridge_recv_frame(g_fd, &f);
        if (rc != 0) {
            printf("!! server da dong ket noi\n");
            return;
        }
        print_frame(&f, -1);
        bridge_frame_free(&f);
    }
    printf("-- het thoi gian cho\n");
}

/*
 * tokenize
 * Ý nghĩa : Tách dòng lệnh thành các từ theo khoảng trắng; cụm trong dấu " " được coi là một từ
 *           (để nhập tên thành phố có dấu cách, vd "Ho Chi Minh"). Sửa trực tiếp trên line
 *           (thay dấu cách bằng '\0'), argv[] trỏ vào bên trong line.
 * Đầu ra  : [OUT] argv - các từ; trả về số từ tách được (tối đa max)
 */
static int tokenize(char *line, char *argv[], int max) {
    int n = 0;
    char *p = line;
    while (*p && n < max) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        if (*p == '"') {
            argv[n++] = ++p;
            while (*p && *p != '"') p++;
        } else {
            argv[n++] = p;
            while (*p && !isspace((unsigned char)*p)) p++;
        }
        if (*p) *p++ = '\0';
    }
    return n;
}

/* In danh sách lệnh. */
static void print_help(void) {
    printf(
        "Lenh:\n"
        "  health                           kiem tra server Go\n"
        "  register HO TEN EMAIL MATKHAU    dang ky tai khoan khach hang\n"
        "  login EMAIL MATKHAU              dang nhap (ket noi nay duoc gan danh tinh)\n"
        "  token TOKEN                      gan danh tinh bang token da co\n"
        "  logout                           dang xuat\n"
        "  search DI DEN YYYY-MM-DD         tim chuyen bay (ten co dau cach thi dat trong \"...\")\n"
        "  flight ID                        chi tiet chuyen bay\n"
        "  list [TRANG] [SO_LUONG]          danh sach chuyen bay\n"
        "  raw HEXTYPE JSON                 gui thong diep tuy y, vd: raw 0x0201 {\"departureCity\":\"...\"}\n"
        "  slow HEXTYPE JSON                nhu raw nhung gui tung byte co tre (thu ghep khung)\n"
        "  ping                             kiem tra duong noi con song\n"
        "  wait GIAY                        doi tin PUSH tu server\n"
        "  badframe                         gui rac de xem server dong ket noi\n"
        "  quit\n");
}

/*
 * run_command
 * Ý nghĩa : Thực thi một dòng lệnh người dùng nhập: dựng JSON tương ứng rồi gửi REQUEST.
 * Đầu ra  : 0 để tiếp tục, 1 để thoát chương trình.
 */
static int run_command(char *line) {
    char json[JSON_SIZE];
    char a[LINE_SIZE / 4], b[LINE_SIZE / 4], c[LINE_SIZE / 4], d[LINE_SIZE / 4];

    /* "raw" và "slow" lấy nguyên phần còn lại của dòng làm JSON nên xử lý trước khi tách từ */
    if (strncmp(line, "raw ", 4) == 0 || strncmp(line, "slow ", 5) == 0) {
        int slow = line[0] == 's';
        char *rest = line + (slow ? 5 : 4);
        char *end;
        unsigned long type = strtoul(rest, &end, 0);   /* cơ số 0: nhận cả "0x0201" lẫn "513" */
        while (*end && isspace((unsigned char)*end)) end++;
        if (end == rest || *end == '\0') {
            printf("dung: %s HEXTYPE JSON\n", slow ? "slow" : "raw");
            return 0;
        }
        if (slow) do_slow_request((uint16_t)type, end);
        else      do_request((uint16_t)type, end);
        return 0;
    }

    char *argv[MAX_ARGS];
    int argc = tokenize(line, argv, MAX_ARGS);
    if (argc == 0) return 0;
    const char *cmd = argv[0];

    if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) return 1;

    if (strcmp(cmd, "help") == 0) {
        print_help();
    } else if (strcmp(cmd, "health") == 0) {
        do_request(MSG_SYS_HEALTH, "{}");
    } else if (strcmp(cmd, "register") == 0 && argc == 5) {
        json_escape(argv[1], a, sizeof(a));
        json_escape(argv[2], b, sizeof(b));
        json_escape(argv[3], c, sizeof(c));
        json_escape(argv[4], d, sizeof(d));
        snprintf(json, sizeof(json),
                 "{\"first_name\":\"%s\",\"last_name\":\"%s\",\"email\":\"%s\",\"password\":\"%s\"}", a, b, c, d);
        do_request(MSG_AUTH_REGISTER, json);
    } else if (strcmp(cmd, "login") == 0 && argc == 3) {
        json_escape(argv[1], a, sizeof(a));
        json_escape(argv[2], b, sizeof(b));
        snprintf(json, sizeof(json), "{\"email\":\"%s\",\"password\":\"%s\"}", a, b);
        do_request(MSG_AUTH_LOGIN, json);
    } else if (strcmp(cmd, "token") == 0 && argc == 2) {
        json_escape(argv[1], a, sizeof(a));
        snprintf(json, sizeof(json), "{\"token\":\"%s\"}", a);
        do_request(MSG_AUTH_TOKEN, json);
    } else if (strcmp(cmd, "logout") == 0) {
        do_request(MSG_AUTH_LOGOUT, "{}");
    } else if (strcmp(cmd, "search") == 0 && argc == 4) {
        json_escape(argv[1], a, sizeof(a));
        json_escape(argv[2], b, sizeof(b));
        json_escape(argv[3], c, sizeof(c));
        snprintf(json, sizeof(json),
                 "{\"departureCity\":\"%s\",\"arrivalCity\":\"%s\",\"flightDate\":\"%s\"}", a, b, c);
        do_request(MSG_FLIGHT_SEARCH, json);
    } else if (strcmp(cmd, "flight") == 0 && argc == 2) {
        snprintf(json, sizeof(json), "{\"flightId\":%ld}", strtol(argv[1], NULL, 10));
        do_request(MSG_FLIGHT_GET, json);
    } else if (strcmp(cmd, "list") == 0) {
        long page  = argc > 1 ? strtol(argv[1], NULL, 10) : 1;
        long limit = argc > 2 ? strtol(argv[2], NULL, 10) : 10;
        snprintf(json, sizeof(json), "{\"page\":%ld,\"limit\":%ld}", page, limit);
        do_request(MSG_FLIGHT_LIST, json);
    } else if (strcmp(cmd, "ping") == 0) {
        /* PING không cần conn_id; Go trả PONG giữ nguyên payload "hi". */
        bridge_header h;
        memset(&h, 0, sizeof(h));
        h.kind   = BRIDGE_PING;
        h.req_id = g_next_req++;
        long started = now_ms();
        bridge_send_frame(g_fd, &h, "hi", 2);
        bridge_frame f;
        if (bridge_recv_frame(g_fd, &f) == 0) {
            print_frame(&f, now_ms() - started);
            bridge_frame_free(&f);
        }
    } else if (strcmp(cmd, "wait") == 0 && argc == 2) {
        wait_pushes((int)strtol(argv[1], NULL, 10));
    } else if (strcmp(cmd, "badframe") == 0) {
        char junk[BRIDGE_HEADER_SIZE];
        memset(junk, 'X', sizeof(junk));   /* không có magic 0x4C54 nên server từ chối và đóng kết nối */
        send(g_fd, junk, sizeof(junk), 0);
        printf(">> da gui %d byte rac; server se dong ket noi\n", BRIDGE_HEADER_SIZE);
    } else {
        printf("lenh khong hop le hoac thieu tham so. Go \"help\".\n");
    }
    return 0;
}

/*
 * Điểm vào: đọc tham số, kết nối Go, rồi vòng lặp đọc lệnh từ stdin.
 * Tham số: [-q] [ip] [port] (thứ tự ip trước port; -q đặt ở đâu cũng được).
 */
int main(int argc, char *argv[]) {
    const char *ip = DEFAULT_ADDR;
    int port       = DEFAULT_PORT;
    int positional = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-q") == 0) g_quiet = 1;
        else if (positional == 0) { ip = argv[i]; positional++; }
        else                      { port = atoi(argv[i]); positional++; }
    }

    /* Bước 1-3: kết nối tới server Go (socket + địa chỉ + connect, trong bridge_connect) */
    g_fd = bridge_connect(ip, port);
    if (g_fd == -1) return 1;
    if (!g_quiet) printf("Da ket noi toi %s:%d (conn_id=%u). Go \"help\" de xem lenh.\n", ip, port, g_conn_id);

    /* Báo cho Go biết có một client mới (Go tạo phiên cho conn_id này) */
    bridge_header open_h;
    memset(&open_h, 0, sizeof(open_h));
    open_h.kind    = BRIDGE_CONN_OPEN;
    open_h.conn_id = g_conn_id;
    const char *open_json = "{\"remote\":\"127.0.0.1:0\",\"transport\":\"cli\"}";
    if (bridge_send_frame(g_fd, &open_h, open_json, strlen(open_json)) < 0) return 1;

    /* Bước 4: vòng lặp nhập lệnh */
    char line[LINE_SIZE];
    for (;;) {
        if (!g_quiet) {
            printf("> ");
            fflush(stdout);
        }
        if (fgets(line, sizeof(line), stdin) == NULL) break;       /* EOF (Ctrl+D hoặc hết kịch bản) */
        line[strcspn(line, "\r\n")] = '\0';                        /* bỏ ký tự xuống dòng ở cuối */
        if (run_command(line)) break;
    }

    /* Bước 5: báo đóng kết nối rồi đóng socket */
    bridge_header close_h;
    memset(&close_h, 0, sizeof(close_h));
    close_h.kind    = BRIDGE_CONN_CLOSE;
    close_h.conn_id = g_conn_id;
    bridge_send_frame(g_fd, &close_h, NULL, 0);
    close(g_fd);
    return 0;
}
