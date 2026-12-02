/*
 * bridge_gateway.c - C gateway: client (khung 32 byte, CRC) <-> Go (khung bridge 24 byte)
 *
 * Mo hinh: concurrent server, moi client mot luong (pthread, detach).
 * Trong moi luong, select() theo doi 2 socket: cfd (client) va bfd (ket noi bridge rieng sang Go).
 *   - client gui REQUEST  -> chuyen sang Go (them conn_id)
 *   - Go gui RESPONSE/PUSH -> chuyen ve client
 * Gateway chi doc header, payload JSON chuyen nguyen ven (khong can sua khi them message moi).
 *
 * Log: xem include/log.h. Gateway ghi nhung gi phia Go khong thay duoc: IP client,
 * ly do ngat ket noi, khung hong (sai header/CRC), mat ket noi toi Go; cung voi
 * header cua moi khung IN/OUT/PUSH va thoi gian xu ly. Khong ghi payload.
 *
 * Chay: bridge_gateway <client_port=9000> <bridge_ip=127.0.0.1> <bridge_port=9100>
 */
#define _POSIX_C_SOURCE 200809L

#include "bridge.h"
#include "echo_transport.h"
#include "log.h"

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int      client_fd;
    uint32_t conn_id;
    char     peer[64];        /* "ip:port" cua client, lay tu accept() */
    char     bridge_ip[64];
    int      bridge_port;
} client_arg;

static atomic_uint next_conn_id   = 1;
static atomic_int  active_clients = 0;   /* so client dang ket noi, chi de ghi log */

/* Thoi gian don dieu (khong bi anh huong khi doi gio he thong), don vi ms. */
static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void send_client_error(int fd, uint32_t seq, uint64_t req, uint16_t status, const char *message) {
    echo_header h = {
        .type = ECHO_TYPE_RESPONSE, .app_type = status,
        .seq = seq, .req_id = req, .length = (uint32_t)strlen(message)
    };
    (void)echo_send_frame(fd, &h, message);
}

/* Doi ma loi cua echo_recv_frame thanh ly do ngat ket noi (va ghi WARN cho khung hong). */
static const char *client_recv_reason(int rc, uint32_t cid, int saved_errno, char *buf, size_t cap) {
    switch (rc) {
    case ECHO_RECV_EOF:
        return "client_closed";
    case ECHO_RECV_TIMEOUT:
        return "timeout_mid_frame";
    case ECHO_RECV_BAD_HEADER:
        log_write(LOG_WARN, cid, "BAD_FRAME header khong hop le (magic/version/length)");
        return "bad_header";
    case ECHO_RECV_BAD_CRC:
        log_write(LOG_WARN, cid, "BAD_FRAME sai CRC32");
        return "bad_crc";
    default:
        snprintf(buf, cap, "client_error(%s)", saved_errno ? strerror(saved_errno) : "dong giua khung");
        return buf;
    }
}

static void *serve_client(void *opaque) {
    client_arg *a = opaque;
    int      cfd = a->client_fd;
    uint32_t cid = a->conn_id;
    char     peer[64], bridge_ip[64];
    int      bridge_port = a->bridge_port;
    snprintf(peer, sizeof peer, "%s", a->peer);
    snprintf(bridge_ip, sizeof bridge_ip, "%s", a->bridge_ip);
    free(a);

    long long   started = now_ms();
    unsigned    n_in = 0, n_out = 0, n_push = 0;
    const char *reason = "unknown";
    char        reason_buf[128];

    int bfd = bridge_connect(bridge_ip, bridge_port);
    if (bfd < 0) {
        log_write(LOG_ERROR, cid, "BRIDGE_DOWN khong ket noi duoc Go %s:%d, tra 503", bridge_ip, bridge_port);
        send_client_error(cfd, 0, 0, 503, "Go bridge unavailable");
        reason = "bridge_down";
        goto close_client;
    }

    /* Bao cho Go biet co client moi, kem dia chi that. */
    char open_json[128];
    snprintf(open_json, sizeof open_json, "{\"remote\":\"%s\",\"transport\":\"tcp\"}", peer);
    bridge_header meta = {0};
    meta.kind = BRIDGE_CONN_OPEN;
    meta.conn_id = cid;
    if (bridge_send_frame(bfd, &meta, open_json, strlen(open_json)) < 0) {
        reason = "bridge_send_failed";
        goto close_both;
    }

    /* Moi client chi co toi da 1 yeu cau dang cho phan hoi. */
    uint64_t  pending_id = 0;
    uint32_t  pending_seq = 0;
    long long pending_since = 0;

    for (;;) {
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(cfd, &ready);
        FD_SET(bfd, &ready);
        int maxfd = cfd > bfd ? cfd : bfd;
        if (select(maxfd + 1, &ready, NULL, NULL, NULL) < 0) {
            if (errno == EINTR) continue;
            snprintf(reason_buf, sizeof reason_buf, "select_error(%s)", strerror(errno));
            reason = reason_buf;
            break;
        }

        /* ---- Client -> Go ---- */
        if (FD_ISSET(cfd, &ready)) {
            echo_frame request;
            errno = 0;
            int rc = echo_recv_frame(cfd, &request, 60000);
            if (rc != ECHO_RECV_OK) {
                reason = client_recv_reason(rc, cid, errno, reason_buf, sizeof reason_buf);
                break;
            }
            const echo_header *rh = &request.header;

            if (rh->type == ECHO_TYPE_PING) {
                log_write(LOG_DEBUG, cid, "PING seq=%u -> PONG", rh->seq);
                echo_header pong = {.type = ECHO_TYPE_PONG, .seq = rh->seq};
                (void)echo_send_frame(cfd, &pong, NULL);
                echo_frame_free(&request);
                continue;
            }
            if (rh->type != ECHO_TYPE_REQUEST) {
                log_write(LOG_WARN, cid, "PROTOCOL kind=%u khong mong doi tu client", rh->type);
                echo_frame_free(&request);
                reason = "unexpected_kind";
                break;
            }
            if (pending_id) {
                log_write(LOG_WARN, cid, "PROTOCOL REQUEST req=%" PRIu64 " gui khi req=%" PRIu64 " chua co phan hoi",
                          rh->req_id, pending_id);
                echo_frame_free(&request);
                reason = "request_while_pending";
                break;
            }

            n_in++;
            log_write(LOG_INFO, cid, "IN   type=0x%04x req=%" PRIu64 " seq=%u %uB",
                      rh->app_type, rh->req_id, rh->seq, rh->length);

            bridge_header h = {0};
            h.kind = BRIDGE_REQUEST;
            h.type = rh->app_type;
            h.conn_id = cid;
            h.req_id = rh->req_id;
            h.length = rh->length;
            pending_id = rh->req_id;
            pending_seq = rh->seq;
            pending_since = now_ms();

            rc = bridge_send_frame(bfd, &h, (const char *)request.payload, rh->length);
            echo_frame_free(&request);
            if (rc < 0) {
                log_write(LOG_ERROR, cid, "BRIDGE_DOWN gui sang Go that bai");
                reason = "bridge_send_failed";
                break;
            }
        }

        /* ---- Go -> Client ---- */
        if (FD_ISSET(bfd, &ready)) {
            bridge_frame response;
            int rc = bridge_recv_frame(bfd, &response);
            if (rc != 0) {
                log_write(LOG_ERROR, cid, "BRIDGE_DOWN Go %s ket noi", rc == 1 ? "da dong" : "loi");
                reason = rc == 1 ? "bridge_closed" : "bridge_error";
                break;
            }
            const bridge_header *bh = &response.hdr;
            int send_failed = 0;

            if (bh->kind == BRIDGE_RESPONSE && pending_id && bh->req_id == pending_id) {
                echo_header out = {
                    .type = ECHO_TYPE_RESPONSE, .app_type = bh->status,
                    .seq = pending_seq, .req_id = bh->req_id, .length = bh->length
                };
                n_out++;
                log_write(LOG_INFO, cid, "OUT  type=0x%04x req=%" PRIu64 " status=%u %uB %lldms",
                          bh->type, bh->req_id, bh->status, bh->length, now_ms() - pending_since);
                send_failed = echo_send_frame(cfd, &out, response.payload) < 0;
                pending_id = 0;
            } else if (bh->kind == BRIDGE_RESPONSE) {
                log_write(LOG_WARN, cid, "DROP RESPONSE req=%" PRIu64 " (dang cho req=%" PRIu64 ")",
                          bh->req_id, pending_id);
            } else if (bh->kind == BRIDGE_PUSH) {
                echo_header out = {.type = ECHO_TYPE_PUSH, .app_type = bh->type, .length = bh->length};
                n_push++;
                log_write(LOG_INFO, cid, "PUSH type=0x%04x %uB", bh->type, bh->length);
                send_failed = echo_send_frame(cfd, &out, response.payload) < 0;
            } else if (bh->kind == BRIDGE_KICK) {
                log_write(LOG_INFO, cid, "KICK Go yeu cau dong ket noi");
                bridge_frame_free(&response);
                reason = "kicked";
                break;
            } else {
                log_write(LOG_DEBUG, cid, "bo qua khung bridge kind=%s", bridge_kind_name(bh->kind));
            }
            bridge_frame_free(&response);
            if (send_failed) {
                reason = "client_send_failed";
                break;
            }
        }
    }

close_both: {
    bridge_header close_h = {0};
    close_h.kind = BRIDGE_CONN_CLOSE;
    close_h.conn_id = cid;
    (void)bridge_send_frame(bfd, &close_h, NULL, 0);
    shutdown(bfd, SHUT_RDWR);
    close(bfd);
}
close_client:
    shutdown(cfd, SHUT_RDWR);
    close(cfd);
    int left = atomic_fetch_sub(&active_clients, 1) - 1;
    log_write(LOG_INFO, cid, "DISCONNECT %s reason=%s dur=%lldms in=%u out=%u push=%u active=%d",
              peer, reason, now_ms() - started, n_in, n_out, n_push, left);
    return NULL;
}

int main(int argc, char **argv) {
    int client_port = argc > 1 ? atoi(argv[1]) : 9000;
    const char *bridge_ip = argc > 2 ? argv[2] : "127.0.0.1";
    int bridge_port = argc > 3 ? atoi(argv[3]) : 9100;

    signal(SIGPIPE, SIG_IGN);
    log_init_from_env();

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) {
        log_write(LOG_ERROR, 0, "socket: %s", strerror(errno));
        return 1;
    }
    int one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons((uint16_t)client_port)
    };
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(listener, 128) < 0) {
        log_write(LOG_ERROR, 0, "bind/listen cong %d: %s", client_port, strerror(errno));
        close(listener);
        return 1;
    }
    log_write(LOG_INFO, 0, "START gateway lang nghe :%d, Go bridge %s:%d", client_port, bridge_ip, bridge_port);

    for (;;) {
        struct sockaddr_in peer_addr;
        socklen_t peer_len = sizeof(peer_addr);
        int fd = accept(listener, (struct sockaddr *)&peer_addr, &peer_len);
        if (fd < 0) {
            if (errno != EINTR) log_write(LOG_ERROR, 0, "accept: %s", strerror(errno));
            continue;
        }

        client_arg *a = calloc(1, sizeof(*a));
        if (!a) {
            log_write(LOG_ERROR, 0, "calloc that bai, tu choi ket noi");
            close(fd);
            continue;
        }
        char ip[INET_ADDRSTRLEN] = "?";
        inet_ntop(AF_INET, &peer_addr.sin_addr, ip, sizeof ip);
        snprintf(a->peer, sizeof a->peer, "%s:%u", ip, (unsigned)ntohs(peer_addr.sin_port));
        a->client_fd = fd;
        a->conn_id = atomic_fetch_add(&next_conn_id, 1);
        snprintf(a->bridge_ip, sizeof a->bridge_ip, "%s", bridge_ip);
        a->bridge_port = bridge_port;

        int now_active = atomic_fetch_add(&active_clients, 1) + 1;
        log_write(LOG_INFO, a->conn_id, "CONNECT %s active=%d", a->peer, now_active);

        pthread_t t;
        int err = pthread_create(&t, NULL, serve_client, a);
        if (err) {
            log_write(LOG_ERROR, a->conn_id, "pthread_create: %s, dong ket noi", strerror(err));
            atomic_fetch_sub(&active_clients, 1);
            close(fd);
            free(a);
            continue;
        }
        pthread_detach(t);
    }
}
