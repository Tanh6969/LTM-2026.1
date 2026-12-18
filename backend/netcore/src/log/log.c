/*
 * log.c - Cài đặt log dùng chung cho mọi luồng của gateway. Xem log.h.
 *
 * Ý tưởng hoạt động:
 *   - log_write() định dạng cả dòng (thời gian + mức + conn + nội dung) vào bộ đệm
 *     trên stack của luồng gọi: việc này không đụng biến chung nên không cần khóa.
 *   - Chỉ phần ghi ra file (và cập nhật log_size) nằm trong mutex log_mu, nên các
 *     dòng của nhiều luồng không bị trộn lẫn ký tự với nhau.
 *   - File vượt LOG_MAX_BYTES thì "xoay": đổi tên thành .1 và mở file mới.
 */
#define _POSIX_C_SOURCE 200809L  /* bật gmtime_r(), clock_gettime() trong chuẩn POSIX. */

#include "log.h"         /* enum log_level và khai báo hàm. */

#include <errno.h>       /* errno, EEXIST khi thư mục đã có. */
#include <pthread.h>     /* pthread_mutex_* bảo vệ file log dùng chung. */
#include <stdarg.h>      /* va_list, va_start(), va_end() cho hàm có số tham số thay đổi. */
#include <stdio.h>       /* FILE, fopen(), fputs(), fflush(), snprintf(), vsnprintf(), rename(). */
#include <stdlib.h>      /* getenv(), atol(), atoi(). */
#include <string.h>      /* strrchr(), strcmp(), strerror(). */
#include <strings.h>     /* strcasecmp() so sánh không phân biệt hoa/thường. */
#include <sys/stat.h>    /* mkdir() tạo thư mục logs/. */
#include <time.h>        /* clock_gettime(), gmtime_r() lấy thời gian UTC tới mili giây. */

#define LINE_MAX_LEN 1024  /* Độ dài tối đa một dòng log; dài hơn bị cắt. */

/* Trạng thái dùng chung giữa các luồng: chỉ đọc/ghi khi đang giữ log_mu. */
static pthread_mutex_t log_mu = PTHREAD_MUTEX_INITIALIZER;
static FILE *log_fp      = NULL;              /* file đang ghi; NULL = chỉ in ra stderr */
static char  log_path[512];                   /* đường dẫn file, cần khi xoay */
static long  log_size    = 0;                 /* số byte hiện có trong file, để biết khi nào xoay */
static long  log_max     = 5L * 1024 * 1024;  /* ngưỡng xoay file (byte) */
static int   log_console = 1;                 /* 1 = in mọi dòng ra stderr */

/* Mức log chỉ ghi lúc khởi động, sau đó các luồng chỉ đọc nên không cần khóa. */
static int   log_min     = LOG_INFO;

/* Tên mức log, độ rộng cố định 5 ký tự để các cột trong file thẳng hàng. */
static const char *level_name(int level) {
    switch (level) {
    case LOG_DEBUG: return "DEBUG";
    case LOG_INFO:  return "INFO ";
    case LOG_WARN:  return "WARN ";
    default:        return "ERROR";
    }
}

/* "debug"/"WARN"... -> LOG_*; chuỗi rỗng hoặc lạ -> LOG_INFO. */
static int parse_level(const char *s) {
    if (!s || !*s) return LOG_INFO;
    if (!strcasecmp(s, "DEBUG")) return LOG_DEBUG;
    if (!strcasecmp(s, "WARN"))  return LOG_WARN;
    if (!strcasecmp(s, "ERROR")) return LOG_ERROR;
    return LOG_INFO;
}

/* Tạo thư mục cha của path (một cấp, đủ cho "logs/gateway.log"); đã có thì thôi. */
static void make_parent_dir(const char *path) {
    char dir[512];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return;
    *slash = '\0';
    if (mkdir(dir, 0755) < 0 && errno != EEXIST)
        fprintf(stderr, "log: khong tao duoc thu muc %s: %s\n", dir, strerror(errno));
}

/*
 * Mở (hoặc mở lại) file log ở chế độ ghi nối ("a"). Gọi khi đang giữ khóa hoặc lúc khởi động.
 * Kết quả: 0 nếu mở được; -1 nếu không (log_fp = NULL, các dòng sau chỉ in ra stderr).
 */
static int open_file(void) {
    log_fp = fopen(log_path, "a");
    if (!log_fp) {
        fprintf(stderr, "log: khong mo duoc %s: %s (chi ghi ra stderr)\n", log_path, strerror(errno));
        return -1;
    }
    fseek(log_fp, 0, SEEK_END);   /* file có sẵn nội dung từ lần chạy trước: lấy kích thước hiện tại */
    log_size = ftell(log_fp);
    if (log_size < 0) log_size = 0;
    return 0;
}

/* Xoay file: gateway.log -> gateway.log.1 (ghi đè bản .1 cũ), rồi mở file mới. Phải đang giữ khóa. */
static void rotate_locked(void) {
    char old[600];
    fclose(log_fp);
    log_fp = NULL;
    snprintf(old, sizeof old, "%s.1", log_path);
    if (rename(log_path, old) < 0)
        fprintf(stderr, "log: khong doi ten %s: %s\n", log_path, strerror(errno));
    open_file();
}

/* Xem log.h. Không khóa vì chỉ gọi một lần lúc khởi động, khi chưa có luồng nào khác. */
int log_init(const char *path, int level, long max_bytes, int console) {
    log_min = level;
    log_console = console;
    if (max_bytes > 0) log_max = max_bytes;
    if (!path || !*path || !strcmp(path, "-")) return -1;

    snprintf(log_path, sizeof log_path, "%s", path);
    make_parent_dir(log_path);
    return open_file();
}

/* Đọc cấu hình từ biến môi trường (xem bảng ở log.h) rồi gọi log_init(). */
int log_init_from_env(void) {
    const char *path    = getenv("LOG_FILE");
    const char *level   = getenv("LOG_LEVEL");
    const char *max     = getenv("LOG_MAX_BYTES");
    const char *console = getenv("LOG_CONSOLE");
    return log_init(path ? path : "logs/gateway.log",
                    parse_level(level),
                    max ? atol(max) : 0,
                    console ? atoi(console) : 1);
}

void log_close(void) {
    pthread_mutex_lock(&log_mu);
    if (log_fp) { fclose(log_fp); log_fp = NULL; }
    pthread_mutex_unlock(&log_mu);
}

int log_enabled(int level) { return level >= log_min; }

/*
 * Ghi một dòng log.
 *
 * Đầu vào:
 *   level   : LOG_DEBUG / LOG_INFO / LOG_WARN / LOG_ERROR.
 *   conn_id : mã kết nối client (0 = sự kiện chung).
 *   fmt,... : chuỗi định dạng và tham số như printf.
 */
void log_write(int level, uint32_t conn_id, const char *fmt, ...) {
    if (level < log_min) return;   /* mức thấp hơn cấu hình: bỏ qua sớm, không tốn công định dạng */

    /* 1) Định dạng cả dòng vào bộ đệm của riêng luồng này: chưa cần khóa. */
    char line[LINE_MAX_LEN];
    struct timespec ts;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &ts);   /* giây + nano giây */
    gmtime_r(&ts.tv_sec, &tm);            /* bản _r an toàn đa luồng (không dùng vùng nhớ tĩnh chung) */

    int n = snprintf(line, sizeof line, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ %s conn=%u ",
                     tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                     tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000L,
                     level_name(level), conn_id);
    /* Nối phần nội dung do người gọi truyền vào (tham số biến đổi) ngay sau tiền tố. */
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;   /* dòng quá dài: cắt bớt, chừa chỗ cho '\n' và '\0' */
    line[n++] = '\n';
    line[n] = '\0';

    /* 2) Vùng găng: nhiều luồng client cùng ghi một file và cùng sửa log_size. */
    pthread_mutex_lock(&log_mu);
    if (log_fp) {
        if (log_size + n > log_max) rotate_locked();
        if (log_fp) {
            fputs(line, log_fp);
            fflush(log_fp);   /* đẩy ra đĩa ngay: gateway bị kill vẫn còn log tới dòng cuối */
            log_size += n;
        }
    }
    /* In ra màn hình nếu bật console, hoặc dòng quan trọng, hoặc không có file để ghi. */
    if (log_console || level >= LOG_WARN || !log_fp)
        fputs(line, stderr);
    pthread_mutex_unlock(&log_mu);
}
