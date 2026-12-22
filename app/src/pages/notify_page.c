/**
 * @file notify_page.c
 * @brief Hộp thông báo chuyến bay, toast khi có push, form báo sự cố của admin.
 *
 * Vì sao nhận push rồi vẫn gọi NOTIFY_LIST?
 *   Push chỉ tới được khi TCP đang nối. Server ghi thông báo vào DB trước rồi mới push, nên
 *   DB là nguồn đúng. Push chỉ đóng vai trò "có tin mới, đọc lại đi". Nhờ vậy mất mạng giữa
 *   chừng không làm mất thông báo, và danh sách không bao giờ bị trùng.
 *
 * Luồng khi admin báo sự cố một chuyến:
 *   admin bấm "Cập nhật và thông báo" → MSG_ADMIN_FLIGHT_DISRUPT
 *   → server cập nhật chuyến, ghi thông báo cho từng đơn, PUSH_FLIGHT_NOTICE tới khách online
 *   → app khách: app_handle_push → notify_on_push → hiện toast + gọi MSG_NOTIFY_LIST
 *   → danh sách và số "Thông báo (n)" trên menu được cập nhật.
 *
 * Các request: MSG_NOTIFY_LIST {} → {data:[{title,message,pnr,createdAt,isRead}], unread};
 *              MSG_NOTIFY_MARK_READ {} (đánh dấu tất cả đã đọc);
 *              MSG_ADMIN_FLIGHT_DISRUPT {flightNumber, action, delayMinutes|newDeparture, reason}.
 */
#include "pages/notify_page.h"  /* notify_page_new/open, notify_refresh/clear, notify_on_push, notify_wrap_with_toast */

#include <stdlib.h>             /* hiện chưa dùng hàm nào trực tiếp */

#include "net/protocol.h"       /* MSG_NOTIFY_LIST, MSG_NOTIFY_MARK_READ, MSG_ADMIN_FLIGHT_DISRUPT */
#include "net/request.h"        /* net_request */
#include "ui/widgets.h"         /* ui_card, ui_label, ui_field, ui_button, ui_spacer, ui_clear_box */
#include "util/format.h"        /* fmt_time, fmt_reply_error */
#include "util/json_util.h"     /* json_begin/add_str/add_int/finish, json_parse_object, json_str/int/arr */

#define TOAST_SECONDS 8         /* toast tự ẩn sau 8 giây */

/* Widget + trạng thái của trang thông báo (np = notify page). */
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
    if (n == 0) show_message("Chưa có thông báo nào. Khi chuyến bay của bạn thay đổi, tin sẽ hiện ở đây.");
    else {
        ui_clear_box(np.list);
        for (guint i = 0; i < n; i++)
            gtk_box_append(GTK_BOX(np.list), notice_card(json_array_get_object_element(items, i)));
    }
    set_unread(app, json_int(obj, "unread"));
    if (parser) g_object_unref(parser);
}

/* Tải lại hộp thông báo từ server (gọi khi đăng nhập, khi có push, khi mở trang, sau
 * khi đánh dấu đã đọc). Đồng thời ẩn/hiện form quản trị theo quyền hiện tại. */
void notify_refresh(App *app) {
    gtk_widget_set_visible(np.admin_card, app->logged_in && app->is_admin);
    if (app->logged_in) net_request(app, MSG_NOTIFY_LIST, g_strdup("{}"), on_list_reply);
}

static gboolean hide_toast(gpointer data);  /* khai báo trước: định nghĩa ở phần Toast bên dưới */

/* Đưa trang về trạng thái "chưa đăng nhập": ẩn toast, xóa số đếm, xóa danh sách, ẩn form admin. */
void notify_clear(App *app) {
    /* Toast chứa tin riêng của tài khoản vừa thoát: ẩn ngay, không để người sau nhìn thấy.
     * np.toast còn NULL khi hàm này chạy lúc dựng trang. */
    if (np.toast_timer) g_source_remove(np.toast_timer);
    if (np.toast) hide_toast(NULL);
    set_unread(app, 0);
    show_message("Đăng nhập để nhận thông báo về chuyến bay của bạn.");
    gtk_widget_set_visible(np.admin_card, FALSE);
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
/* Admin: báo sự cố chuyến bay                                                */
/* ========================================================================= */

/* Đổi loại sự cố: chỉ hiện ô liên quan (trễ → số phút; đổi giờ → giờ mới; hủy → không ô nào). */
static void on_action_changed(GtkDropDown *drop, GParamSpec *spec, gpointer data) {
    (void)spec; (void)data;
    guint action = gtk_drop_down_get_selected(drop);
    gtk_widget_set_visible(np.delay_box, action == ACTION_DELAY);
    gtk_widget_set_visible(np.time_box, action == ACTION_RESCHEDULE);
}

/* Hiện kết quả trong form admin, đổi màu theo ok (xanh) / lỗi (đỏ) bằng cách đổi lớp CSS. */
static void show_admin_result(const char *text, gboolean ok) {
    gtk_widget_remove_css_class(np.result, ok ? "form-error" : "form-success");
    gtk_widget_add_css_class(np.result, ok ? "form-success" : "form-error");
    app_set_inline_error(np.result, text);
}

/* Kết quả báo sự cố: mở lại nút; thành công thì báo giờ khởi hành mới và số đơn đã được
 * tạo thông báo ("notified"). */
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

/*
 * Dựng và gửi MSG_ADMIN_FLIGHT_DISRUPT. Chỉ gửi trường phụ phù hợp loại sự cố:
 *   delay      → delayMinutes (số nguyên, 1..1440)
 *   reschedule → newDeparture ("YYYY-MM-DD HH:MM" giờ Việt Nam)
 *   cancel     → không có trường phụ
 */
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

/* Kết quả hộp thoại xác nhận hủy chuyến: chỉ số nút 1 = "Hủy chuyến" thì mới gửi. */
static void on_cancel_confirmed(GObject *source, GAsyncResult *result, gpointer app) {
    if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL) == 1) send_disruption(app);
}

/* Nút "Cập nhật và thông báo": kiểm tra có số hiệu chuyến; trễ/đổi giờ gửi ngay, hủy
 * chuyến thì hỏi xác nhận trước (hộp thoại bất đồng bộ). */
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
    gtk_alert_dialog_set_cancel_button(dialog, 0);  /* Esc / đóng hộp thoại = "Quay lại". */
    gtk_alert_dialog_choose(dialog, GTK_WINDOW(app->window), NULL, on_cancel_confirmed, app);
    g_object_unref(dialog);
}

/*
 * Dựng thẻ "Quản trị: báo sự cố chuyến bay" (chỉ hiện với tài khoản admin):
 *   [Số hiệu chuyến] [Loại sự cố] [Số phút trễ | Giờ khởi hành mới]
 *   [Lý do] → nhãn kết quả → nút gửi.
 */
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
    /* 1..1440 phút (tối đa 1 ngày) khớp kiểm tra INVALID_DELAY của server; bước 5 phút. */
    np.delay = gtk_spin_button_new_with_range(1, 1440, 5);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(np.delay), 60);
    gtk_box_append(GTK_BOX(np.delay_box), np.delay);
    gtk_box_append(GTK_BOX(row), np.delay_box);
    np.time_box = ui_field(row, "GIỜ KHỞI HÀNH MỚI (VIỆT NAM)", "YYYY-MM-DD HH:MM", &np.new_time, FALSE);
    gtk_widget_set_visible(np.time_box, FALSE);
    gtk_box_append(GTK_BOX(card), row);
    /* GtkDropDown không có tín hiệu "changed": theo dõi thay đổi thuộc tính "selected". */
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

/*
 * Dựng trang Thông báo một lần lúc khởi động: tiêu đề + nút "Đánh dấu đã đọc tất cả",
 * thẻ admin (ẩn), danh sách thông báo. Kết thúc bằng notify_clear để vào trạng thái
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

    np.admin_card = build_admin_card(app);
    gtk_box_append(GTK_BOX(page), np.admin_card);
    np.list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_box_append(GTK_BOX(page), np.list);
    notify_clear(app);
    return scroll;
}
