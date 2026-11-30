/**
 * @file request.c
 * @brief Worker thread duy nhất được phép dùng socket; kết quả gửi về GTK main thread.
 */
#include "net/request.h"

#include "net/protocol.h"

/** Một phần tử trong hàng đợi. handler == NULL là tín hiệu dừng worker. */
typedef struct {
    App *app;
    guint16 type;
    char *json;
    ReplyHandler handler;
    NetReply reply;
} Task;

/* ---- Trả kết quả request về main thread ---- */

static gboolean deliver_result(gpointer data) {
    Task *task = data;
    App *app = task->app;

    /* 401 với request cần đăng nhập => phiên đã hết hạn ở server: đăng xuất cục bộ. */
    if (task->reply.status == 401 && app->logged_in &&
        task->type != MSG_LOGIN && task->type != MSG_REGISTER) {
        app_save_session(app, NULL);
        app_set_logged_in(app, FALSE, NULL);
    }

    task->handler(app, &task->reply);

    net_reply_clear(&task->reply);
    g_free(task->json);
    g_free(task);
    return G_SOURCE_REMOVE;
}

/* ---- Chuyển tin push về main thread ---- */

typedef struct {
    App *app;
    guint16 type;
    char *body;
} PushMessage;

static gboolean deliver_push(gpointer data) {
    PushMessage *push = data;
    app_handle_push(push->app, push->type, push->body);
    g_free(push->body);
    g_free(push);
    return G_SOURCE_REMOVE;
}

/* Được net_client gọi TRÊN WORKER THREAD: chỉ sao chép dữ liệu rồi chuyển đi. */
static void on_push(uint16_t type, const char *body, void *user_data) {
    PushMessage *push = g_new0(PushMessage, 1);
    push->app = user_data;
    push->type = type;
    push->body = g_strdup(body ? body : "");
    g_main_context_invoke(NULL, deliver_push, push);
}

/* ---- Vòng lặp worker ---- */

static gpointer worker_main(gpointer data) {
    App *app = data;
    for (;;) {
        /* Chờ tối đa 100 ms; nếu không có việc thì đọc push đang chờ. */
        Task *task = g_async_queue_timeout_pop(app->queue, 100000);
        if (!task) {
            net_client_poll(app->network);
            continue;
        }
        if (!task->handler) { /* tín hiệu dừng */
            g_free(task);
            break;
        }
        task->reply = net_client_request(app->network, task->type, task->json);
        g_main_context_invoke(NULL, deliver_result, task);
    }
    return NULL;
}

void net_worker_start(App *app) {
    app->queue = g_async_queue_new();
    net_client_set_push_handler(app->network, on_push, app);
    app->worker = g_thread_new("tcp-client", worker_main, app);
}

void net_worker_stop(App *app) {
    if (!app->worker) return;
    g_async_queue_push(app->queue, g_new0(Task, 1));
    g_thread_join(app->worker);
    app->worker = NULL;
    g_async_queue_unref(app->queue);
    app->queue = NULL;
}

void net_request(App *app, guint16 type, char *json, ReplyHandler handler) {
    Task *task = g_new0(Task, 1);
    task->app = app;
    task->type = type;
    task->json = json;
    task->handler = handler;
    g_async_queue_push(app->queue, task);
}
