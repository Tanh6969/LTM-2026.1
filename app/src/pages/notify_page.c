/**
 * @file notify_page.c
 * @brief Hộp thông báo chuyến bay, toast khi có push, form báo sự cố của admin.
 *
 * Vì sao nhận push rồi vẫn gọi NOTIFY_LIST?
 *   Push chỉ tới được khi TCP đang nối. Server ghi thông báo vào DB trước rồi mới push, nên
 *   DB là nguồn đúng. Push chỉ đóng vai trò "có tin mới, đọc lại đi". Nhờ vậy mất mạng giữa
 *   chừng không làm mất thông báo, và danh sách không bao giờ bị trùng.
 */
#include "pages/notify_page.h"

#include <stdlib.h>

#include "net/protocol.h"
#include "net/request.h"
#include "ui/widgets.h"
#include "util/format.h"
#include "util/json_util.h"

#define TOAST_SECONDS 8

static struct {
    GtkWidget *list, *mark_all;
    GtkWidget *toast, *toast_title, *toast_message;   /* toast là GtkRevealer */
    guint      toast_timer;                           /* id của g_timeout, 0 = không có */
    /* form admin */
    GtkWidget *admin_card, *flight, *action, *reason, *result, *submit;
    GtkWidget *delay_box, *delay, *time_box, *new_time;
} np;

/* Thứ tự khớp với các mục của ô chọn loại sự cố. */
enum { ACTION_DELAY, ACTION_RESCHEDULE, ACTION_CANCEL };
static const char *ACTION_CODES[] = {"delay", "reschedule", "cancel"};

/* ========================================================================= */
/* Danh sách                                                                  */
/* ========================================================================= */

static void set_unread(App *app, gint64 unread) {
    char *text = unread > 0 ? g_strdup_printf("Thông báo (%d)", (int)unread) : g_strdup("Thông báo");
    gtk_button_set_label(GTK_BUTTON(app->nav_notify), text);
    g_free(text);
    gtk_widget_set_sensitive(np.mark_all, unread > 0);
}

static void show_message(const char *text) {
    ui_clear_box(np.list);
    gtk_box_append(GTK_BOX(np.list), ui_label(text, "empty-state"));
}

static GtkWidget *notice_card(JsonObject *item) {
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
    if (n == 0) show_message("Chưa có thông báo nào. Khi chuyến bay của bạn thay đổi, tin sẽ hiện ở đây.");
    else {
        ui_clear_box(np.list);
        for (guint i = 0; i < n; i++)
            gtk_box_append(GTK_BOX(np.list), notice_card(json_array_get_object_element(items, i)));
    }
    set_unread(app, json_int(obj, "unread"));
    if (parser) g_object_unref(parser);
}

void notify_refresh(App *app) {
    gtk_widget_set_visible(np.admin_card, app->logged_in && app->is_admin);
    if (app->logged_in) net_request(app, MSG_NOTIFY_LIST, g_strdup("{}"), on_list_reply);
}

static gboolean hide_toast(gpointer data);

void notify_clear(App *app) {
    /* Toast chứa tin riêng của tài khoản vừa thoát: ẩn ngay, không để người sau nhìn thấy.
     * np.toast còn NULL khi hàm này chạy lúc dựng trang. */
    if (np.toast_timer) g_source_remove(np.toast_timer);
    if (np.toast) hide_toast(NULL);
    set_unread(app, 0);
    show_message("Đăng nhập để nhận thông báo về chuyến bay của bạn.");
    gtk_widget_set_visible(np.admin_card, FALSE);
}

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

static gboolean hide_toast(gpointer data) {
    (void)data;
    np.toast_timer = 0;
    gtk_revealer_set_reveal_child(GTK_REVEALER(np.toast), FALSE);
    return G_SOURCE_REMOVE;
}

static void on_toast_clicked(GtkButton *button, gpointer app) {
    if (np.toast_timer) g_source_remove(np.toast_timer);
    hide_toast(NULL);
    notify_page_open(button, app);
}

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
/* Admin: báo sự cố chuyến bay                                                */
/* ========================================================================= */

static void on_action_changed(GtkDropDown *drop, GParamSpec *spec, gpointer data) {
    (void)spec; (void)data;
    guint action = gtk_drop_down_get_selected(drop);
    gtk_widget_set_visible(np.delay_box, action == ACTION_DELAY);
    gtk_widget_set_visible(np.time_box, action == ACTION_RESCHEDULE);
}

static void show_admin_result(const char *text, gboolean ok) {
    gtk_widget_remove_css_class(np.result, ok ? "form-error" : "form-success");
    gtk_widget_add_css_class(np.result, ok ? "form-success" : "form-error");
    app_set_inline_error(np.result, text);
}

static void on_disrupt_reply(App *app, const NetReply *reply) {
    gtk_widget_set_sensitive(np.submit, TRUE);
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        show_admin_result(msg, FALSE);
        g_free(msg);
        return;
    }
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    char *when = fmt_time(json_str(obj, "departureTime"), "%H:%M %d/%m/%Y");
    char *msg = g_strdup_printf("Đã cập nhật chuyến %s (giờ khởi hành: %s). Đã tạo thông báo cho %d đơn đặt chỗ.",
                                json_str(obj, "flightNumber"), when, (int)json_int(obj, "notified"));
    show_admin_result(msg, TRUE);
    app_set_status(app, msg);
    g_free(msg);
    g_free(when);
    if (parser) g_object_unref(parser);
}

static void send_disruption(App *app) {
    guint action = gtk_drop_down_get_selected(GTK_DROP_DOWN(np.action));
    JsonBuilder *b = json_begin();
    json_add_str(b, "flightNumber", gtk_editable_get_text(GTK_EDITABLE(np.flight)));
    json_add_str(b, "action", ACTION_CODES[action < G_N_ELEMENTS(ACTION_CODES) ? action : 0]);
    if (action == ACTION_DELAY)
        json_add_int(b, "delayMinutes", gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(np.delay)));
    if (action == ACTION_RESCHEDULE)
        json_add_str(b, "newDeparture", gtk_editable_get_text(GTK_EDITABLE(np.new_time)));
    json_add_str(b, "reason", gtk_editable_get_text(GTK_EDITABLE(np.reason)));
    /* Khóa nút tới khi có phản hồi: bấm hai lần sẽ cộng giờ trễ hai lần. */
    gtk_widget_set_sensitive(np.submit, FALSE);
    net_request(app, MSG_ADMIN_FLIGHT_DISRUPT, json_finish(b), on_disrupt_reply);
}

static void on_cancel_confirmed(GObject *source, GAsyncResult *result, gpointer app) {
    if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL) == 1) send_disruption(app);
}

static void on_disrupt_clicked(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    const char *flight = gtk_editable_get_text(GTK_EDITABLE(np.flight));
    if (!*flight) {
        show_admin_result("Nhập số hiệu chuyến bay.", FALSE);
        return;
    }
    if (gtk_drop_down_get_selected(GTK_DROP_DOWN(np.action)) != ACTION_CANCEL) {
        send_disruption(app);
        return;
    }
    /* Hủy chuyến không hoàn tác được nên hỏi lại. */
    GtkAlertDialog *dialog = gtk_alert_dialog_new("Hủy chuyến %s?", flight);
    gtk_alert_dialog_set_detail(dialog, "Mọi hành khách của chuyến sẽ nhận thông báo. Không thể hoàn tác.");
    gtk_alert_dialog_set_buttons(dialog, (const char *const[]){"Quay lại", "Hủy chuyến", NULL});
    gtk_alert_dialog_set_cancel_button(dialog, 0);
    gtk_alert_dialog_choose(dialog, GTK_WINDOW(app->window), NULL, on_cancel_confirmed, app);
    g_object_unref(dialog);
}

static GtkWidget *build_admin_card(App *app) {
    GtkWidget *card = ui_card("content-card", 12);
    gtk_box_append(GTK_BOX(card), ui_label("Quản trị: báo sự cố chuyến bay", "card-title"));
    gtk_box_append(GTK_BOX(card), ui_label("Khách đang mở app nhận tin ngay; khách khác đọc lại khi đăng nhập và nhận SMS mô phỏng.", "muted"));

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    ui_field(row, "SỐ HIỆU CHUYẾN", "Ví dụ VN201-1205", &np.flight, FALSE);
    GtkWidget *action_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(action_box), ui_label("LOẠI SỰ CỐ", "field-caption"));
    np.action = gtk_drop_down_new_from_strings((const char *const[]){"Trễ chuyến", "Đổi giờ bay", "Hủy chuyến", NULL});
    gtk_widget_add_css_class(np.action, "form-dropdown");
    gtk_box_append(GTK_BOX(action_box), np.action);
    gtk_box_append(GTK_BOX(row), action_box);

    np.delay_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(np.delay_box), ui_label("SỐ PHÚT TRỄ", "field-caption"));
    np.delay = gtk_spin_button_new_with_range(1, 1440, 5);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(np.delay), 60);
    gtk_box_append(GTK_BOX(np.delay_box), np.delay);
    gtk_box_append(GTK_BOX(row), np.delay_box);
    np.time_box = ui_field(row, "GIỜ KHỞI HÀNH MỚI (VIỆT NAM)", "YYYY-MM-DD HH:MM", &np.new_time, FALSE);
    gtk_widget_set_visible(np.time_box, FALSE);
    gtk_box_append(GTK_BOX(card), row);
    g_signal_connect(np.action, "notify::selected", G_CALLBACK(on_action_changed), NULL);

    ui_field(card, "LÝ DO (KHÔNG BẮT BUỘC)", "Ví dụ: thời tiết xấu", &np.reason, FALSE);
    gtk_entry_set_max_length(GTK_ENTRY(np.reason), 300);
    np.result = ui_label("", NULL);
    gtk_widget_set_visible(np.result, FALSE);
    gtk_box_append(GTK_BOX(card), np.result);
    np.submit = ui_button("Cập nhật và thông báo", "primary-button", G_CALLBACK(on_disrupt_clicked), app);
    gtk_widget_set_halign(np.submit, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(card), np.submit);
    return card;
}

/* ========================================================================= */
/* Dựng trang                                                                 */
/* ========================================================================= */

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

    np.admin_card = build_admin_card(app);
    gtk_box_append(GTK_BOX(page), np.admin_card);
    np.list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_box_append(GTK_BOX(page), np.list);
    notify_clear(app);
    return scroll;
}
