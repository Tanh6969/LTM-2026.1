/*
 * smtp.c - Cài đặt SMTP client. Trình tự lệnh và ý nghĩa mã trả lời: xem smtp.h.
 *
 * Ba điểm cần chú ý khi đọc file này:
 *   1. TCP là dòng byte: một dòng trả lời của server có thể đến thành nhiều mẩu, hoặc nhiều
 *      dòng đến cùng lúc. read_line() gom byte vào bộ đệm rồi mới cắt ra từng dòng.
 *   2. Sau STARTTLS, cùng một socket nhưng byte đi qua OpenSSL. io_write()/io_read() che
 *      khác biệt đó nên phần nói chuyện SMTP phía trên không phải viết hai lần.
 *   3. Dòng chỉ có "." kết thúc thư. Nội dung thư có dòng bắt đầu bằng "." thì phải gửi
 *      thành ".." (dot stuffing), nếu không thư sẽ bị cắt ngang tại đó.
 */
#define _POSIX_C_SOURCE 200809L  /* bật getaddrinfo(), struct timeval trong chuẩn POSIX. */

#include "smtp.h"

#include <errno.h>        /* errno, EINTR. */
#include <netdb.h>        /* getaddrinfo() đổi "smtp.gmail.com" thành địa chỉ IP. */
#include <stdarg.h>       /* va_list cho hàm báo lỗi kiểu printf. */
#include <stdio.h>        /* snprintf(), vsnprintf(). */
#include <stdlib.h>       /* strtol(). */
#include <string.h>       /* memchr(), memmove(), strlen(). */
#include <sys/socket.h>   /* socket(), connect(), send(), recv(), setsockopt(). */
#include <sys/time.h>     /* struct timeval cho SO_RCVTIMEO. */
#include <unistd.h>       /* close(). */

#include <openssl/err.h>      /* ERR_get_error(), ERR_error_string_n(). */
#include <openssl/evp.h>      /* EVP_EncodeBlock() mã hóa base64 cho AUTH PLAIN. */
#include <openssl/ssl.h>      /* SSL_CTX, SSL_connect(), SSL_read(), SSL_write(). */
#include <openssl/x509v3.h>   /* kiểm tra tên miền trong chứng chỉ. */

#define TIMEOUT_SEC  20      /* giới hạn cho mỗi lần connect/send/recv */
#define HELO_NAME    "qairline.local"

typedef struct {
    int      fd;
    SSL_CTX *ctx;
    SSL     *ssl;          /* NULL = chưa mã hóa, dùng thẳng send()/recv() */
    char     buf[4096];    /* byte đã nhận nhưng chưa xử lý */
    size_t   used;
    char     reply[512];   /* dòng cuối của câu trả lời gần nhất, để báo lỗi */
    char    *err;
    size_t   errlen;
} smtp_conn;

/* Ghi mô tả lỗi cho người gọi. Luôn trả -1 để viết gọn: return fail(c, "..."). */
__attribute__((format(printf, 2, 3)))
static int fail(smtp_conn *c, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->err, c->errlen, fmt, ap);
    va_end(ap);
    return -1;
}

/* Lỗi OpenSSL gần nhất dưới dạng chữ. */
static const char *ssl_error(char *out, size_t n) {
    unsigned long e = ERR_get_error();
    if (e) ERR_error_string_n(e, out, n);
    else snprintf(out, n, "ket noi bi dong hoac het gio");
    return out;
}

/* ========================================================================= */
/* Lớp vận chuyển: TCP thường hoặc TLS                                        */
/* ========================================================================= */

/* Gửi hết n byte. 0 = đủ, -1 = lỗi. */
static int io_write(smtp_conn *c, const char *p, size_t n) {
    while (n > 0) {
        int chunk = n > 16384 ? 16384 : (int)n;   /* 16 KiB = kích thước tối đa một bản ghi TLS */
        ssize_t sent;
        if (c->ssl) sent = SSL_write(c->ssl, p, chunk);
        else        sent = send(c->fd, p, (size_t)chunk, MSG_NOSIGNAL);
        if (sent <= 0) {
            if (!c->ssl && sent < 0 && errno == EINTR) continue;
            return fail(c, "gui du lieu toi SMTP server that bai");
        }
        p += sent;
        n -= (size_t)sent;
    }
    return 0;
}

/* Đọc thêm một mẩu vào cuối bộ đệm. 0 = có thêm dữ liệu, -1 = lỗi / hết giờ / server đóng. */
static int io_fill(smtp_conn *c) {
    ssize_t n;
    if (c->used == sizeof c->buf) return fail(c, "dong tra loi cua SMTP server qua dai");
    do {
        if (c->ssl) n = SSL_read(c->ssl, c->buf + c->used, (int)(sizeof c->buf - c->used));
        else        n = recv(c->fd, c->buf + c->used, sizeof c->buf - c->used, 0);
    } while (!c->ssl && n < 0 && errno == EINTR);
    if (n <= 0) return fail(c, "SMTP server khong tra loi (het gio hoac dong ket noi)");
    c->used += (size_t)n;
    return 0;
}

/*
 * read_line
 * Ý nghĩa : Lấy ra đúng một dòng (bỏ "\r\n"), đọc thêm từ mạng nếu bộ đệm chưa đủ một dòng.
 *           Phần dư sau dòng đó được giữ lại trong bộ đệm cho lần gọi sau.
 */
static int read_line(smtp_conn *c, char *out, size_t outlen) {
    char *nl;
    while ((nl = memchr(c->buf, '\n', c->used)) == NULL)
        if (io_fill(c) < 0) return -1;

    size_t line = (size_t)(nl - c->buf), keep = line;
    if (keep > 0 && c->buf[keep - 1] == '\r') keep--;
    if (keep >= outlen) keep = outlen - 1;
    memcpy(out, c->buf, keep);
    out[keep] = '\0';
    c->used -= line + 1;
    memmove(c->buf, nl + 1, c->used);
    return 0;
}

/* ========================================================================= */
/* Lệnh và trả lời SMTP                                                       */
/* ========================================================================= */

/*
 * read_reply
 * Ý nghĩa : Đọc trọn một câu trả lời. Câu trả lời nhiều dòng có dấu '-' sau mã ("250-SIZE"),
 *           dòng cuối có dấu cách ("250 OK").
 * Đầu ra  : mã 3 chữ số (vd 250); -1 nếu lỗi mạng hoặc server nói sai giao thức.
 *           [OUT] starttls - đặt 1 nếu có dòng quảng bá STARTTLS (có thể NULL).
 */
static int read_reply(smtp_conn *c, int *starttls) {
    for (int i = 0; i < 100; i++) {   /* chặn server xấu gửi vô hạn dòng "250-" */
        if (read_line(c, c->reply, sizeof c->reply) < 0) return -1;
        char *end;
        long code = strtol(c->reply, &end, 10);
        if (end != c->reply + 3 || code < 200 || code > 599)
            return fail(c, "tra loi khong phai SMTP: %.80s", c->reply);
        if (starttls && strcmp(end[0] ? end + 1 : end, "STARTTLS") == 0) *starttls = 1;
        if (*end != '-') return (int)code;
    }
    return fail(c, "tra loi SMTP qua nhieu dong");
}

/*
 * command
 * Ý nghĩa : Gửi một dòng lệnh và đọc mã trả lời.
 * Đầu vào : want - chữ số đầu của mã mong đợi (2 hoặc 3)
 *           name - tên lệnh để ghi lỗi (KHÔNG in cả dòng vì AUTH chứa mật khẩu)
 * Đầu ra  : 0 nếu đúng nhóm mã mong đợi; ngược lại mã nhận được (4xx/5xx...), hoặc -1 nếu lỗi mạng.
 */
static int command(smtp_conn *c, const char *line, int want, const char *name, int *starttls) {
    if (io_write(c, line, strlen(line)) < 0 || io_write(c, "\r\n", 2) < 0) return -1;
    int code = read_reply(c, starttls);
    if (code < 0) return -1;
    if (code / 100 == want) return 0;
    fail(c, "%s bi tu choi: %.200s", name, c->reply);
    return code;
}

/* Mã trả lời của RCPT/DATA -> có nên thử lại không. Chỉ 5xx là từ chối hẳn. */
static enum smtp_result classify(int code) {
    return code >= 500 ? SMTP_PERM : SMTP_TEMP;
}

/*
 * send_body
 * Ý nghĩa : Gửi nội dung thư sau lệnh DATA: chuẩn hóa xuống dòng thành "\r\n", nhân đôi dấu
 *           chấm đầu dòng, rồi gửi dòng "." báo hết thư.
 */
static int send_body(smtp_conn *c, const char *p, size_t len) {
    const char *end = p + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *stop = nl ? nl : end;
        size_t n = (size_t)(stop - p);
        if (n > 0 && p[n - 1] == '\r') n--;
        if (n > 0 && p[0] == '.' && io_write(c, ".", 1) < 0) return -1;
        if (io_write(c, p, n) < 0 || io_write(c, "\r\n", 2) < 0) return -1;
        p = nl ? nl + 1 : end;
    }
    return io_write(c, ".\r\n", 3);
}

/* ========================================================================= */
/* Kết nối, TLS, đăng nhập                                                    */
/* ========================================================================= */

/* Nối TCP tới SMTP server, thử lần lượt các địa chỉ DNS trả về (IPv6 lẫn IPv4). */
static int open_tcp(smtp_conn *c, const smtp_config *cfg) {
    struct addrinfo hints = {0}, *list, *it;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int rc = getaddrinfo(cfg->host, cfg->port, &hints, &list);
    if (rc != 0) return fail(c, "khong phan giai duoc %s: %s", cfg->host, gai_strerror(rc));

    for (it = list; it && c->fd < 0; it = it->ai_next) {
        int fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (fd < 0) continue;
        /* Trên Linux, SO_SNDTIMEO cũng giới hạn thời gian của connect(). */
        struct timeval tv = {.tv_sec = TIMEOUT_SEC};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        if (connect(fd, it->ai_addr, it->ai_addrlen) == 0) c->fd = fd;
        else close(fd);
    }
    freeaddrinfo(list);
    if (c->fd < 0) return fail(c, "khong ket noi duoc %s:%s", cfg->host, cfg->port);
    return 0;
}

/*
 * start_tls
 * Ý nghĩa : Bắt tay TLS trên socket đang mở và KIỂM TRA chứng chỉ của server: do CA tin cậy ký
 *           và đúng tên miền. Bỏ bước kiểm tra này thì kẻ đứng giữa có thể giả làm Gmail và
 *           lấy được mật khẩu, dù đường truyền vẫn "mã hóa".
 */
static int start_tls(smtp_conn *c, const smtp_config *cfg) {
    char why[200];
    /* Byte đến trước khi bắt tay là chưa mã hóa, có thể do kẻ khác chèn vào: không được dùng. */
    if (c->used > 0) return fail(c, "du lieu la truoc khi bat tay TLS");

    c->ctx = SSL_CTX_new(TLS_client_method());
    if (!c->ctx) return fail(c, "SSL_CTX_new that bai");
    SSL_CTX_set_min_proto_version(c->ctx, TLS1_2_VERSION);
    SSL_CTX_set_verify(c->ctx, SSL_VERIFY_PEER, NULL);
    int ok = cfg->ca_file[0] ? SSL_CTX_load_verify_locations(c->ctx, cfg->ca_file, NULL)
                             : SSL_CTX_set_default_verify_paths(c->ctx);
    if (ok != 1) return fail(c, "khong nap duoc danh sach CA: %s", ssl_error(why, sizeof why));

    SSL *ssl = SSL_new(c->ctx);
    if (!ssl) return fail(c, "SSL_new that bai");
    /* SNI: cho server biết mình cần tên miền nào. set1_host: đối chiếu tên trong chứng chỉ. */
    if (SSL_set_tlsext_host_name(ssl, cfg->host) != 1 || SSL_set1_host(ssl, cfg->host) != 1 ||
        SSL_set_fd(ssl, c->fd) != 1 || SSL_connect(ssl) != 1) {
        long v = SSL_get_verify_result(ssl);
        if (v != X509_V_OK) fail(c, "chung chi TLS khong hop le: %s", X509_verify_cert_error_string(v));
        else fail(c, "bat tay TLS that bai: %s", ssl_error(why, sizeof why));
        SSL_free(ssl);
        return -1;
    }
    c->ssl = ssl;   /* từ đây io_write/io_read đi qua TLS */
    return 0;
}

/* AUTH PLAIN: base64 của "\0<user>\0<pass>" (RFC 4616). Base64 không phải mã hóa, chỉ TLS mới che được. */
static int login(smtp_conn *c, const smtp_config *cfg) {
    unsigned char raw[520];
    char line[16 + 4 * ((sizeof raw + 2) / 3) + 1];
    size_t ulen = strlen(cfg->user), plen = strlen(cfg->pass);
    raw[0] = 0;
    memcpy(raw + 1, cfg->user, ulen);
    raw[1 + ulen] = 0;
    memcpy(raw + 2 + ulen, cfg->pass, plen);
    int n = snprintf(line, sizeof line, "AUTH PLAIN ");
    EVP_EncodeBlock((unsigned char *)line + n, raw, (int)(ulen + plen + 2));
    int rc = command(c, line, 2, "AUTH (kiem tra SMTP_USER, SMTP_PASS)", NULL);
    OPENSSL_cleanse(raw, sizeof raw);     /* không để mật khẩu nằm lại trên stack */
    OPENSSL_cleanse(line, sizeof line);
    return rc;
}

/* Lời chào -> EHLO -> STARTTLS -> EHLO -> AUTH. 0 = sẵn sàng gửi thư. */
static int open_session(smtp_conn *c, const smtp_config *cfg) {
    int has_starttls = 0;
    if (open_tcp(c, cfg) < 0) return -1;
    if (cfg->tls == SMTP_TLS_IMPLICIT && start_tls(c, cfg) < 0) return -1;

    int code = read_reply(c, NULL);
    if (code < 0) return -1;
    if (code != 220) return fail(c, "SMTP server khong san sang: %.200s", c->reply);
    if (command(c, "EHLO " HELO_NAME, 2, "EHLO", &has_starttls) != 0) return -1;

    if (cfg->tls == SMTP_TLS_STARTTLS) {
        /* Server không có STARTTLS thì DỪNG, không lặng lẽ gửi tiếp dạng không mã hóa. */
        if (!has_starttls) return fail(c, "server khong ho tro STARTTLS");
        if (command(c, "STARTTLS", 2, "STARTTLS", NULL) != 0) return -1;
        if (start_tls(c, cfg) < 0) return -1;
        if (command(c, "EHLO " HELO_NAME, 2, "EHLO sau TLS", NULL) != 0) return -1;
    }
    if (cfg->user[0] && login(c, cfg) != 0) return -1;
    return 0;
}

static void close_session(smtp_conn *c) {
    if (c->ssl) SSL_free(c->ssl);
    if (c->ctx) SSL_CTX_free(c->ctx);
    if (c->fd >= 0) close(c->fd);
    ERR_clear_error();
}

/* ========================================================================= */
/* API công khai                                                              */
/* ========================================================================= */

int smtp_address_ok(const char *a) {
    const char *at = strchr(a, '@');
    if (!at || at == a || !at[1] || strchr(at + 1, '@') || strlen(a) > 254) return 0;
    for (; *a; a++)
        /* '\r\n' trong địa chỉ cho phép chèn thêm lệnh SMTP; '<' '>' làm hỏng cú pháp RCPT TO. */
        if ((unsigned char)*a <= ' ' || (unsigned char)*a >= 127 || *a == '<' || *a == '>') return 0;
    return 1;
}

enum smtp_result smtp_send(const smtp_config *cfg, const char *to,
                           const char *msg, size_t len, char *err, size_t errlen) {
    smtp_conn c = {.fd = -1, .err = err, .errlen = errlen};
    char line[600];
    enum smtp_result result = SMTP_TEMP;
    int rc;
    err[0] = '\0';

    if (!smtp_address_ok(to)) {
        fail(&c, "dia chi nguoi nhan khong hop le");
        return SMTP_PERM;
    }
    /* Lỗi tới hết bước đăng nhập là lỗi mạng/cấu hình, không phải lỗi của thư: luôn cho thử lại. */
    if (open_session(&c, cfg) != 0) goto done;

    snprintf(line, sizeof line, "MAIL FROM:<%s>", cfg->from);
    if (command(&c, line, 2, "MAIL FROM", NULL) != 0) goto done;
    snprintf(line, sizeof line, "RCPT TO:<%s>", to);
    if ((rc = command(&c, line, 2, "RCPT TO", NULL)) != 0) { result = classify(rc); goto done; }
    if ((rc = command(&c, "DATA", 3, "DATA", NULL)) != 0) { result = classify(rc); goto done; }

    snprintf(line, sizeof line, "From: QAirline <%s>\r\n", cfg->from);
    if (io_write(&c, line, strlen(line)) < 0 || send_body(&c, msg, len) < 0) goto done;
    rc = read_reply(&c, NULL);
    if (rc < 0) goto done;
    if (rc / 100 != 2) {
        fail(&c, "noi dung thu bi tu choi: %.200s", c.reply);
        result = classify(rc);
        goto done;
    }
    /* Server đã nhận thư. QUIT chỉ là phép lịch sự: có lỗi cũng không đổi kết quả, nếu không
     * thư sẽ bị gửi lại lần nữa. */
    result = SMTP_OK;
    if (io_write(&c, "QUIT\r\n", 6) == 0) read_reply(&c, NULL);
    err[0] = '\0';
done:
    close_session(&c);
    return result;
}
