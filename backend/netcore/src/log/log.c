/*
 * log.c - Cai dat log dung chung cho moi luong cua gateway. Xem log.h.
 */
#define _POSIX_C_SOURCE 200809L

#include "log.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#define LINE_MAX_LEN 1024

/* Trang thai dung chung giua cac luong: chi doc/ghi khi dang giu log_mu. */
static pthread_mutex_t log_mu = PTHREAD_MUTEX_INITIALIZER;
static FILE *log_fp      = NULL;
static char  log_path[512];
static long  log_size    = 0;     /* so byte hien co trong file, de biet khi nao xoay */
static long  log_max     = 5L * 1024 * 1024;
static int   log_console = 1;

/* Muc log chi ghi luc khoi dong, sau do cac luong chi doc nen khong can khoa. */
static int   log_min     = LOG_INFO;

static const char *level_name(int level) {
    switch (level) {
    case LOG_DEBUG: return "DEBUG";
    case LOG_INFO:  return "INFO ";
    case LOG_WARN:  return "WARN ";
    default:        return "ERROR";
    }
}

static int parse_level(const char *s) {
    if (!s || !*s) return LOG_INFO;
    if (!strcasecmp(s, "DEBUG")) return LOG_DEBUG;
    if (!strcasecmp(s, "WARN"))  return LOG_WARN;
    if (!strcasecmp(s, "ERROR")) return LOG_ERROR;
    return LOG_INFO;
}

/* Tao thu muc cha cua path (mot cap, du cho "logs/gateway.log"). */
static void make_parent_dir(const char *path) {
    char dir[512];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return;
    *slash = '\0';
    if (mkdir(dir, 0755) < 0 && errno != EEXIST)
        fprintf(stderr, "log: khong tao duoc thu muc %s: %s\n", dir, strerror(errno));
}

/* Mo (hoac mo lai) file log o che do ghi noi. Goi khi dang giu khoa hoac luc khoi dong. */
static int open_file(void) {
    log_fp = fopen(log_path, "a");
    if (!log_fp) {
        fprintf(stderr, "log: khong mo duoc %s: %s (chi ghi ra stderr)\n", log_path, strerror(errno));
        return -1;
    }
    fseek(log_fp, 0, SEEK_END);
    log_size = ftell(log_fp);
    if (log_size < 0) log_size = 0;
    return 0;
}

/* Xoay file: gateway.log -> gateway.log.1 (ghi de ban .1 cu), roi mo file moi. Dang giu khoa. */
static void rotate_locked(void) {
    char old[600];
    fclose(log_fp);
    log_fp = NULL;
    snprintf(old, sizeof old, "%s.1", log_path);
    if (rename(log_path, old) < 0)
        fprintf(stderr, "log: khong doi ten %s: %s\n", log_path, strerror(errno));
    open_file();
}

int log_init(const char *path, int level, long max_bytes, int console) {
    log_min = level;
    log_console = console;
    if (max_bytes > 0) log_max = max_bytes;
    if (!path || !*path || !strcmp(path, "-")) return -1;

    snprintf(log_path, sizeof log_path, "%s", path);
    make_parent_dir(log_path);
    return open_file();
}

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

void log_write(int level, uint32_t conn_id, const char *fmt, ...) {
    if (level < log_min) return;

    /* 1) Dinh dang ca dong vao bo dem cua rieng luong nay: chua can khoa. */
    char line[LINE_MAX_LEN];
    struct timespec ts;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &ts);
    gmtime_r(&ts.tv_sec, &tm);

    int n = snprintf(line, sizeof line, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ %s conn=%u ",
                     tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                     tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000L,
                     level_name(level), conn_id);
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 2) n = (int)sizeof line - 2;   /* dong qua dai: cat bot */
    line[n++] = '\n';
    line[n] = '\0';

    /* 2) Vung gang: nhieu luong client cung ghi mot file va cung sua log_size. */
    pthread_mutex_lock(&log_mu);
    if (log_fp) {
        if (log_size + n > log_max) rotate_locked();
        if (log_fp) {
            fputs(line, log_fp);
            fflush(log_fp);
            log_size += n;
        }
    }
    if (log_console || level >= LOG_WARN || !log_fp)
        fputs(line, stderr);
    pthread_mutex_unlock(&log_mu);
}
