/**
 * @file notify_page.c
 * @brief Hộp thông báo của tài khoản và toast khi có push.
 *
 * Thông báo do server tự tạo, chỉ có hai loại:
 *   - Thanh toán thành công (ngay khi PAYMENT_PAY xong);
 *   - Chuyến bay sắp khởi hành, trước giờ bay 40 phút (bộ lập lịch chạy mỗi phút).
 *
 * Vì sao nhận push rồi vẫn gọi NOTIFY_LIST?
 *   Push chỉ tới được khi TCP đang nối. Server ghi thông báo vào DB trước rồi mới push, nên
 *   DB là nguồn đúng. Push chỉ đóng vai trò "có tin mới, đọc lại đi". Nhờ vậy mất mạng giữa
 *   chừng không làm mất thông báo, và danh sách không bao giờ bị trùng.
 *
 * Luồng: server ghi thông báo → PUSH_FLIGHT_NOTICE tới khách online
 *   → app_handle_push → notify_on_push → hiện toast + gọi MSG_NOTIFY_LIST
 *   → danh sách và số "Thông báo (n)" trên menu được cập nhật.
 *
 * Các request: MSG_NOTIFY_LIST {} → {data:[{title,message,pnr,createdAt,isRead}], unread};
 *              MSG_NOTIFY_MARK_READ {} (đánh dấu tất cả đã đọc).
 */
#include "pages/notify_page.h"  /* notify_page_new/open, notify_refresh/clear, notify_on_push, notify_wrap_with_toast */

#include "net/protocol.h"       /* MSG_NOTIFY_LIST, MSG_NOTIFY_MARK_READ */
#include "net/request.h"        /* net_request */
#include "ui/widgets.h"         /* ui_card, ui_label, ui_button, ui_spacer, ui_clear_box */
#include "util/format.h"        /* fmt_time, fmt_reply_error */
#include "util/json_util.h"     /* json_parse_object, json_str/int/arr */

#define TOAST_SECONDS 8         /* toast tự ẩn sau 8 giây */

/* Widget + trạng thái của trang thông báo (np = notify page). */
static struct {
    GtkWidget *list, *mark_all;
    GtkWidget *toast, *toast_title, *toast_message;   /* toast là GtkRevealer */
    guint      toast_timer;                           /* id của g_timeout, 0 = không có */
} np;

/* ========================================================================= */
/* Danh sách                                                                  */
/* ========================================================================= */

/* Cập nhật nhãn nút menu "Thông báo (n)" và chỉ bật "Đánh dấu đã đọc" khi còn tin chưa đọc. */
static void set_unread(App *app, gint64 unread) {
    char *text = unread > 0 ? g_strdup_printf("Thông báo (%d)", (int)unread) : g_strdup("Thông báo");
    gtk_button_set_label(GTK_BUTTON(app->nav_notify), text);
    g_free(text);
    gtk_widget_set_sensitive(np.mark_all, unread > 0);
}

/* Thay cả danh sách bằng một dòng chữ (trạng thái rỗng, chưa đăng nhập, hoặc lỗi). */
static void show_message(const char *text) {
    ui_clear_box(np.list);
    gtk_box_append(GTK_BOX(np.list), ui_label(text, "empty-state"));
}

/* Thẻ một thông báo: tiêu đề (+ chip "Mới" nếu chưa đọc), nội dung, thời gian · mã đặt chỗ. */
static GtkWidget *notice_card(JsonObject *item) {
    /* Thiếu "isRead" thì coi như đã đọc (mặc định TRUE) để không tô nhầm. */
    gboolean unread = !json_object_get_boolean_member_with_default(item, "isRead", TRUE);
    GtkWidget *card = ui_card("content-card", 6);
    if (unread) gtk_widget_add_css_class(card, "notice-unread");

    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *title = ui_label(json_str(item, "title"), "card-title");
    gtk_widget_set_hexpand(title, TRUE);
    gtk_box_append(GTK_BOX(head), title);
    if (unread) {
        GtkWidget *chip = ui_label("Mới", "chip-warning");
        gtk_widget_set_valign(chip, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(head), chip);
    }
    gtk_box_append(GTK_BOX(card), head);
    gtk_box_append(GTK_BOX(card), ui_label(json_str(item, "message"), NULL));

    char *when = fmt_time(json_str(item, "createdAt"), "%H:%M %d/%m/%Y");
    const char *pnr = json_str(item, "pnr");
    char *foot = *pnr ? g_strdup_printf("%s  ·  Mã đặt chỗ %s", when, pnr) : g_strdup(when);
    gtk_box_append(GTK_BOX(card), ui_label(foot, "muted"));
    g_free(foot);
    g_free(when);
    return card;
}

/* Nhận MSG_NOTIFY_LIST: dựng lại danh sách và cập nhật số chưa đọc. */
static void on_list_reply(App *app, const NetReply *reply) {
    if (!app->logged_in) return;   /* đã đăng xuất trong lúc chờ phản hồi */
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        show_message(msg);
        g_free(msg);
        return;
    }
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    JsonArray *items = json_arr(obj, "data");
    guint n = items ? json_array_get_length(items) : 0;
    if (n == 0) show_message("Chưa có thông báo nào. Tin thanh toán và nhắc giờ bay sẽ hiện ở đây.");
    else {
        ui_clear_box(np.list);
        for (guint i = 0; i < n; i++)
            gtk_box_append(GTK_BOX(np.list), notice_card(json_array_get_object_element(items, i)));
    }
    set_unread(app, json_int(obj, "unread"));
    if (parser) g_object_unref(parser);
}

/* Tải lại hộp thông báo từ server (gọi khi đăng nhập, khi có push, khi mở trang, sau
 * khi đánh dấu đã đọc). */
void notify_refresh(App *app) {
    if (app->logged_in) net_request(app, MSG_NOTIFY_LIST, g_strdup("{}"), on_list_reply);
}

static gboolean hide_toast(gpointer data);  /* khai báo trước: định nghĩa ở phần Toast bên dưới */

/* Đưa trang về trạng thái "chưa đăng nhập": ẩn toast, xóa số đếm, xóa danh sách. */
void notify_clear(App *app) {
    /* Toast chứa tin riêng của tài khoản vừa thoát: ẩn ngay, không để người sau nhìn thấy.
     * np.toast còn NULL khi hàm này chạy lúc dựng trang. */
    if (np.toast_timer) g_source_remove(np.toast_timer);
    if (np.toast) hide_toast(NULL);
    set_unread(app, 0);
    show_message("Đăng nhập để nhận thông báo về chuyến bay của bạn.");
}

/* Kết quả "đánh dấu đã đọc tất cả": thành công thì tải lại để bỏ chip "Mới" và số đếm. */
static void on_marked(App *app, const NetReply *reply) {
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        app_set_status(app, msg);
        g_free(msg);
        return;
    }
    notify_refresh(app);
}

static void on_mark_all(GtkButton *button, gpointer app) {
    (void)button;
    net_request(app, MSG_NOTIFY_MARK_READ, g_strdup("{}"), on_marked);
}

/* Nút "Thông báo" trên menu (và khi bấm vào toast): mở trang và tải danh sách mới nhất. */
void notify_page_open(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    app_show_page(app, PAGE_NOTIFY);
    if (app->logged_in) notify_refresh(app);
    else notify_clear(app);
}

/* ========================================================================= */
/* Toast                                                                      */
/* ========================================================================= */

/* Ẩn toast (thu lên). Vừa là callback của timer (trả REMOVE để chạy một lần) vừa được gọi
 * trực tiếp; luôn đặt toast_timer = 0 vì nguồn timer đã hết hiệu lực hoặc đã bị gỡ. */
static gboolean hide_toast(gpointer data) {
    (void)data;
    np.toast_timer = 0;
    gtk_revealer_set_reveal_child(GTK_REVEALER(np.toast), FALSE);
    return G_SOURCE_REMOVE;
}

/* Bấm vào toast: ẩn toast và mở trang Thông báo. */
static void on_toast_clicked(GtkButton *button, gpointer app) {
    if (np.toast_timer) g_source_remove(np.toast_timer);
    hide_toast(NULL);
    notify_page_open(button, app);
}

/*
 * Có PUSH_FLIGHT_NOTICE (từ app_handle_push): hiện toast trượt xuống ở góc phải trên,
 * ghi tiêu đề lên thanh trạng thái, rồi tải lại danh sách từ server (DB là nguồn đúng).
 */
void notify_on_push(App *app, const char *title, const char *message) {
    if (!app->logged_in) return;   /* push đến muộn, ngay sau khi đăng xuất */
    gtk_label_set_text(GTK_LABEL(np.toast_title), title);
    gtk_label_set_text(GTK_LABEL(np.toast_message), message);
    gtk_revealer_set_reveal_child(GTK_REVEALER(np.toast), TRUE);
    /* Tin mới tới khi toast cũ còn hiện: đếm lại từ đầu. */
    if (np.toast_timer) g_source_remove(np.toast_timer);
    np.toast_timer = g_timeout_add_seconds(TOAST_SECONDS, hide_toast, NULL);
    app_set_status(app, title);
    notify_refresh(app);
}

/*
 * Bọc toàn bộ nội dung cửa sổ (@p content) trong GtkOverlay để toast nổi lên trên mọi trang.
 * Toast = GtkRevealer (ẩn/hiện có hiệu ứng) chứa một nút bấm được, neo góc phải trên,
 * cách đỉnh 84 px để không che header. main.c gọi hàm này một lần khi dựng cửa sổ.
 */
GtkWidget *notify_wrap_with_toast(App *app, GtkWidget *content) {
    GtkWidget *overlay = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(overlay), content);

    np.toast = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(np.toast), ui_animations_enabled()
        ? GTK_REVEALER_TRANSITION_TYPE_SLIDE_DOWN : GTK_REVEALER_TRANSITION_TYPE_NONE);
    gtk_widget_set_halign(np.toast, GTK_ALIGN_END);
    gtk_widget_set_valign(np.toast, GTK_ALIGN_START);
    gtk_widget_set_margin_top(np.toast, 84);
    gtk_widget_set_margin_end(np.toast, 20);

    GtkWidget *button = gtk_button_new();
    gtk_widget_add_css_class(button, "toast");
    gtk_widget_set_tooltip_text(button, "Mở trang Thông báo");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_size_request(box, 340, -1);
    np.toast_title = ui_label("", "toast-title");
    np.toast_message = ui_label("", "toast-message");
    gtk_label_set_max_width_chars(GTK_LABEL(np.toast_message), 46);
    gtk_box_append(GTK_BOX(box), np.toast_title);
    gtk_box_append(GTK_BOX(box), np.toast_message);
    gtk_button_set_child(GTK_BUTTON(button), box);
    g_signal_connect(button, "clicked", G_CALLBACK(on_toast_clicked), app);
    gtk_revealer_set_child(GTK_REVEALER(np.toast), button);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), np.toast);
    return overlay;
}

/* ========================================================================= */
/* Dựng trang                                                                 */
/* ========================================================================= */

/*
 * Dựng trang Thông báo một lần lúc khởi động: tiêu đề + nút "Đánh dấu đã đọc tất cả",
 * danh sách thông báo. Kết thúc bằng notify_clear để vào trạng thái
 * "chưa đăng nhập" (np.toast lúc này còn NULL vì toast được tạo sau trong main.c).
 */
GtkWidget *notify_page_new(App *app) {
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *page = ui_card("section", 14);
    gtk_widget_set_size_request(page, 860, -1);
    gtk_widget_set_halign(page, GTK_ALIGN_CENTER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), page);

    gtk_box_append(GTK_BOX(page), ui_label("CHUYẾN BAY CỦA BẠN", "section-kicker"));
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_append(GTK_BOX(head), ui_label("Thông báo", "section-title"));
    gtk_box_append(GTK_BOX(head), ui_spacer());
    np.mark_all = ui_button("Đánh dấu đã đọc tất cả", "secondary-button", G_CALLBACK(on_mark_all), app);
    gtk_widget_set_valign(np.mark_all, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(head), np.mark_all);
    gtk_box_append(GTK_BOX(page), head);

    np.list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_box_append(GTK_BOX(page), np.list);
    notify_clear(app);
    return scroll;
}
