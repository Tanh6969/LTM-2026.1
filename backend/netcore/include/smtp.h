/*
 * smtp.h - SMTP client viết trên socket TCP (RFC 5321), có TLS bằng OpenSSL.
 *
 * SMTP là giao thức dạng văn bản: client gửi một dòng lệnh, server trả mã 3 chữ số.
 *   2xx = thành công, 3xx = gửi tiếp đi, 4xx = lỗi tạm thời (thử lại sau), 5xx = từ chối hẳn.
 *
 * Một lần gửi thư qua cổng 587 (S = server, C = chương trình này):
 *
 *   S: 220 smtp.gmail.com ESMTP
 *   C: EHLO qairline.local
 *   S: 250-STARTTLS ...            (nhiều dòng "250-", dòng cuối là "250 ")
 *   C: STARTTLS
 *   S: 220 Ready                   --- bắt tay TLS, từ đây mọi byte đều mã hóa ---
 *   C: EHLO qairline.local         (phải chào lại, danh sách khả năng có thể khác)
 *   C: AUTH PLAIN <base64>         S: 235
 *   C: MAIL FROM:<shop@gmail.com>  S: 250
 *   C: RCPT TO:<khach@mail.com>    S: 250
 *   C: DATA                        S: 354
 *   C: ...nội dung thư...
 *   C: .                           S: 250 (server đã nhận trách nhiệm giao thư)
 *   C: QUIT
 */
#ifndef SMTP_H
#define SMTP_H

#include <stddef.h>  /* size_t. */

/* Cách bảo vệ kết nối */
enum smtp_tls_mode {
    SMTP_TLS_NONE,      /* không mã hóa: chỉ dùng với server thử nghiệm trên máy mình */
    SMTP_TLS_STARTTLS,  /* nối thường rồi nâng cấp lên TLS (cổng 587) */
    SMTP_TLS_IMPLICIT   /* TLS ngay từ byte đầu tiên (cổng 465) */
};

/* Kết quả gửi: người gọi dựa vào đây để quyết định có thử lại hay không */
enum smtp_result {
    SMTP_OK   = 0,
    SMTP_TEMP = 1,   /* lỗi mạng, 4xx, đăng nhập sai...: thử lại có thể được */
    SMTP_PERM = 2    /* địa chỉ sai, server từ chối hẳn thư này: thử lại vô ích */
};

typedef struct {
    char host[256];
    char port[8];
    char user[256];     /* rỗng = không đăng nhập */
    char pass[256];
    char from[256];     /* địa chỉ người gửi */
    char ca_file[512];  /* rỗng = dùng danh sách CA của hệ điều hành */
    enum smtp_tls_mode tls;
} smtp_config;

/*
 * Gửi một thư.
 *   to        : địa chỉ người nhận, dạng ten@mien.com
 *   msg, len  : thư hoàn chỉnh (header + dòng trống + thân), chưa có dòng "From:"
 *   [OUT] err : mô tả lỗi để ghi log (chuỗi rỗng nếu thành công), không chứa mật khẩu
 */
enum smtp_result smtp_send(const smtp_config *cfg, const char *to,
                           const char *msg, size_t len, char *err, size_t errlen);

/* 1 nếu địa chỉ an toàn để chèn vào lệnh SMTP (không có khoảng trắng, xuống dòng, '<', '>'). */
int smtp_address_ok(const char *addr);

#endif /* SMTP_H */
