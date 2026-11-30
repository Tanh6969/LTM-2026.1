/**
 * @file net_client.c
 * @brief Cài đặt TCP client: Winsock (Windows) hoặc POSIX socket, frame 32 byte, CRC32.
 *
 * TCP là luồng byte, không giữ ranh giới thông điệp, nên read_all/write_all lặp tới khi
 * đủ số byte. Mỗi frame được kiểm tra magic, version, độ dài và CRC trước khi dùng.
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "net_client.h"
#include "protocol.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <glib.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
#define BAD_SOCKET INVALID_SOCKET
#define close_socket closesocket
#else
#include <errno.h>
#include <sys/socket.h>
#include <netdb.h>
#include <sys/time.h>
#include <unistd.h>
typedef int socket_t;
#define BAD_SOCKET (-1)
#define close_socket close
#endif

#define HEADER_SIZE 32u
#define MAX_PAYLOAD (1024u * 1024u)
#define MAGIC 0x4c54u
#define VERSION 1u
#define KIND_REQUEST 1u
#define KIND_RESPONSE 2u
#define KIND_PING 3u
#define KIND_PONG 4u
#define KIND_PUSH 5u

struct NetClient {
    char *host;
    uint16_t port;
    socket_t fd;
    uint32_t seq;
    uint64_t next_id;
    char session_id[65];
    int must_resume;
    NetPushHandler push_handler;
    void *push_data;
    time_t last_reconnect;
    GMutex session_mu;
#ifdef _WIN32
    int winsock_ready;
#endif
};

static char *copy_text(const char *s) {
    size_t n = strlen(s) + 1;
    char *out = malloc(n);
    if (out) memcpy(out, s, n);
    return out;
}

static void put16(unsigned char *p, uint16_t v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }
static void put32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v;
}
static void put64(unsigned char *p, uint64_t v) { put32(p, (uint32_t)(v >> 32)); put32(p + 4, (uint32_t)v); }
static uint16_t get16(const unsigned char *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static uint32_t get32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static uint64_t get64(const unsigned char *p) { return ((uint64_t)get32(p) << 32) | get32(p + 4); }

static uint32_t crc32_update(uint32_t crc, const unsigned char *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (unsigned j = 0; j < 8; j++)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return crc;
}

static void disconnect_client(NetClient *c) {
    if (c->fd != BAD_SOCKET) { close_socket(c->fd); c->fd = BAD_SOCKET; }
    g_mutex_lock(&c->session_mu);
    if (c->session_id[0]) c->must_resume = 1;
    g_mutex_unlock(&c->session_mu);
}

static int connect_client(NetClient *c) {
    if (c->fd != BAD_SOCKET) return 0;
    char port[8];
    snprintf(port, sizeof port, "%u", c->port);
    struct addrinfo hints = {0}, *list = NULL, *it;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(c->host, port, &hints, &list) != 0) return -1;
    for (it = list; it; it = it->ai_next) {
        socket_t fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (fd == BAD_SOCKET) continue;
#ifdef _WIN32
        DWORD timeout = 5000;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof timeout);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof timeout);
#else
        struct timeval timeout = {.tv_sec = 5, .tv_usec = 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
#endif
        if (connect(fd, it->ai_addr, (int)it->ai_addrlen) == 0) { c->fd = fd; break; }
        close_socket(fd);
    }
    freeaddrinfo(list);
    return c->fd == BAD_SOCKET ? -1 : 0;
}

static int write_all(socket_t fd, const unsigned char *p, size_t n) {
    while (n) {
        int chunk = n > 65536 ? 65536 : (int)n;
        int sent = send(fd, (const char *)p, chunk, 0);
        if (sent <= 0) return -1;
        p += sent; n -= (size_t)sent;
    }
    return 0;
}

static int read_all(socket_t fd, unsigned char *p, size_t n) {
    while (n) {
        int chunk = n > 65536 ? 65536 : (int)n;
        int got = recv(fd, (char *)p, chunk, 0);
        if (got <= 0) return -1;
        p += got; n -= (size_t)got;
    }
    return 0;
}

static int send_frame(NetClient *c, uint16_t kind, uint16_t type, uint64_t id,
                      uint32_t seq, const char *body, size_t len) {
    if (len > MAX_PAYLOAD) return -1;
    unsigned char header[HEADER_SIZE] = {0};
    put16(header, MAGIC); header[2] = VERSION;
    put16(header + 4, kind); put16(header + 6, type);
    put32(header + 8, seq); put32(header + 16, (uint32_t)len);
    put64(header + 24, id);
    uint32_t crc = crc32_update(0xffffffffu, header, HEADER_SIZE);
    crc = crc32_update(crc, (const unsigned char *)body, len) ^ 0xffffffffu;
    put32(header + 20, crc);
    if (write_all(c->fd, header, HEADER_SIZE) != 0) return -1;
    return len ? write_all(c->fd, (const unsigned char *)body, len) : 0;
}

static int read_frame(NetClient *c, uint16_t *kind, uint16_t *type, uint64_t *id,
                      uint32_t *seq, char **body) {
    unsigned char header[HEADER_SIZE];
    if (read_all(c->fd, header, HEADER_SIZE) != 0) return -1;
    uint32_t len = get32(header + 16);
    if (get16(header) != MAGIC || header[2] != VERSION || len > MAX_PAYLOAD) return -1;
    uint32_t expected = get32(header + 20);
    memset(header + 20, 0, 4);
    char *payload = malloc((size_t)len + 1);
    if (!payload) return -1;
    if (len && read_all(c->fd, (unsigned char *)payload, len) != 0) { free(payload); return -1; }
    payload[len] = 0;
    uint32_t crc = crc32_update(0xffffffffu, header, HEADER_SIZE);
    crc = crc32_update(crc, (const unsigned char *)payload, len) ^ 0xffffffffu;
    if (crc != expected) { free(payload); return -1; }
    *kind = get16(header + 4); *type = get16(header + 6);
    *seq = get32(header + 8); *id = get64(header + 24); *body = payload;
    return 0;
}

NetClient *net_client_new(const char *host, uint16_t port) {
    NetClient *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->host = copy_text(host); c->port = port; c->fd = BAD_SOCKET;
    c->seq = 1; c->next_id = 1;
    g_mutex_init(&c->session_mu);
#ifdef _WIN32
    WSADATA data;
    c->winsock_ready = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    if (!c->winsock_ready) { net_client_free(c); return NULL; }
#endif
    if (!c->host) { net_client_free(c); return NULL; }
    return c;
}

void net_client_free(NetClient *c) {
    if (!c) return;
    disconnect_client(c);
#ifdef _WIN32
    if (c->winsock_ready) WSACleanup();
#endif
    g_mutex_clear(&c->session_mu);
    free(c->host); free(c);
}

NetReply net_client_request(NetClient *c, uint16_t type, const char *json) {
    NetReply reply = {0};
    if (!c || !json || strlen(json) > MAX_PAYLOAD) {
        reply.error = copy_text("Yêu cầu không hợp lệ hoặc quá lớn."); return reply;
    }
    if (connect_client(c) != 0) {
        reply.error = copy_text("Không kết nối được TCP server."); return reply;
    }
    char saved_session[65]; int must_resume;
    g_mutex_lock(&c->session_mu);
    memcpy(saved_session, c->session_id, sizeof saved_session);
    must_resume = c->must_resume;
    g_mutex_unlock(&c->session_mu);
    if (must_resume && saved_session[0] && type != MSG_RESUME) {
        char payload[96];
        snprintf(payload, sizeof payload, "{\"sessionId\":\"%s\"}", saved_session);
        uint64_t resume_id = c->next_id++;
        if (send_frame(c, KIND_REQUEST, MSG_RESUME, resume_id, c->seq++, payload, strlen(payload)) != 0)
            goto network_error;
        for (;;) {
            uint16_t kind, status; uint64_t got_id; uint32_t seq; char *body = NULL;
            if (read_frame(c, &kind, &status, &got_id, &seq, &body) != 0) goto network_error;
            if (kind == KIND_PING) {
                int rc = send_frame(c, KIND_PONG, 0, 0, seq, NULL, 0);
                free(body); if (rc != 0) goto network_error; continue;
            }
            if (kind == KIND_PUSH) {
                if (c->push_handler) c->push_handler(status, body, c->push_data);
                free(body); continue;
            }
            if (kind == KIND_RESPONSE && got_id == resume_id) {
                if (status != 0) {
                    g_mutex_lock(&c->session_mu);
                    c->session_id[0] = 0; c->must_resume = 0;
                    g_mutex_unlock(&c->session_mu);
                    reply.status = status; reply.body = body; return reply;
                }
                free(body);
                g_mutex_lock(&c->session_mu); c->must_resume = 0; g_mutex_unlock(&c->session_mu);
                break;
            }
            free(body);
        }
    }
    uint64_t id = c->next_id++;
    if (send_frame(c, KIND_REQUEST, type, id, c->seq++, json, strlen(json)) != 0) goto network_error;
    for (;;) {
        uint16_t kind, response_type;
        uint64_t response_id;
        uint32_t seq;
        char *body = NULL;
        if (read_frame(c, &kind, &response_type, &response_id, &seq, &body) != 0) goto network_error;
        if (kind == KIND_PING) {
            int rc = send_frame(c, KIND_PONG, 0, 0, seq, NULL, 0);
            free(body);
            if (rc != 0) goto network_error;
            continue;
        }
        if (kind == KIND_PUSH) {
            if (c->push_handler) c->push_handler(response_type, body, c->push_data);
            free(body);
            continue;
        }
        if (kind == KIND_RESPONSE && response_id == id) {
            if (type == MSG_RESUME && response_type == 0) {
                g_mutex_lock(&c->session_mu); c->must_resume = 0; g_mutex_unlock(&c->session_mu);
            }
            reply.status = response_type;
            reply.body = body;
            return reply;
        }
        free(body);
    }
network_error:
    disconnect_client(c);
    reply.error = copy_text("Kết nối bị ngắt hoặc phản hồi TCP không hợp lệ.");
    return reply;
}

void net_client_set_push_handler(NetClient *c, NetPushHandler handler, void *data) {
    if (!c) return;
    c->push_handler = handler;
    c->push_data = data;
}

void net_client_poll(NetClient *c) {
    if (!c) return;
    if (c->fd == BAD_SOCKET) {
        time_t now = time(NULL);
        char saved_session[65];
        g_mutex_lock(&c->session_mu);
        memcpy(saved_session, c->session_id, sizeof saved_session);
        g_mutex_unlock(&c->session_mu);
        if (saved_session[0] && now - c->last_reconnect >= 5) {
            c->last_reconnect = now;
            char payload[96];
            snprintf(payload, sizeof payload, "{\"sessionId\":\"%s\"}", saved_session);
            NetReply reply = net_client_request(c, MSG_RESUME, payload);
            if (reply.status == 401) {
                g_mutex_lock(&c->session_mu); c->session_id[0] = 0; c->must_resume = 0; g_mutex_unlock(&c->session_mu);
            }
            net_reply_clear(&reply);
        }
        return;
    }
    fd_set readfds;
    FD_ZERO(&readfds); FD_SET(c->fd, &readfds);
    struct timeval timeout = {.tv_sec = 0, .tv_usec = 0};
    int ready = select((int)c->fd + 1, &readfds, NULL, NULL, &timeout);
    if (ready <= 0) return;
    uint16_t kind, type; uint64_t id; uint32_t seq; char *body = NULL;
    if (read_frame(c, &kind, &type, &id, &seq, &body) != 0) { disconnect_client(c); return; }
    if (kind == KIND_PING) {
        if (send_frame(c, KIND_PONG, 0, 0, seq, NULL, 0) != 0) disconnect_client(c);
    } else if (kind == KIND_PUSH && c->push_handler) {
        c->push_handler(type, body, c->push_data);
    }
    free(body);
}

void net_client_set_session(NetClient *c, const char *session_id) {
    if (!c) return;
    g_mutex_lock(&c->session_mu);
    if (!session_id || strlen(session_id) != 64) { c->session_id[0] = 0; c->must_resume = 0; g_mutex_unlock(&c->session_mu); return; }
    memcpy(c->session_id, session_id, 65);
    c->must_resume = 1;
    g_mutex_unlock(&c->session_mu);
}

void net_reply_clear(NetReply *reply) {
    if (!reply) return;
    free(reply->body); free(reply->error);
    *reply = (NetReply){0};
}
