/**
 * @file request.c
 * @brief Worker thread duy nhất được phép dùng socket; kết quả gửi về GTK main thread.
 *
 * Vì sao cần worker thread:
 *   Gửi/nhận TCP là thao tác CHẶN (có thể mất tới 5 giây nếu mạng chậm). Nếu gọi trên
 *   GTK main thread thì cửa sổ "đơ" (không vẽ lại, không bấm được). Vì vậy:
 *     - main thread chỉ xếp Task vào hàng đợi (net_request) rồi làm việc khác;
 *     - một worker thread lấy Task ra, gọi net_client_request() (chặn), rồi chuyển kết
 *       quả về main thread bằng g_main_context_invoke() để callback được sửa widget.
 *   GTK không an toàn đa luồng: chỉ main thread được đụng vào widget.
 *
 * Vì sao chỉ MỘT worker: một kết nối TCP chỉ chở một request tại một thời điểm (gateway
 * chặn request thứ hai khi request trước chưa có phản hồi), nên các request đi lần lượt.
 *
 * Lúc rảnh, worker gọi net_client_poll() mỗi 100 ms để nhận PUSH/PING và tự nối lại.
 */
#include "net/request.h"   /* ReplyHandler, net_request(), net_worker_start/stop(); kéo theo core/app.h. */

#include "net/protocol.h"  /* MSG_LOGIN, MSG_REGISTER để nhận biết 401 nào là phiên hết hạn. */

/** Một phần tử trong hàng đợi. handler == NULL là tín hiệu dừng worker. */
typedef struct {
    App *app;
    guint16 type;           /**< mã thông điệp (MSG_*) */
    char *json;             /**< payload, Task sở hữu và giải phóng */
    ReplyHandler handler;   /**< callback chạy trên main thread khi có kết quả */
    NetReply reply;         /**< worker điền vào sau khi gửi xong */
} Task;

/* ---- Trả kết quả request về main thread ---- */

/*
 * Chạy trên GTK main thread (do g_main_context_invoke đưa tới): gọi callback của
 * người gửi rồi giải phóng Task.
 * Kết quả: G_SOURCE_REMOVE để GLib chỉ gọi hàm này một lần.
 */
static gboolean deliver_result(gpointer data) {
    Task *task = data;
    App *app = task->app;

    /* 401 với request cần đăng nhập => phiên đã hết hạn ở server: đăng xuất cục bộ. */
    if (task->reply.status == 401 && app->logged_in &&
        task->type != MSG_LOGIN && task->type != MSG_REGISTER) {
        app_save_session(app, NULL);
        app_set_logged_in(app, FALSE, NULL);
    }

    task->handler(app, &task->reply);  /* reply chỉ hợp lệ trong lúc callback chạy */

    /* Callback xong thì giải phóng mọi thứ Task sở hữu: body/error của reply, payload, Task. */
    net_reply_clear(&task->reply);
    g_free(task->json);
    g_free(task);
    return G_SOURCE_REMOVE;
}

/* ---- Chuyển tin push về main thread ---- */

/** Một tin push đang trên đường từ worker về main thread. */
typedef struct {
    App *app;
    guint16 type;   /**< mã push, vd PUSH_SEAT_MAP_CHANGED */
    char *body;     /**< bản sao payload JSON */
} PushMessage;

/* Chạy trên main thread: giao tin push cho app_handle_push() rồi giải phóng. */
static gboolean deliver_push(gpointer data) {
    PushMessage *push = data;
    app_handle_push(push->app, push->type, push->body);
    g_free(push->body);
    g_free(push);
    return G_SOURCE_REMOVE;
}

/* Được net_client gọi TRÊN WORKER THREAD: chỉ sao chép dữ liệu rồi chuyển đi.
 * Phải sao chép body vì net_client giải phóng nó ngay sau khi hàm này trả về. */
static void on_push(uint16_t type, const char *body, void *user_data) {
    PushMessage *push = g_new0(PushMessage, 1);
    push->app = user_data;
    push->type = type;
    push->body = g_strdup(body ? body : "");
    g_main_context_invoke(NULL, deliver_push, push);
}

/* ---- Vòng lặp worker ---- */

/*
 * Thân của worker thread: lấy Task khỏi hàng đợi, gửi, chuyển kết quả về main thread.
 * Kết thúc khi gặp Task có handler == NULL (do net_worker_stop gửi).
 */
static gpointer worker_main(gpointer data) {
    App *app = data;
    for (;;) {
        /* Chờ tối đa 100 ms (tham số tính bằng micro giây); không có việc thì đọc push đang chờ. */
        Task *task = g_async_queue_timeout_pop(app->queue, 100000);
        if (!task) {
            net_client_poll(app->network);
            continue;
        }
        if (!task->handler) { /* tín hiệu dừng */
            g_free(task);
            break;
        }
        /* Gửi và CHỜ phản hồi (có thể tới 5 giây/lần đọc). Trong lúc này các Task khác
         * nằm chờ trong hàng đợi, nên request luôn đi tuần tự trên một kết nối. */
        task->reply = net_client_request(app->network, task->type, task->json);
        /* Không giải phóng task ở đây: quyền sở hữu chuyển sang deliver_result trên main thread. */
        g_main_context_invoke(NULL, deliver_result, task);
    }
    return NULL;
}

/* Tạo hàng đợi (GAsyncQueue an toàn đa luồng), đăng ký nhận push, khởi chạy worker. */
void net_worker_start(App *app) {
    app->queue = g_async_queue_new();
    net_client_set_push_handler(app->network, on_push, app);
    app->worker = g_thread_new("tcp-client", worker_main, app);
}

/* Gửi Task rỗng làm tín hiệu dừng, rồi chờ worker kết thúc hẳn (join) trước khi dọn hàng đợi. */
void net_worker_stop(App *app) {
    if (!app->worker) return;
    g_async_queue_push(app->queue, g_new0(Task, 1));   /* handler = NULL: tín hiệu dừng */
    g_thread_join(app->worker);
    app->worker = NULL;
    g_async_queue_unref(app->queue);
    app->queue = NULL;
}

/* Gọi từ main thread: đóng gói Task và xếp vào hàng đợi, trả về ngay không chờ mạng. */
void net_request(App *app, guint16 type, char *json, ReplyHandler handler) {
    Task *task = g_new0(Task, 1);
    task->app = app;
    task->type = type;
    task->json = json;
    task->handler = handler;
    g_async_queue_push(app->queue, task);
}
