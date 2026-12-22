/**
 * @file step_payment.c
 * @brief Bước 4 — Thanh toán MÔ PHỎNG (PAYMENT_PAY).
 *
 * Theo ghi chú của giảng viên: thanh toán là giả lập giữa client và server, KHÔNG nhập thẻ
 * thật/CVV. Người dùng chọn một thẻ thử nghiệm (server kiểm tra Luhn và có thẻ cố tình bị từ
 * chối để thử luồng lỗi) hoặc một ví điện tử mô phỏng.
 *
 * An toàn khi mạng chập chờn: PAYMENT_PAY là idempotent ở server — gửi lại cho đơn đã thanh
 * toán chỉ trả lại kết quả cũ, không tạo giao dịch thứ hai. Vì vậy khi mất phản hồi, người
 * dùng cứ bấm "Thanh toán" lại để biết kết quả.
 *
 * Luồng của bước:
 *   enter  → hiện PNR, bật đồng hồ đếm ngược tới hold_expires (cập nhật mỗi giây)
 *   bấm Thanh toán → gửi PAYMENT_PAY {pnr, email, method, testCard | wallet}
 *     ├─ thành công   → g_booking.paid = TRUE, chuyển bước 5 (Hoàn tất)
 *     ├─ lỗi server   → hiện lỗi; nếu BOOKING_EXPIRED thì hiện khung "hết thời gian giữ ghế"
 *     └─ lỗi mạng     → nhắc bấm lại (an toàn nhờ idempotent)
 *   "Đổi ghế" / hết giờ → nhả ghế (BOOKING_RELEASE) và quay lại bước 3
 */
#include "booking/booking_steps.h"  /* g_booking, booking_go, booking_release_hold, step_done_show */

#include <string.h>                 /* strcmp: so mã lỗi BOOKING_EXPIRED */

#include "net/protocol.h"           /* MSG_PAYMENT_PAY */
#include "net/request.h"            /* net_request: gửi thanh toán qua worker thread */
#include "ui/widgets.h"             /* ui_card, ui_label, ui_button, ui_spacer */
#include "util/format.h"            /* fmt_money, fmt_reply_error, reply_error_code */
#include "util/json_util.h"         /* json_begin/add_str/finish, json_parse_object, json_int */

/* Thẻ thử nghiệm theo quy ước của các cổng thanh toán (không phải thẻ thật). */
/* Hai mảng song song: CARD_NUMBERS[i] là số gửi lên server, CARD_LABELS[i] là chữ hiện
 * trong danh sách chọn. Mảng nhãn kết thúc bằng NULL theo yêu cầu của
 * gtk_drop_down_new_from_strings. Hai thẻ cuối được server cố tình từ chối để thử luồng lỗi. */
static const char *CARD_NUMBERS[] = {"4242424242424242", "5555555555554444", "4000000000000002", "4000000000009995"};
static const char *CARD_LABELS[] = {
    "Visa •••• 4242 — giao dịch thành công",
    "Mastercard •••• 4444 — giao dịch thành công",
    "Visa •••• 0002 — ngân hàng từ chối",
    "Visa •••• 9995 — không đủ số dư",
    NULL};
/* Tương tự cho ví điện tử: mã gửi server / nhãn hiển thị. Ví mô phỏng luôn thành công. */
static const char *WALLET_CODES[] = {"momo", "zalopay", "vnpay"};
static const char *WALLET_LABELS[] = {"Ví MoMo", "ZaloPay", "VNPay", NULL};

/* Widget và trạng thái của bước 4 (s4 = step 4). */
static struct {
    GtkWidget *pnr, *timer, *timer_box;      /* nhãn mã đặt chỗ, nhãn "mm:ss", hộp đồng hồ */
    /* use_card/use_wallet: hai nút chọn phương thức (cùng nhóm radio);
     * card_select/wallet_select: danh sách thả xuống thẻ / ví */
    GtkWidget *use_card, *use_wallet, *card_select, *wallet_select;
    GtkWidget *agree, *error, *pay, *back;   /* ô đồng ý, nhãn lỗi, nút Thanh toán, nút Đổi ghế */
    GtkWidget *expired_box;                  /* khung báo hết giờ giữ ghế (ẩn mặc định) */
    guint tick;                              /* id nguồn g_timeout của đồng hồ; 0 = không chạy */
    gboolean paying;                         /* đang chờ phản hồi PAYMENT_PAY: chặn bấm lần hai */
} s4;

/* ========================================================================= */
/* Đồng hồ giữ ghế                                                            */
/* ========================================================================= */

/* Hết thời gian giữ ghế: hiện khung báo hết hạn (có nút "Chọn lại ghế"), ẩn đồng hồ và
 * khóa nút Thanh toán vì server chắc chắn sẽ từ chối. */
static void show_expired(void) {
    gtk_widget_set_visible(s4.expired_box, TRUE);
    gtk_widget_set_visible(s4.timer_box, FALSE);
    gtk_widget_set_sensitive(s4.pay, FALSE);
}

/* Số giây còn lại của thời gian giữ ghế (âm = đã hết). */
static gint64 seconds_left(void) {
    /* hold_expires do server trả về (ISO-8601 có múi giờ), so với giờ UTC hiện tại của máy. */
    GDateTime *expires = g_date_time_new_from_iso8601(g_booking.hold_expires, NULL);
    if (!expires) return 0;  /* Không đọc được thời hạn: coi như đã hết để không cho trả tiền mù. */
    GDateTime *now = g_date_time_new_now_utc();
    /* difference trả micro giây; chia G_TIME_SPAN_SECOND (1.000.000) để ra giây. */
    gint64 left = g_date_time_difference(expires, now) / G_TIME_SPAN_SECOND;
    g_date_time_unref(now);
    g_date_time_unref(expires);
    return left;
}

/*
 * Chạy mỗi giây (g_timeout_add_seconds) để cập nhật đồng hồ "mm:ss".
 * Tính lại từ hold_expires mỗi lần thay vì trừ dần một biến đếm, nên không bị lệch khi
 * timer bị trễ (máy bận, cửa sổ bị kéo...).
 * Kết quả: G_SOURCE_CONTINUE để chạy tiếp; G_SOURCE_REMOVE khi hết giờ (GLib tự hủy nguồn).
 */
static gboolean on_tick(gpointer data) {
    (void)data;
    gint64 left = seconds_left();
    if (left <= 0) {
        /* Nguồn sắp bị GLib gỡ do trả REMOVE, chỉ cần quên id (không gọi g_source_remove). */
        s4.tick = 0;
        show_expired();
        return G_SOURCE_REMOVE;
    }
    char *text = g_strdup_printf("%02d:%02d", (int)(left / 60), (int)(left % 60));
    gtk_label_set_text(GTK_LABEL(s4.timer), text);
    g_free(text);
    /* Dưới 1 phút: đổi màu đồng hồ (lớp CSS "timer-urgent") để nhắc người dùng. */
    if (left < 60) gtk_widget_add_css_class(s4.timer_box, "timer-urgent");
    else gtk_widget_remove_css_class(s4.timer_box, "timer-urgent");
    return G_SOURCE_CONTINUE;
}

/* Dừng đồng hồ nếu đang chạy. Gọi trước khi bật lại, khi thanh toán xong và khi rời bước,
 * để không có hai timer cùng chạy hoặc timer chạy ngầm sau khi rời trang. */
static void stop_timer(void) {
    if (s4.tick) {
        g_source_remove(s4.tick);
        s4.tick = 0;
    }
}

/* ========================================================================= */
/* Thanh toán                                                                 */
/* ========================================================================= */

/*
 * Bật/tắt trạng thái "đang thanh toán": khóa nút Thanh toán và Đổi ghế trong lúc chờ phản
 * hồi để người dùng không gửi hai lần hoặc nhả ghế giữa chừng. Tắt thì trả nhãn nút về
 * "Thanh toán <tổng tiền>".
 */
static void set_paying(gboolean on) {
    s4.paying = on;
    gtk_widget_set_sensitive(s4.pay, !on);
    gtk_widget_set_sensitive(s4.back, !on);
    if (on) {
        gtk_button_set_label(GTK_BUTTON(s4.pay), "Đang xử lý thanh toán...");
    } else {
        char *money = fmt_money(g_booking.total_amount);
        char *label = g_strdup_printf("Thanh toán %s", money);
        gtk_button_set_label(GTK_BUTTON(s4.pay), label);
        g_free(label);
        g_free(money);
    }
}

/*
 * Nhận phản hồi PAYMENT_PAY (main thread). Ba trường hợp:
 *   - lỗi mạng: không biết server đã trừ tiền chưa → nhắc bấm lại (server idempotent);
 *   - status != 0: hiện lỗi đã dịch; BOOKING_EXPIRED thì chuyển sang giao diện hết hạn;
 *   - thành công: body là tóm tắt đơn đã thanh toán → đánh dấu paid, sang bước 5.
 */
static void on_pay_reply(App *app, const NetReply *reply) {
    set_paying(FALSE);
    if (reply->error) {
        app_set_inline_error(s4.error, "Mất kết nối khi đang thanh toán nên chưa rõ kết quả. Hãy bấm Thanh toán lại để kiểm tra — "
                                       "hệ thống không thu tiền hai lần cho cùng một mã đặt chỗ.");
        return;
    }
    if (reply->status) {
        char *msg = fmt_reply_error(reply);
        char *code = reply_error_code(reply);
        app_set_inline_error(s4.error, msg);
        app_set_status(app, msg);
        if (strcmp(code, "BOOKING_EXPIRED") == 0) {
            stop_timer();
            show_expired();
        }
        g_free(code);
        g_free(msg);
        return;
    }

    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    /* Ghế đã chốt: không còn "giữ" nữa, booking_release_hold sẽ không nhả đơn này. */
    g_booking.paid = TRUE;
    g_booking.holding = FALSE;
    /* Lấy tổng tiền chính thức của server nếu có (dùng cho tóm tắt và vé). */
    if (json_int(obj, "totalAmount") > 0) g_booking.total_amount = json_int(obj, "totalAmount");
    stop_timer();
    /* Dựng bước 5 từ obj TRƯỚC khi unref parser (obj trỏ vào cây JSON của parser). */
    step_done_show(app, obj);
    booking_go(app, STEP_DONE);
    if (parser) g_object_unref(parser);

    char *status = g_strdup_printf("Thanh toán thành công. Mã đặt chỗ của bạn: %s", g_booking.pnr);
    app_set_status(app, status);
    g_free(status);
}

/*
 * Nút "Thanh toán": kiểm tra đã tick đồng ý điều kiện vé, dựng payload theo phương thức
 * đang chọn rồi gửi PAYMENT_PAY. Payload:
 *   thẻ: {"pnr","email","method":"card","testCard":"4242..."}
 *   ví : {"pnr","email","method":"ewallet","wallet":"momo"}
 * pnr + email dùng để server xác định đơn (đơn có thể đặt khi chưa đăng nhập).
 */
static void on_pay(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    if (s4.paying) return;  /* Đang chờ phản hồi lần trước: bỏ qua cú bấm này. */
    if (!gtk_check_button_get_active(GTK_CHECK_BUTTON(s4.agree))) {
        app_set_inline_error(s4.error, "Vui lòng đồng ý với điều kiện vé trước khi thanh toán.");
        return;
    }
    app_set_inline_error(s4.error, NULL);

    JsonBuilder *b = json_begin();
    json_add_str(b, "pnr", g_booking.pnr);
    json_add_str(b, "email", g_booking.contact_email);
    if (gtk_check_button_get_active(GTK_CHECK_BUTTON(s4.use_card))) {
        guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(s4.card_select));
        /* MIN chặn chỉ số vượt mảng (vd. GTK_INVALID_LIST_POSITION khi chưa chọn gì). */
        json_add_str(b, "method", "card");
        json_add_str(b, "testCard", CARD_NUMBERS[MIN(i, G_N_ELEMENTS(CARD_NUMBERS) - 1)]);
    } else {
        guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(s4.wallet_select));
        json_add_str(b, "method", "ewallet");
        json_add_str(b, "wallet", WALLET_CODES[MIN(i, G_N_ELEMENTS(WALLET_CODES) - 1)]);
    }
    set_paying(TRUE);
    net_request(app, MSG_PAYMENT_PAY, json_finish(b), on_pay_reply);
}

/* Đổi phương thức: chỉ bật danh sách thả xuống của phương thức đang chọn. Chỉ cần nối
 * tín hiệu vào use_card vì hai nút cùng nhóm radio, chọn ví thì use_card cũng "toggled". */
static void on_method_toggled(GtkCheckButton *check, gpointer data) {
    (void)check; (void)data;
    gboolean card = gtk_check_button_get_active(GTK_CHECK_BUTTON(s4.use_card));
    gtk_widget_set_sensitive(s4.card_select, card);
    gtk_widget_set_sensitive(s4.wallet_select, !card);
}

/* Quay lại chọn ghế: nhả ghế đang giữ để người khác có thể đặt. */
static void on_change_seats(GtkButton *button, gpointer app) {
    (void)button;
    booking_release_hold(app);
    booking_go(app, STEP_SEATS);
}

/* ========================================================================= */
/* Vào/ra bước                                                                */
/* ========================================================================= */

/*
 * Vào bước 4 (sau khi BOOKING_CREATE giữ ghế thành công ở bước 3): làm mới PNR, xóa lỗi
 * cũ, ẩn khung hết hạn, rồi khởi động đồng hồ.
 * Gọi on_tick một lần ngay để hiện giờ đúng tức thì (không phải chờ 1 giây); nếu lúc đó
 * đã hết giờ thì on_tick trả FALSE (REMOVE) và không bật timer.
 */
void step_payment_enter(App *app) {
    (void)app;
    char *pnr = g_strdup_printf("Mã đặt chỗ: %s", g_booking.pnr);
    gtk_label_set_text(GTK_LABEL(s4.pnr), pnr);
    g_free(pnr);
    app_set_inline_error(s4.error, NULL);
    gtk_widget_set_visible(s4.expired_box, FALSE);
    gtk_widget_set_visible(s4.timer_box, TRUE);
    set_paying(FALSE);

    stop_timer();
    if (on_tick(NULL)) s4.tick = g_timeout_add_seconds(1, on_tick, NULL);
}

/* Rời bước 4 (booking_go gọi): dừng đồng hồ. Ghế không bị nhả ở đây. */
void step_payment_leave(void) {
    stop_timer();
}

/* ========================================================================= */
/* Dựng giao diện                                                             */
/* ========================================================================= */

/*
 * Một thẻ lựa chọn phương thức: nút radio (tiêu đề + mô tả) và danh sách thả xuống bên dưới.
 * [OUT] radio  - nhận nút check (sẽ được gom nhóm thành radio ở step_payment_new).
 * [OUT] select - nhận GtkDropDown tạo từ mảng @p labels (kết thúc bằng NULL).
 */
static GtkWidget *method_option(GtkWidget **radio, const char *title, const char *subtitle,
                                GtkWidget **select, const char *const *labels) {
    GtkWidget *card = ui_card("pay-option", 10);
    *radio = gtk_check_button_new();
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_append(GTK_BOX(head), ui_label(title, "pay-option-title"));
    gtk_box_append(GTK_BOX(head), ui_label(subtitle, "muted"));
    gtk_check_button_set_child(GTK_CHECK_BUTTON(*radio), head);
    gtk_box_append(GTK_BOX(card), *radio);
    *select = gtk_drop_down_new_from_strings(labels);
    gtk_widget_set_margin_start(*select, 30);
    gtk_box_append(GTK_BOX(card), *select);
    return card;
}

/*
 * Dựng giao diện bước 4 một lần lúc khởi động:
 *   tiêu đề → thanh [Mã đặt chỗ ..... Ghế được giữ trong mm:ss] → khung hết hạn (ẩn)
 *   → thẻ phương thức thanh toán (thẻ / ví, ghi chú, ô đồng ý, lỗi) → hàng nút.
 * Hàng nút mang lớp "step-actions" để booking_flow ghim nó ở đáy cột.
 */
GtkWidget *step_payment_new(App *app) {
    GtkWidget *step = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_add_css_class(step, "booking-step");
    gtk_box_append(GTK_BOX(step), ui_label("Thanh toán", "section-title"));

    /* Thanh mã đặt chỗ + đồng hồ */
    GtkWidget *hold = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(hold, "hold-bar");
    s4.pnr = ui_label("", "hold-pnr");
    gtk_box_append(GTK_BOX(hold), s4.pnr);
    gtk_box_append(GTK_BOX(hold), ui_spacer());
    s4.timer_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(s4.timer_box, "hold-timer");
    gtk_box_append(GTK_BOX(s4.timer_box), ui_label("Ghế được giữ trong", NULL));
    s4.timer = ui_label("10:00", "hold-timer-value");
    gtk_box_append(GTK_BOX(s4.timer_box), s4.timer);
    gtk_box_append(GTK_BOX(hold), s4.timer_box);
    gtk_box_append(GTK_BOX(step), hold);

    /* Hết hạn giữ ghế */
    s4.expired_box = ui_card("expired-card", 8);
    gtk_box_append(GTK_BOX(s4.expired_box), ui_label("Đã hết thời gian giữ ghế", "card-title"));
    gtk_box_append(GTK_BOX(s4.expired_box), ui_label("Ghế đã được trả lại cho hệ thống. Hãy chọn lại ghế để tạo mã đặt chỗ mới — thông tin hành khách vẫn được giữ nguyên.", "muted"));
    GtkWidget *again = ui_button("Chọn lại ghế", "primary-button", G_CALLBACK(on_change_seats), app);
    gtk_widget_set_halign(again, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(s4.expired_box), again);
    gtk_widget_set_visible(s4.expired_box, FALSE);
    gtk_box_append(GTK_BOX(step), s4.expired_box);

    /* Phương thức */
    GtkWidget *methods = ui_card("content-card", 12);
    gtk_box_append(GTK_BOX(methods), ui_label("Phương thức thanh toán", "card-title"));
    gtk_box_append(GTK_BOX(methods), method_option(&s4.use_card, "Thẻ thanh toán (thử nghiệm)",
        "Chọn một thẻ thử để mô phỏng kết quả giao dịch", &s4.card_select, CARD_LABELS));
    gtk_box_append(GTK_BOX(methods), method_option(&s4.use_wallet, "Ví điện tử (mô phỏng)",
        "Thanh toán tức thì, luôn thành công", &s4.wallet_select, WALLET_LABELS));
    /* Gom hai nút check vào một nhóm → thành radio (chỉ chọn được một). Mặc định chọn thẻ. */
    gtk_check_button_set_group(GTK_CHECK_BUTTON(s4.use_wallet), GTK_CHECK_BUTTON(s4.use_card));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(s4.use_card), TRUE);
    g_signal_connect(s4.use_card, "toggled", G_CALLBACK(on_method_toggled), NULL);
    on_method_toggled(NULL, NULL);  /* Áp trạng thái bật/tắt ban đầu cho hai danh sách. */

    GtkWidget *note = ui_label("ⓘ  Đây là thanh toán mô phỏng cho đồ án: ứng dụng không thu thập số thẻ thật, ngày hết hạn hay CVV.",
                               "pay-note");
    gtk_box_append(GTK_BOX(methods), note);
    s4.agree = gtk_check_button_new_with_label("Tôi đã kiểm tra thông tin hành khách và đồng ý với điều kiện vé.");
    gtk_box_append(GTK_BOX(methods), s4.agree);
    s4.error = ui_label("", "form-error");
    gtk_widget_set_visible(s4.error, FALSE);
    gtk_box_append(GTK_BOX(methods), s4.error);
    gtk_box_append(GTK_BOX(step), methods);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(actions, "step-actions");
    s4.back = ui_button("‹  Đổi ghế", "secondary-button", G_CALLBACK(on_change_seats), app);
    gtk_widget_set_tooltip_text(s4.back, "Nhả các ghế đang giữ và quay lại sơ đồ ghế.");
    gtk_box_append(GTK_BOX(actions), s4.back);
    gtk_box_append(GTK_BOX(actions), ui_spacer());
    s4.pay = ui_button("Thanh toán", "primary-button", G_CALLBACK(on_pay), app);
    gtk_widget_add_css_class(s4.pay, "pay-button");
    gtk_box_append(GTK_BOX(actions), s4.pay);
    gtk_box_append(GTK_BOX(step), actions);
    return step;
}
