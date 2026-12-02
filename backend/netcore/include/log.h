/*
 * log.h - Ghi log cho C gateway (nhieu luong cung ghi mot file)
 *
 * Moi luong client goi log_write(); tat ca dung chung MOT file log nen phai co
 * mutex bao ve (vung gang). Dong log duoc dinh dang vao bo dem cuc bo cua luong
 * TRUOC khi lay khoa, trong khoa chi ghi + fflush, de giu khoa ngan nhat.
 *
 * Dinh dang mot dong (thoi gian UTC giong log phia Go de so khop theo conn/req):
 *   2026-12-02T07:03:21.457Z INFO  conn=12 IN   type=0x0102 req=1 seq=3 58B
 *
 * Cau hinh qua bien moi truong (doc trong log_init_from_env):
 *   LOG_FILE      duong dan file log      (mac dinh logs/gateway.log; "-" = chi in ra stderr)
 *   LOG_LEVEL     DEBUG | INFO | WARN | ERROR (mac dinh INFO)
 *   LOG_MAX_BYTES kich thuoc toi da truoc khi xoay file sang .1 (mac dinh 5 MiB)
 *   LOG_CONSOLE   1 = in moi dong ra stderr; 0 = chi in WARN/ERROR (mac dinh 1)
 */
#ifndef LOG_H
#define LOG_H

#include <stdint.h>

enum log_level { LOG_DEBUG = 0, LOG_INFO = 1, LOG_WARN = 2, LOG_ERROR = 3 };

/* Khoi tao tu bien moi truong. Tra ve 0 neu mo duoc file, -1 neu chi ghi ra stderr. */
int  log_init_from_env(void);

/* Khoi tao truc tiep. path = NULL hoac "-" : khong ghi file. */
int  log_init(const char *path, int level, long max_bytes, int console);

void log_close(void);

/* 1 neu muc nay se duoc ghi (de bo qua viec chuan bi du lieu ton kem). */
int  log_enabled(int level);

/* conn_id = 0: su kien chung cua gateway (khoi dong, accept loi...). */
void log_write(int level, uint32_t conn_id, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#endif /* LOG_H */
