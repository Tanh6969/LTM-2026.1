/**
 * @file step_seats.c
 * @brief Bước 3 — Chọn ghế (giống QAirline: chọn hành khách bên trái, bấm ghế bên phải).
 *
 * Trạng thái ghế lấy từ server (SEAT_MAP_GET): available | held | booked. Ghế của hạng khác
 * bị khóa. Khi bấm "Tiếp tục", app gửi BOOKING_CREATE: server giữ TẤT CẢ ghế trong một
 * transaction. Nếu có người vừa giữ trước, server trả 409 "SEAT_TAKEN:12A" -> app bỏ chọn
 * ghế đó, tải lại sơ đồ và báo người dùng chọn ghế khác.
 *
 * Khi client khác giữ/nhả ghế, server PUSH SEAT_MAP_CHANGED -> booking_flow.c gọi lại
 * SEAT_MAP_GET -> step_seats_set_map() cập nhật màu ghế ngay, không cần bấm gì.
 *
 * Khứ hồi: phía trên có 2 tab "Chiều đi" / "Chiều về". Mỗi lúc chỉ hiện sơ đồ của MỘT chặng
 * (s3.leg); đổi tab thì tải sơ đồ chặng kia. Ghế lưu riêng từng chặng trong pax[i].seat[leg].
 * "Tiếp tục" chỉ gửi BOOKING_CREATE khi CẢ HAI chặng đã đủ ghế; chiều nào còn thiếu thì tự
 * chuyển sang tab đó. Ghế chiều về bị người khác giữ trước -> server trả "RETURN_SEAT_TAKEN:..".
 */
#include "booking/booking_steps.h"

#include <stdlib.h>
#include <string.h>

#include "net/protocol.h"
#include "net/request.h"
#include "ui/widgets.h"
#include "util/format.h"
#include "util/json_util.h"

#define MAX_SEATS 800
#define MAX_ROWS 80
#define MAX_COLS 12

typedef struct {
    char code[5];       /**< "12A" */
    char cls[16];       /**< economy | business | firstClass */
    char status[12];    /**< available | held | booked */
    int row, col;       /**< row bắt đầu từ 1, col bắt đầu từ 0 (A) */
    GtkWidget *button;
} Seat;

static struct {
    Seat seats[MAX_SEATS];
    int n_seats, rows, cols;
    int index_at[MAX_ROWS + 1][MAX_COLS]; /**< (hàng, cột) -> vị trí trong seats[], -1 nếu không có */
    char built_flight[24];                /**< sơ đồ đang dựng là của chuyến nào */
    int leg;                              /**< chặng đang chọn ghế: LEG_OUT / LEG_BACK */
    guint generation;                     /**< g_booking.generation lần vào bước gần nhất */

    GtkWidget *leg_tabs;   /**< hàng tab Chiều đi / Chiều về (ẩn nếu một chiều) */
    GtkWidget *tab[MAX_LEGS];
    GtkWidget *cabin;      /**< chứa các hàng ghế */
    GtkWidget *pax_list;   /**< nút chọn hành khách */
    GtkWidget *banner, *picking, *next;
    int active;            /**< hành khách đang được chọn ghế */
    gboolean submitting;   /**< đang chờ BOOKING_CREATE (chống bấm 2 lần) */
} s3;

/* ========================================================================= */
/* Tiện ích                                                                   */
/* ========================================================================= */

/* Ghế của hành khách @p i trên chặng đang hiện. */
#define SEAT_OF(i) (g_booking.pax[(i)].seat[s3.leg])

/* Hành khách nào đang giữ ghế @p code trên chặng đang hiện (chỉ trong đơn này); -1 nếu không ai. */
static int owner_of(const char *code) {
    for (int i = 0; i < g_booking.count; i++)
        if (strcmp(SEAT_OF(i), code) == 0) return i;
    return -1;
}

static const char *zone_title(const char *cls) {
    if (strcmp(cls, "firstClass") == 0) return "HẠNG NHẤT";
    if (strcmp(cls, "business") == 0) return "THƯƠNG GIA";
    return "PHỔ THÔNG";
}

/* Hành khách (không phải em bé) chưa có ghế trên chặng @p leg, tìm từ @p from; -1 nếu đủ. */
static int missing_on_leg(int leg, int from) {
    for (int k = 0; k < g_booking.count; k++) {
        int i = (from + k) % g_booking.count;
        if (g_booking.pax[i].type != PAX_INFANT && !*g_booking.pax[i].seat[leg]) return i;
    }
    return -1;
}

/* Như trên, cho chặng đang hiện. */
static int next_without_seat(int from) {
    return missing_on_leg(s3.leg, from);
}

/* ========================================================================= */
/* Vẽ trạng thái                                                              */
/* ========================================================================= */

static void style_seat(Seat *s) {
    static const char *STATES[] = {"seat-available", "seat-held", "seat-booked", "seat-selected", "seat-other-class"};
    for (gsize k = 0; k < G_N_ELEMENTS(STATES); k++) gtk_widget_remove_css_class(s->button, STATES[k]);

    int owner = owner_of(s->code);
    const char *state, *tip;
    gboolean clickable;
    char letter[2] = {s->code[strlen(s->code) - 1], '\0'};
    char label[4];

    if (owner >= 0) {
        state = "seat-selected";
        tip = "Ghế bạn đã chọn (bấm lại để bỏ chọn)";
        clickable = TRUE;
        g_snprintf(label, sizeof label, "%d", owner + 1); /* hiện số thứ tự hành khách */
    } else if (strcmp(s->cls, g_booking.flight_class) != 0) {
        state = "seat-other-class";
        tip = "Ghế thuộc hạng vé khác";
        clickable = FALSE;
        g_strlcpy(label, letter, sizeof label);
    } else if (strcmp(s->status, "booked") == 0) {
        state = "seat-booked";
        tip = "Ghế đã có người đặt";
        clickable = FALSE;
        g_strlcpy(label, "×", sizeof label);
    } else if (strcmp(s->status, "held") == 0) {
        state = "seat-held";
        tip = "Khách khác đang giữ ghế này";
        clickable = FALSE;
        g_strlcpy(label, "•", sizeof label);
    } else {
        state = "seat-available";
        tip = "Ghế còn trống";
        clickable = TRUE;
        g_strlcpy(label, letter, sizeof label);
    }
    gtk_widget_add_css_class(s->button, state);
    gtk_button_set_label(GTK_BUTTON(s->button), label);
    gtk_widget_set_sensitive(s->button, clickable);
    char *tooltip = g_strdup_printf("Ghế %s · %s\n%s", s->code, fmt_class_name(s->cls), tip);
    gtk_widget_set_tooltip_text(s->button, tooltip);
    g_free(tooltip);
}

static void on_pick_passenger(GtkButton *button, gpointer data);

/* Danh sách hành khách bên trái: "1. Nguyễn Văn An — 12A". */
static void refresh_passengers(App *app) {
    ui_clear_box(s3.pax_list);
    for (int i = 0; i < g_booking.count; i++) {
        const Passenger *p = &g_booking.pax[i];
        char *name = draft_passenger_name(i);
        GtkWidget *button = gtk_button_new();
        gtk_widget_add_css_class(button, "pax-pick");
        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        char *title = g_strdup_printf("%d. %s", i + 1, name);
        GtkWidget *name_label = ui_label(title, "pax-pick-name");
        gtk_widget_set_hexpand(name_label, TRUE);
        gtk_label_set_wrap(GTK_LABEL(name_label), FALSE);
        gtk_label_set_ellipsize(GTK_LABEL(name_label), PANGO_ELLIPSIZE_END);
        gtk_box_append(GTK_BOX(row), name_label);
        if (p->type == PAX_INFANT) {
            gtk_box_append(GTK_BOX(row), ui_label("Ngồi cùng người lớn", "muted"));
            gtk_widget_set_sensitive(button, FALSE);
        } else {
            const char *seat = p->seat[s3.leg];
            gtk_box_append(GTK_BOX(row), ui_label(*seat ? seat : "Chưa chọn",
                                                  *seat ? "pax-pick-seat" : "pax-pick-missing"));
            if (i == s3.active) gtk_widget_add_css_class(button, "is-active");
            g_object_set_data(G_OBJECT(button), "index", GINT_TO_POINTER(i));
            g_signal_connect(button, "clicked", G_CALLBACK(on_pick_passenger), app);
        }
        gtk_button_set_child(GTK_BUTTON(button), row);
        gtk_box_append(GTK_BOX(s3.pax_list), button);
        g_free(title);
        g_free(name);
    }

    if (s3.active >= 0) {
        char *name = draft_passenger_name(s3.active);
        char *text = g_strdup_printf("Đang chọn ghế cho: %s", name);
        gtk_label_set_text(GTK_LABEL(s3.picking), text);
        g_free(text);
        g_free(name);
    } else if (draft_is_round_trip() && s3.leg == LEG_OUT && missing_on_leg(LEG_BACK, 0) >= 0) {
        gtk_label_set_text(GTK_LABEL(s3.picking), "Đã chọn đủ ghế chiều đi. Bấm tab \"Chiều về\" (hoặc \"Tiếp tục\") để chọn ghế chiều về.");
    } else {
        gtk_label_set_text(GTK_LABEL(s3.picking), "Đã chọn đủ ghế. Bấm vào một hành khách để đổi ghế.");
    }
}

/* Tab chiều đi/về: "Chiều đi · HAN → SGN" + số ghế đã chọn. */
static void refresh_tabs(void) {
    gtk_widget_set_visible(s3.leg_tabs, draft_is_round_trip());
    if (!draft_is_round_trip()) return;
    int need = draft_seated_count();
    for (int l = 0; l < MAX_LEGS; l++) {
        const FlightLeg *leg = &g_booking.leg[l];
        int chosen = 0;
        for (int i = 0; i < g_booking.count; i++)
            if (*g_booking.pax[i].seat[l]) chosen++;
        char *text = g_strdup_printf("%s · %s → %s   (%d/%d ghế)", draft_leg_title(l),
                                     leg->from_code, leg->to_code, chosen, need);
        gtk_button_set_label(GTK_BUTTON(s3.tab[l]), text);
        g_free(text);
        if (l == s3.leg) gtk_widget_add_css_class(s3.tab[l], "is-active");
        else gtk_widget_remove_css_class(s3.tab[l], "is-active");
    }
}

static void refresh_all(App *app) {
    for (int i = 0; i < s3.n_seats; i++)
        if (s3.seats[i].button) style_seat(&s3.seats[i]); /* ghế ngoài lưới thì không có nút */
    refresh_tabs();
    refresh_passengers(app);
    booking_refresh_summary();
}

/* ========================================================================= */
/* Thao tác người dùng                                                        */
/* ========================================================================= */

static void on_pick_passenger(GtkButton *button, gpointer app) {
    s3.active = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "index"));
    refresh_passengers(app);
}

static void on_seat_clicked(GtkButton *button, gpointer app) {
    Seat *s = &s3.seats[GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "seat"))];
    int owner = owner_of(s->code);

    if (owner >= 0 && (owner == s3.active || s3.active < 0)) {
        /* Bấm lại ghế của chính mình -> bỏ chọn, hành khách đó chọn lại. */
        SEAT_OF(owner)[0] = '\0';
        s3.active = owner;
    } else {
        if (s3.active < 0) s3.active = next_without_seat(0);
        if (s3.active < 0) return;
        if (owner >= 0) SEAT_OF(owner)[0] = '\0'; /* lấy ghế từ hành khách khác trong đơn */
        g_strlcpy(SEAT_OF(s3.active), s->code, sizeof SEAT_OF(s3.active));
        s3.active = next_without_seat(s3.active + 1);
    }
    app_set_inline_error(s3.banner, NULL);
    refresh_all(app);
}

/* Chọn tự động: lấp ghế trống theo thứ tự hàng → cột (thường ra các ghế cạnh nhau). */
static void on_auto_pick(GtkButton *button, gpointer app) {
    (void)button;
    for (int r = 1; r <= s3.rows; r++) {
        for (int c = 0; c < s3.cols; c++) {
            int i = s3.index_at[r][c];
            if (i < 0) continue;
            Seat *s = &s3.seats[i];
            if (strcmp(s->cls, g_booking.flight_class) != 0 || strcmp(s->status, "available") != 0 ||
                owner_of(s->code) >= 0)
                continue;
            int p = next_without_seat(0);
            if (p < 0) goto done;
            g_strlcpy(SEAT_OF(p), s->code, sizeof SEAT_OF(p));
        }
    }
done:
    s3.active = next_without_seat(0);
    if (s3.active >= 0) app_set_inline_error(s3.banner, "Không đủ ghế trống trong hạng vé này cho tất cả hành khách.");
    else app_set_inline_error(s3.banner, NULL);
    refresh_all(app);
}

static void on_clear(GtkButton *button, gpointer app) {
    (void)button;
    for (int i = 0; i < g_booking.count; i++) SEAT_OF(i)[0] = '\0';
    s3.active = next_without_seat(0);
    refresh_all(app);
}

/* Chuyển sang chặng @p leg: tải sơ đồ ghế của chuyến đó (sơ đồ cũ được thay khi phản hồi về). */
static void switch_leg(App *app, int leg) {
    if (leg == s3.leg || leg < 0 || leg >= g_booking.leg_count) return;
    s3.leg = leg;
    s3.built_flight[0] = '\0'; /* buộc step_seats_set_map dựng lại khoang */
    s3.n_seats = 0;
    ui_clear_box(s3.cabin);
    gtk_box_append(GTK_BOX(s3.cabin), ui_label("Đang tải sơ đồ ghế...", "muted"));
    s3.active = next_without_seat(0);
    refresh_all(app);
    booking_reload_seat_map(app, leg);
}

static void on_tab_clicked(GtkButton *button, gpointer app) {
    app_set_inline_error(s3.banner, NULL);
    switch_leg(app, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "leg")));
}

int step_seats_current_leg(void) {
    return s3.leg;
}

static void on_back(GtkButton *button, gpointer app) {
    (void)button;
    booking_go(app, STEP_PASSENGERS);
}

/* ========================================================================= */
/* Giữ ghế: BOOKING_CREATE                                                    */
/* ========================================================================= */

static void set_submitting(gboolean on) {
    s3.submitting = on;
    gtk_widget_set_sensitive(s3.next, !on);
    gtk_button_set_label(GTK_BUTTON(s3.next), on ? "Đang giữ ghế..." : "Giữ ghế & thanh toán  ›");
}

static void on_create_reply(App *app, const NetReply *reply) {
    set_submitting(FALSE);
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        char *code = reply_error_code(reply);
        gboolean back_taken = g_str_has_prefix(code, "RETURN_SEAT_TAKEN:");
        if (back_taken || g_str_has_prefix(code, "SEAT_TAKEN:")) {
            /* Bỏ chọn các ghế vừa bị người khác giữ (đúng chặng server báo), chuyển sang
             * chặng đó và tải lại sơ đồ để thấy màu mới. */
            int leg = back_taken ? LEG_BACK : LEG_OUT;
            char **taken = g_strsplit(strchr(code, ':') + 1, ",", -1);
            for (int k = 0; taken[k]; k++)
                for (int i = 0; i < g_booking.count; i++)
                    if (strcmp(g_booking.pax[i].seat[leg], taken[k]) == 0) g_booking.pax[i].seat[leg][0] = '\0';
            g_strfreev(taken);
            if (leg != s3.leg) {
                switch_leg(app, leg);
            } else {
                s3.active = next_without_seat(0);
                refresh_all(app);
                booking_reload_seat_map(app, leg);
            }
            app_set_inline_error(s3.banner, msg);
        } else if (g_str_has_prefix(code, "INVALID_PASSENGER") || g_str_has_prefix(code, "INVALID_CONTACT")) {
            booking_go(app, STEP_PASSENGERS);
            step_passengers_show_error(msg);
        } else {
            app_set_inline_error(s3.banner, msg);
        }
        app_set_status(app, msg);
        g_free(code);
        g_free(msg);
        return;
    }

    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    g_strlcpy(g_booking.pnr, json_str(obj, "pnr"), sizeof g_booking.pnr);
    g_strlcpy(g_booking.hold_expires, json_str(obj, "holdExpiresAt"), sizeof g_booking.hold_expires);
    g_booking.total_amount = json_int(obj, "totalAmount");
    if (json_int(obj, "holdMinutes") > 0) g_booking.hold_minutes = (int)json_int(obj, "holdMinutes");
    g_booking.holding = TRUE;
    if (parser) g_object_unref(parser);

    char *status = g_strdup_printf("Đã giữ ghế cho mã đặt chỗ %s trong %d phút.", g_booking.pnr, g_booking.hold_minutes);
    app_set_status(app, status);
    g_free(status);
    booking_go(app, STEP_PAYMENT);
}

static void on_continue(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    if (s3.submitting) return;
    /* Kiểm tra chặng đang hiện trước, rồi tới các chặng còn lại. */
    for (int k = 0; k < g_booking.leg_count; k++) {
        int leg = (s3.leg + k) % g_booking.leg_count;
        int missing = missing_on_leg(leg, 0);
        if (missing < 0) continue;
        if (leg != s3.leg) {
            /* Chặng này xong rồi, sang chặng còn thiếu (thường là: chọn xong chiều đi -> sang chiều về). */
            switch_leg(app, leg);
            char *msg = g_strdup_printf("Tiếp theo: chọn ghế %s (%s → %s).",
                                        leg == LEG_BACK ? "chiều về" : "chiều đi",
                                        g_booking.leg[leg].from_code, g_booking.leg[leg].to_code);
            app_set_status(app, msg);
            g_free(msg);
            return;
        }
        char *name = draft_passenger_name(missing);
        char *msg = g_strdup_printf("%s chưa có ghế%s. Hãy chọn ghế hoặc bấm \"Chọn tự động\".", name,
                                    draft_is_round_trip() ? (leg == LEG_BACK ? " chiều về" : " chiều đi") : "");
        app_set_inline_error(s3.banner, msg);
        s3.active = missing;
        refresh_passengers(app);
        g_free(msg);
        g_free(name);
        return;
    }
    app_set_inline_error(s3.banner, NULL);
    set_submitting(TRUE);
    net_request(app, MSG_BOOKING_CREATE, draft_create_payload(), on_create_reply);
}

/* ========================================================================= */
/* Dựng sơ đồ ghế                                                             */
/* ========================================================================= */

static void build_cabin(App *app) {
    ui_clear_box(s3.cabin);

    /* Hàng tiêu đề cột: A B C | | D E F (lối đi ở giữa). */
    int aisle_after = s3.cols / 2; /* 6 cột -> lối đi sau cột thứ 3 */
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(header, GTK_ALIGN_CENTER);
    for (int c = 0; c < s3.cols; c++) {
        if (c == aisle_after) gtk_box_append(GTK_BOX(header), ui_label("", "seat-aisle"));
        char letter[2] = {(char)('A' + c), '\0'};
        GtkWidget *l = ui_label(letter, "seat-col-label");
        gtk_label_set_xalign(GTK_LABEL(l), 0.5);
        gtk_box_append(GTK_BOX(header), l);
    }
    gtk_box_append(GTK_BOX(s3.cabin), header);

    const char *zone = "";
    for (int r = 1; r <= s3.rows; r++) {
        /* Tiêu đề khoang khi đổi hạng ghế. */
        int first = -1;
        for (int c = 0; c < s3.cols && first < 0; c++) first = s3.index_at[r][c];
        if (first < 0) continue;
        if (strcmp(zone, s3.seats[first].cls) != 0) {
            zone = s3.seats[first].cls;
            GtkWidget *title = ui_label(zone_title(zone), "cabin-zone");
            gtk_label_set_xalign(GTK_LABEL(title), 0.5);
            gtk_box_append(GTK_BOX(s3.cabin), title);
        }

        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_set_halign(row, GTK_ALIGN_CENTER);
        for (int c = 0; c < s3.cols; c++) {
            if (c == aisle_after) {
                char number[4];
                g_snprintf(number, sizeof number, "%d", r);
                GtkWidget *n = ui_label(number, "seat-aisle");
                gtk_label_set_xalign(GTK_LABEL(n), 0.5);
                gtk_box_append(GTK_BOX(row), n);
            }
            int i = s3.index_at[r][c];
            if (i < 0) { /* vị trí không có ghế: chừa khoảng trống cùng kích thước */
                GtkWidget *gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
                gtk_widget_add_css_class(gap, "seat-gap");
                gtk_box_append(GTK_BOX(row), gap);
                continue;
            }
            Seat *s = &s3.seats[i];
            s->button = gtk_button_new_with_label("");
            gtk_widget_add_css_class(s->button, "seat");
            if (strcmp(s->cls, "economy") != 0) gtk_widget_add_css_class(s->button, "seat-premium");
            g_object_set_data(G_OBJECT(s->button), "seat", GINT_TO_POINTER(i));
            g_signal_connect(s->button, "clicked", G_CALLBACK(on_seat_clicked), app);
            gtk_box_append(GTK_BOX(row), s->button);
        }
        gtk_box_append(GTK_BOX(s3.cabin), row);
    }
    g_strlcpy(s3.built_flight, g_booking.leg[s3.leg].flight_id, sizeof s3.built_flight);
}

void step_seats_set_map(App *app, int leg, int rows, int cols, JsonArray *seats) {
    guint n = seats ? json_array_get_length(seats) : 0;
    if (leg != s3.leg) return; /* phản hồi của chặng không còn hiện (người dùng đã đổi tab) */
    if (rows <= 0 || cols <= 0 || rows > MAX_ROWS || cols > MAX_COLS || n > MAX_SEATS) return;

    gboolean same_layout = strcmp(s3.built_flight, g_booking.leg[leg].flight_id) == 0 &&
                           s3.n_seats == (int)n && s3.rows == rows && s3.cols == cols;
    if (!same_layout) {
        s3.n_seats = (int)n;
        s3.rows = rows;
        s3.cols = cols;
        for (int r = 0; r <= MAX_ROWS; r++)
            for (int c = 0; c < MAX_COLS; c++) s3.index_at[r][c] = -1;
    }

    for (guint i = 0; i < n; i++) {
        JsonObject *o = json_array_get_object_element(seats, i);
        Seat *s = &s3.seats[i];
        g_strlcpy(s->status, json_str(o, "status"), sizeof s->status);
        if (same_layout) continue;
        g_strlcpy(s->code, json_str(o, "code"), sizeof s->code);
        g_strlcpy(s->cls, json_str(o, "class"), sizeof s->cls);
        s->row = atoi(s->code);
        s->col = s->code[0] ? s->code[strlen(s->code) - 1] - 'A' : -1;
        s->button = NULL;
        if (s->row >= 1 && s->row <= rows && s->col >= 0 && s->col < cols) s3.index_at[s->row][s->col] = (int)i;
    }
    if (!same_layout) build_cabin(app);

    /* Ghế mình đang chọn mà vừa bị người khác giữ/đặt -> bỏ chọn và báo. */
    if (!g_booking.holding) {
        GString *lost = g_string_new(NULL);
        for (int p = 0; p < g_booking.count; p++) {
            char *code = g_booking.pax[p].seat[leg];
            if (!*code) continue;
            for (int i = 0; i < s3.n_seats; i++) {
                if (strcmp(s3.seats[i].code, code) != 0) continue;
                if (strcmp(s3.seats[i].status, "available") != 0) {
                    if (lost->len) g_string_append(lost, ", ");
                    g_string_append(lost, code);
                    code[0] = '\0';
                }
                break;
            }
        }
        if (lost->len) {
            char *msg = g_strdup_printf("Ghế %s vừa được khách khác giữ. Vui lòng chọn ghế khác.", lost->str);
            app_set_inline_error(s3.banner, msg);
            app_set_status(app, msg);
            g_free(msg);
            s3.active = next_without_seat(0);
        }
        g_string_free(lost, TRUE);
    }
    refresh_all(app);
}

void step_seats_enter(App *app) {
    app_set_inline_error(s3.banner, NULL);
    set_submitting(FALSE);
    if (s3.generation != g_booking.generation) { /* đơn mới: bắt đầu từ chiều đi */
        s3.generation = g_booking.generation;
        if (s3.leg != LEG_OUT) {
            s3.leg = LEG_OUT;
            s3.built_flight[0] = '\0';
        }
    }
    s3.active = next_without_seat(0);
    refresh_all(app);
    booking_reload_seat_map(app, s3.leg); /* luôn lấy trạng thái ghế mới nhất khi vào bước */
}

/* ========================================================================= */
/* Dựng giao diện                                                             */
/* ========================================================================= */

static GtkWidget *legend_item(const char *css, const char *text) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *sample = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(sample, "legend-sample");
    gtk_widget_add_css_class(sample, css);
    gtk_box_append(GTK_BOX(row), sample);
    gtk_box_append(GTK_BOX(row), ui_label(text, "muted"));
    return row;
}

GtkWidget *step_seats_new(App *app) {
    GtkWidget *step = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_add_css_class(step, "booking-step");
    gtk_box_append(GTK_BOX(step), ui_label("Chọn chỗ ngồi", "section-title"));
    gtk_box_append(GTK_BOX(step), ui_label("Chọn một hành khách ở bên trái rồi bấm vào ghế. Sơ đồ cập nhật theo thời gian thực.", "muted"));

    /* Tab chặng (chỉ hiện khi khứ hồi) */
    s3.leg_tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    for (int l = 0; l < MAX_LEGS; l++) {
        s3.tab[l] = ui_button("", "pax-pick", G_CALLBACK(on_tab_clicked), app);
        gtk_widget_add_css_class(s3.tab[l], "leg-tab");
        gtk_widget_set_hexpand(s3.tab[l], TRUE);
        g_object_set_data(G_OBJECT(s3.tab[l]), "leg", GINT_TO_POINTER(l));
        gtk_box_append(GTK_BOX(s3.leg_tabs), s3.tab[l]);
    }
    gtk_widget_set_visible(s3.leg_tabs, FALSE);
    gtk_box_append(GTK_BOX(step), s3.leg_tabs);

    s3.banner = ui_label("", "form-error-banner");
    gtk_widget_set_visible(s3.banner, FALSE);
    gtk_box_append(GTK_BOX(step), s3.banner);

    GtkWidget *columns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);

    /* Cột trái: hành khách + chú giải */
    GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    gtk_widget_set_size_request(left, 280, -1);
    GtkWidget *pax_card = ui_card("content-card", 10);
    gtk_box_append(GTK_BOX(pax_card), ui_label("Hành khách", "card-title"));
    s3.pax_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(pax_card), s3.pax_list);
    GtkWidget *tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(tools), ui_button("Chọn tự động", "secondary-button", G_CALLBACK(on_auto_pick), app));
    gtk_box_append(GTK_BOX(tools), ui_button("Bỏ chọn", "link-button", G_CALLBACK(on_clear), app));
    gtk_box_append(GTK_BOX(pax_card), tools);
    gtk_box_append(GTK_BOX(left), pax_card);

    GtkWidget *legend = ui_card("content-card", 10);
    gtk_box_append(GTK_BOX(legend), ui_label("Chú giải", "card-title"));
    gtk_box_append(GTK_BOX(legend), legend_item("seat-selected", "Ghế bạn chọn (số = hành khách)"));
    gtk_box_append(GTK_BOX(legend), legend_item("seat-available", "Còn trống"));
    gtk_box_append(GTK_BOX(legend), legend_item("seat-held", "Khách khác đang giữ"));
    gtk_box_append(GTK_BOX(legend), legend_item("seat-booked", "Đã có người đặt"));
    gtk_box_append(GTK_BOX(legend), legend_item("seat-other-class", "Hạng vé khác"));
    gtk_box_append(GTK_BOX(left), legend);
    gtk_box_append(GTK_BOX(columns), left);

    /* Cột phải: khoang máy bay */
    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_hexpand(right, TRUE);
    s3.picking = ui_label("", "picking-banner");
    gtk_box_append(GTK_BOX(right), s3.picking);
    GtkWidget *plane = ui_card("cabin-frame", 8);
    gtk_widget_set_halign(plane, GTK_ALIGN_CENTER);
    GtkWidget *nose = ui_label("ĐẦU MÁY BAY", "cabin-head");
    gtk_label_set_xalign(GTK_LABEL(nose), 0.5);
    gtk_box_append(GTK_BOX(plane), nose);
    s3.cabin = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(s3.cabin), ui_label("Đang tải sơ đồ ghế...", "muted"));
    gtk_box_append(GTK_BOX(plane), s3.cabin);
    gtk_box_append(GTK_BOX(right), plane);
    gtk_box_append(GTK_BOX(columns), right);
    gtk_box_append(GTK_BOX(step), columns);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(actions, "step-actions");
    gtk_box_append(GTK_BOX(actions), ui_button("‹  Sửa thông tin hành khách", "secondary-button", G_CALLBACK(on_back), app));
    gtk_box_append(GTK_BOX(actions), ui_spacer());
    s3.next = ui_button("Giữ ghế & thanh toán  ›", "primary-button", G_CALLBACK(on_continue), app);
    gtk_widget_set_tooltip_text(s3.next, "Server sẽ giữ các ghế này cho bạn trong 10 phút để thanh toán.");
    gtk_box_append(GTK_BOX(actions), s3.next);
    gtk_box_append(GTK_BOX(step), actions);

    s3.active = -1;
    return step;
}
