/*
 * mail_server.c - Tiến trình gửi email: nhận thư từ Go, gửi đi bằng SMTP.
 *
 * Vị trí trong hệ thống:
 *
 *   Go server ──khung bridge 24 byte, 127.0.0.1:9200──> [ mail_server ] ──SMTP/TLS──> smtp.gmail.com:587
 *
 * Ngược với gateway: ở đây Go là client, C là server. Dùng lại đúng định dạng khung của
 * bridge.h nên không phải định nghĩa thêm giao thức nào.
 *
 * Một lần trao đổi:
 *   Go -> C : REQUEST  type = MAIL_SEND (0x0901), req_id = email_id
 *             payload  = "<địa chỉ người nhận>\n" + thư hoàn chỉnh (không có dòng From:)
 *   C -> Go : RESPONSE cùng type, req_id; payload là mô tả lỗi (rỗng nếu thành công)
 *             status   = 0   đã giao cho SMTP server
 *                        503 lỗi tạm thời, nên thử lại
 *                        400 thư bị từ chối hẳn, đừng thử lại
 *
 * Hàng đợi và việc thử lại nằm ở Go (bảng EmailOutbox), nên tiến trình này không giữ trạng
 * thái: tắt đi bật lại lúc nào cũng được. Thư được gửi lần lượt, mỗi thư một kết nối SMTP.
 *
 * Chỉ lắng nghe trên 127.0.0.1: ai nối được vào cổng này đều gửi được thư bằng tài khoản
 * của mình, nên không được mở ra mạng ngoài.
 *
 * Biên dịch (Linux/WSL, cần libssl-dev): make bin/mail_server
 * Chạy: ./bin/mail_server [cổng=9200] [file cấu hình=mail.env]
 */
#define _POSIX_C_SOURCE 200809L  /* bật setenv(), strdup() trong chuẩn POSIX. */

#include "bridge.h"  /* bridge_recv_frame(), bridge_send_frame(). */
#include "log.h"     /* log_init_from_env(), log_write(). */
#include "smtp.h"    /* smtp_send(). */

#include <arpa/inet.h>    /* htons(), htonl(). */
#include <netinet/in.h>   /* struct sockaddr_in, INADDR_LOOPBACK. */
#include <signal.h>       /* signal(SIGPIPE, SIG_IGN). */
#include <stdio.h>        /* fopen(), fgets(), snprintf(). */
#include <stdlib.h>       /* getenv(), setenv(), atoi(). */
#include <string.h>       /* strchr(), strcspn(), memchr(). */
#include <strings.h>      /* strcasecmp(). */
#include <sys/socket.h>   /* socket(), bind(), listen(), accept(). */
#include <sys/time.h>     /* struct timeval. */
#include <unistd.h>       /* close(). */

#define MSG_MAIL_SEND 0x0901   /* khớp với bridge.MsgMailSend phía Go */

/* ========================================================================= */
/* Cấu hình                                                                   */
/* ========================================================================= */

/* Đọc file dạng KEY=VALUE vào biến môi trường. Biến đã đặt sẵn khi chạy lệnh được ưu tiên. */
static void load_env_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;   /* không có file: dùng biến môi trường */
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';   /* file sửa trên Windows có "\r\n" */
        char *eq = strchr(line, '=');
        if (line[0] == '#' || !eq) continue;
        *eq = '\0';
        setenv(line, eq + 1, 0);
    }
    fclose(f);
}

/* Chép biến môi trường vào mảng cố định. 0 = được, -1 = quá dài. */
static int env_copy(char *out, size_t n, const char *name, const char *fallback) {
    const char *v = getenv(name);
    if (!v || !*v) v = fallback;
    if ((size_t)snprintf(out, n, "%s", v) < n) return 0;
    fprintf(stderr, "%s qua dai\n", name);
    return -1;
}

/* Trả 0 nếu cấu hình dùng được; -1 nếu thiếu/sai (đã in lý do). */
static int load_config(smtp_config *cfg) {
    char mode[16];
    memset(cfg, 0, sizeof *cfg);
    if (env_copy(cfg->host, sizeof cfg->host, "SMTP_HOST", "") < 0 ||
        env_copy(cfg->user, sizeof cfg->user, "SMTP_USER", "") < 0 ||
        env_copy(cfg->pass, sizeof cfg->pass, "SMTP_PASS", "") < 0 ||
        env_copy(cfg->from, sizeof cfg->from, "SMTP_FROM", cfg->user) < 0 ||
        env_copy(cfg->ca_file, sizeof cfg->ca_file, "SMTP_CA_FILE", "") < 0 ||
        env_copy(mode, sizeof mode, "SMTP_TLS", "starttls") < 0) return -1;

    if (!strcasecmp(mode, "starttls"))  cfg->tls = SMTP_TLS_STARTTLS;
    else if (!strcasecmp(mode, "ssl"))  cfg->tls = SMTP_TLS_IMPLICIT;
    else if (!strcasecmp(mode, "none")) cfg->tls = SMTP_TLS_NONE;
    else { fprintf(stderr, "SMTP_TLS phai la starttls, ssl hoac none\n"); return -1; }
    if (env_copy(cfg->port, sizeof cfg->port, "SMTP_PORT",
                 cfg->tls == SMTP_TLS_IMPLICIT ? "465" : "587") < 0) return -1;

    if (!cfg->host[0]) { fprintf(stderr, "Thieu SMTP_HOST (xem mail.env.example)\n"); return -1; }
    if (!smtp_address_ok(cfg->from)) { fprintf(stderr, "SMTP_FROM / SMTP_USER phai la dia chi email\n"); return -1; }
    if (cfg->user[0] && !cfg->pass[0]) { fprintf(stderr, "Thieu SMTP_PASS\n"); return -1; }
    if (cfg->user[0] && cfg->tls == SMTP_TLS_NONE) {
        fprintf(stderr, "Khong gui mat khau qua ket noi khong ma hoa: bo SMTP_USER hoac doi SMTP_TLS\n");
        return -1;
    }
    return 0;
}

/* ========================================================================= */
/* Xử lý yêu cầu                                                              */
/* ========================================================================= */

/* Gửi một thư theo khung f, trả lời kết quả cho Go. 0 = kết nối với Go vẫn tốt, -1 = hỏng. */
static int handle_mail(int fd, const smtp_config *cfg, bridge_frame *f) {
    bridge_header h = {.kind = BRIDGE_RESPONSE, .type = f->hdr.type, .req_id = f->hdr.req_id};
    unsigned id = (unsigned)f->hdr.req_id;
    char err[400] = "";
    char *nl = f->payload ? memchr(f->payload, '\n', f->hdr.length) : NULL;

    if (f->hdr.kind != BRIDGE_REQUEST || f->hdr.type != MSG_MAIL_SEND || !nl) {
        snprintf(err, sizeof err, "yeu cau khong hop le");
        h.status = BRIDGE_ERR_BAD_REQUEST;
    } else {
        *nl = '\0';   /* tách dòng đầu (người nhận) khỏi phần thư phía sau */
        const char *msg = nl + 1;
        size_t len = f->hdr.length - (size_t)(msg - f->payload);
        switch (smtp_send(cfg, f->payload, msg, len, err, sizeof err)) {
        case SMTP_OK:   h.status = BRIDGE_OK; break;
        case SMTP_PERM: h.status = BRIDGE_ERR_BAD_REQUEST; break;
        default:        h.status = BRIDGE_ERR_UNAVAILABLE; break;
        }
        /* Không ghi địa chỉ khách vào log; tra theo email_id trong bảng EmailOutbox. */
        if (h.status == BRIDGE_OK) log_write(LOG_INFO, 0, "SENT email=%u %zuB qua %s", id, len, cfg->host);
        else log_write(LOG_WARN, 0, "FAIL email=%u status=%u %s", id, h.status, err);
    }
    return bridge_send_frame(fd, &h, err, strlen(err));
}

/* socket -> bind (chỉ 127.0.0.1) -> listen. Trả fd hoặc -1. */
static int listen_local(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return -1; }
    int one = 1;   /* cho phép chạy lại ngay sau khi tắt, không phải chờ TIME_WAIT */
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0 || listen(fd, 8) < 0) {
        perror("bind/listen");
        close(fd);
        return -1;
    }
    return fd;
}

int main(int argc, char **argv) {
    int port = argc > 1 ? atoi(argv[1]) : 9200;
    smtp_config cfg;
    if (port < 1 || port > 65535) {
        fprintf(stderr, "Cach dung: %s [cong=9200] [file cau hinh=mail.env]\n", argv[0]);
        return 1;
    }
    load_env_file(argc > 2 ? argv[2] : "mail.env");
    if (load_config(&cfg) < 0) return 1;

    setenv("LOG_FILE", "logs/mail.log", 0);
    log_init_from_env();
    signal(SIGPIPE, SIG_IGN);   /* SSL_write() không có MSG_NOSIGNAL: server đóng thì nhận lỗi, không bị kill */

    int lfd = listen_local(port);
    if (lfd < 0) return 1;
    static const char *const MODE[] = {"none", "starttls", "ssl"};
    log_write(LOG_INFO, 0, "START mail_server 127.0.0.1:%d -> %s:%s tls=%s", port, cfg.host, cfg.port, MODE[cfg.tls]);

    for (;;) {
        int fd = accept(lfd, NULL, NULL);
        if (fd < 0) { perror("accept"); sleep(1); continue; }
        /* Xử lý tuần tự nên một kết nối im lặng không được giữ chỗ quá lâu. */
        struct timeval tv = {.tv_sec = 10};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        bridge_frame f;
        while (bridge_recv_frame(fd, &f) == 0) {
            int rc = handle_mail(fd, &cfg, &f);
            bridge_frame_free(&f);
            if (rc < 0) break;
        }
        close(fd);
    }
}
