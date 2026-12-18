/*
 * log.h - Ghi log cho C gateway (nhiều luồng cùng ghi một file).
 *
 * Mỗi luồng client gọi log_write(); tất cả dùng chung MỘT file log nên phải có
 * mutex bảo vệ (vùng găng). Dòng log được định dạng vào bộ đệm cục bộ của luồng
 * TRƯỚC khi lấy khóa, trong khóa chỉ ghi + fflush, để giữ khóa ngắn nhất.
 *
 * Định dạng một dòng (thời gian UTC giống log phía Go để so khớp theo conn/req):
 *   2026-12-02T07:03:21.457Z INFO  conn=12 IN   type=0x0102 req=1 seq=3 58B
 *
 * Cấu hình qua biến môi trường (đọc trong log_init_from_env):
 *   LOG_FILE      đường dẫn file log      (mặc định logs/gateway.log; "-" = chỉ in ra stderr)
 *   LOG_LEVEL     DEBUG | INFO | WARN | ERROR (mặc định INFO)
 *   LOG_MAX_BYTES kích thước tối đa trước khi xoay file sang .1 (mặc định 5 MiB)
 *   LOG_CONSOLE   1 = in mọi dòng ra stderr; 0 = chỉ in WARN/ERROR (mặc định 1)
 */
#ifndef LOG_H
#define LOG_H

#include <stdint.h>  /* uint32_t cho conn_id. */

/* Mức độ nghiêm trọng, tăng dần. Chỉ ghi các dòng có mức >= LOG_LEVEL. */
enum log_level { LOG_DEBUG = 0, LOG_INFO = 1, LOG_WARN = 2, LOG_ERROR = 3 };

/* Khởi tạo từ biến môi trường. Trả về 0 nếu mở được file, -1 nếu chỉ ghi ra stderr. */
int  log_init_from_env(void);

/* Khởi tạo trực tiếp. path = NULL hoặc "-" : không ghi file. */
int  log_init(const char *path, int level, long max_bytes, int console);

/* Đóng file log (gọi khi tắt chương trình). */
void log_close(void);

/* 1 nếu mức này sẽ được ghi (để bỏ qua việc chuẩn bị dữ liệu tốn kém). */
int  log_enabled(int level);

/* Ghi một dòng kiểu printf. conn_id = 0: sự kiện chung của gateway (khởi động, accept lỗi...).
 * __attribute__((format(printf, 3, 4))): để gcc kiểm tra fmt khớp với các tham số như printf. */
void log_write(int level, uint32_t conn_id, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#endif /* LOG_H */
