/**
 * @file flights_page.c
 * @brief Kết quả tìm chuyến: FLIGHT_SEARCH, lọc/sắp xếp tại client, FLIGHT_COMPARE.
 *
 * Mỗi dòng kết quả (GtkListBoxRow) lưu dữ liệu để lọc/sắp xếp bằng g_object_set_data:
 *   "flight-id" (chuỗi), "airline" (chuỗi), "price-k" (giá / 1000), "duration" (phút),
 *   "dep-minute" (giờ đi tính bằng phút trong ngày).
 */
#include "pages/flights_page.h"

#include <stdlib.h>

#include "booking/booking_flow.h"
#include "net/protocol.h"
#include "net/request.h"
#include "pages/home_page.h"
#include "ui/widgets.h"
#include "util/format.h"
#include "util/json_util.h"

static struct {
    GtkWidget *summary;      /**< "HAN → SGN · 05/12 · 1 người lớn · Phổ thông" */
    GtkWidget *results;      /**< GtkListBox */
    GtkWidget *placeholder;  /**< nhãn khi danh sách rỗng */
    GtkWidget *count;        /**< "6 chuyến bay" */
    GtkWidget *error;
    GtkWidget *sort, *time;  /**< GtkDropDown */
    GtkWidget *min_price, *max_price;
    GtkWidget *airlines;     /**< hộp các checkbox hãng */
    GtkWidget *compare_button, *compare_box;
    guint compare_selected;
} fp;

enum { SORT_PRICE, SORT_DURATION, SORT_EARLY, SORT_LATE };
enum { TIME_ALL, TIME_MORNING, TIME_AFTERNOON, TIME_EVENING };

#define ROW_INT(row, key) GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), key))

/* ========================================================================= */
/* Lọc và sắp xếp                                                             */
/* ========================================================================= */

static gboolean airline_checked(const char *airline) {
    for (GtkWidget *c = gtk_widget_get_first_child(fp.airlines); c; c = gtk_widget_get_next_sibling(c))
        if (g_strcmp0(g_object_get_data(G_OBJECT(c), "airline"), airline) == 0)
            return gtk_check_button_get_active(GTK_CHECK_BUTTON(c));
    return TRUE;
}

static gboolean row_visible(GtkListBoxRow *row, gpointer data) {
    (void)data;
    int price_k = ROW_INT(row, "price-k");
    int min_k = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(fp.min_price));
    int max_k = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(fp.max_price));
    if (price_k < min_k || price_k > max_k) return FALSE;
    if (!airline_checked(g_object_get_data(G_OBJECT(row), "airline"))) return FALSE;

    int hour = ROW_INT(row, "dep-minute") / 60;
    switch (gtk_drop_down_get_selected(GTK_DROP_DOWN(fp.time))) {
    case TIME_MORNING:   return hour < 12;
    case TIME_AFTERNOON: return hour >= 12 && hour < 18;
    case TIME_EVENING:   return hour >= 18;
    default:             return TRUE;
    }
}

static int row_compare(GtkListBoxRow *a, GtkListBoxRow *b, gpointer data) {
    (void)data;
    const char *key = "price-k";
    int sign = 1;
    switch (gtk_drop_down_get_selected(GTK_DROP_DOWN(fp.sort))) {
    case SORT_DURATION: key = "duration"; break;
    case SORT_EARLY:    key = "dep-minute"; break;
    case SORT_LATE:     key = "dep-minute"; sign = -1; break;
    default: break;
    }
    int x = ROW_INT(a, key), y = ROW_INT(b, key);
    return sign * ((x > y) - (x < y));
}

static void refilter(void) {
    gtk_list_box_invalidate_filter(GTK_LIST_BOX(fp.results));
    gtk_list_box_invalidate_sort(GTK_LIST_BOX(fp.results));
}

static void on_filter_changed(GtkWidget *widget, gpointer data) { (void)widget; (void)data; refilter(); }
static void on_filter_notify(GObject *obj, GParamSpec *pspec, gpointer data) { (void)obj; (void)pspec; (void)data; refilter(); }

/* ========================================================================= */
/* So sánh chuyến                                                             */
/* ========================================================================= */

static void update_compare_button(void) {
    char *text = g_strdup_printf("So sánh %u chuyến đã chọn", fp.compare_selected);
    gtk_button_set_label(GTK_BUTTON(fp.compare_button), text);
    g_free(text);
    gtk_widget_set_sensitive(fp.compare_button, fp.compare_selected >= 2 && fp.compare_selected <= 4);
}

static void on_compare_toggled(GtkCheckButton *check, gpointer data) {
    (void)data;
    if (gtk_check_button_get_active(check)) fp.compare_selected++;
    else if (fp.compare_selected > 0) fp.compare_selected--;
    update_compare_button();
}

static void on_compare_reply(App *app, const NetReply *reply) {
    (void)app;
    ui_clear_box(fp.compare_box);
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        gtk_box_append(GTK_BOX(fp.compare_box), ui_label(msg, "form-error"));
        g_free(msg);
        return;
    }
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    JsonArray *items = json_arr(obj, "data");

    gtk_box_append(GTK_BOX(fp.compare_box), ui_label("So sánh chuyến bay", "compare-title"));
    GtkWidget *cards = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_append(GTK_BOX(fp.compare_box), cards);
    for (guint i = 0; items && i < json_array_get_length(items); i++) {
        JsonObject *f = json_array_get_object_element(items, i);
        GtkWidget *card = ui_card("compare-card", 7);
        gtk_widget_set_hexpand(card, TRUE);
        gtk_box_append(GTK_BOX(cards), card);

        gtk_box_append(GTK_BOX(card), ui_label(json_str(f, "airline"), "compare-airline"));
        char *dep = fmt_time(json_str(f, "departureTime"), "%H:%M");
        char *arr = fmt_time(json_str(f, "arrivalTime"), "%H:%M");
        char *line = g_strdup_printf("%s  →  %s", dep, arr);
        gtk_box_append(GTK_BOX(card), ui_label(line, "compare-route"));
        g_free(line); g_free(dep); g_free(arr);
        char *duration = fmt_duration((int)json_int(f, "durationMinutes"));
        gtk_box_append(GTK_BOX(card), ui_label(duration, "muted"));
        g_free(duration);
        gtk_box_append(GTK_BOX(card), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));

        const char *names[] = {"Phổ thông", "Thương gia", "Hạng nhất"};
        const char *keys[] = {"economyPrice", "businessPrice", "firstPrice"};
        for (int j = 0; j < 3; j++) {
            char *price = fmt_money(json_int(f, keys[j]));
            gtk_box_append(GTK_BOX(card), ui_key_value(names[j], price, j == 0 ? "compare-price" : "compare-value", NULL));
            g_free(price);
        }
        gtk_box_append(GTK_BOX(card), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        char *bag = g_strdup_printf("%" G_GINT64_FORMAT " kg", json_int(f, "checkedBaggageKg"));
        char *change = fmt_money(json_int(f, "changeFee"));
        char *cancel = fmt_money(json_int(f, "cancelFee"));
        gtk_box_append(GTK_BOX(card), ui_key_value("Hành lý ký gửi", bag, "compare-value", NULL));
        gtk_box_append(GTK_BOX(card), ui_key_value("Phí đổi vé", change, "compare-value", NULL));
        gtk_box_append(GTK_BOX(card), ui_key_value("Phí hủy vé", cancel, "compare-value", NULL));
        g_free(bag); g_free(change); g_free(cancel);
    }
    if (parser) g_object_unref(parser);
}

static void on_compare_clicked(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    JsonBuilder *b = json_begin();
    json_add_str(b, "class", app->last_search.flight_class);
    json_builder_set_member_name(b, "flightIds");
    json_builder_begin_array(b);
    for (GtkWidget *row = gtk_widget_get_first_child(fp.results); row; row = gtk_widget_get_next_sibling(row)) {
        GtkWidget *check = g_object_get_data(G_OBJECT(row), "compare-check");
        if (check && gtk_check_button_get_active(GTK_CHECK_BUTTON(check)))
            json_builder_add_int_value(b, g_ascii_strtoll(g_object_get_data(G_OBJECT(row), "flight-id"), NULL, 10));
    }
    json_builder_end_array(b);
    ui_clear_box(fp.compare_box);
    gtk_box_append(GTK_BOX(fp.compare_box), ui_label("Đang so sánh...", "muted"));
    net_request(app, MSG_FLIGHT_COMPARE, json_finish(b), on_compare_reply);
}

/* ========================================================================= */
/* Danh sách kết quả                                                          */
/* ========================================================================= */

static void on_choose_flight(GtkButton *button, gpointer data) {
    App *app = data;
    booking_start(app, g_object_get_data(G_OBJECT(button), "flight-id"));
}

static void clear_results(void) {
    /* Placeholder cũng là con của GtkListBox nên chỉ xóa các GtkListBoxRow. */
    GtkWidget *child = gtk_widget_get_first_child(fp.results);
    while (child) {
        GtkWidget *next = gtk_widget_get_next_sibling(child);
        if (GTK_IS_LIST_BOX_ROW(child)) gtk_list_box_remove(GTK_LIST_BOX(fp.results), child);
        child = next;
    }
    ui_clear_box(fp.airlines);
    ui_clear_box(fp.compare_box);
    fp.compare_selected = 0;
    update_compare_button();
}

/* Một dòng chuyến bay:  [Hãng · số hiệu]  06:00 ──2h05── 08:05  [giá]  [So sánh] [Chọn] */
static void add_flight_row(App *app, JsonObject *f, const char *badges) {
    const char *id = json_str(f, "flightId");
    gint64 price = json_int(f, "totalPrice");
    int duration = (int)json_int(f, "durationMinutes");
    int seats_left = (int)json_int(f, "seatsLeft");

    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
    GtkWidget *layout = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);

    /* Cột 1: hãng */
    GtkWidget *airline = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_size_request(airline, 170, -1);
    gtk_box_append(GTK_BOX(airline), ui_label(json_str(f, "airline"), "flight-number"));
    gtk_box_append(GTK_BOX(airline), ui_label(json_str(f, "flightNumber"), "muted"));
    if (badges && *badges) gtk_box_append(GTK_BOX(airline), ui_label(badges, "flight-badge"));
    gtk_box_append(GTK_BOX(layout), airline);

    /* Cột 2: giờ đi — thời lượng — giờ đến */
    char *dep = fmt_time(json_str(f, "departureTime"), "%H:%M");
    char *arr = fmt_time(json_str(f, "arrivalTime"), "%H:%M");
    char *dur = fmt_duration(duration);
    GtkWidget *times = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_widget_set_hexpand(times, TRUE);
    GtkWidget *dep_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_append(GTK_BOX(dep_box), ui_label(dep, "flight-time"));
    gtk_box_append(GTK_BOX(dep_box), ui_label(json_str(f, "departureCity"), "muted"));
    GtkWidget *mid = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(mid, TRUE);
    gtk_widget_set_valign(mid, GTK_ALIGN_CENTER);
    GtkWidget *dur_label = ui_label(dur, "muted");
    gtk_widget_set_halign(dur_label, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(mid), dur_label);
    GtkWidget *line = ui_label("──────  ✈", "flight-line");
    gtk_widget_set_halign(line, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(mid), line);
    GtkWidget *arr_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_append(GTK_BOX(arr_box), ui_label(arr, "flight-time"));
    gtk_box_append(GTK_BOX(arr_box), ui_label(json_str(f, "arrivalCity"), "muted"));
    gtk_box_append(GTK_BOX(times), dep_box);
    gtk_box_append(GTK_BOX(times), mid);
    gtk_box_append(GTK_BOX(times), arr_box);
    gtk_box_append(GTK_BOX(layout), times);

    /* Cột 3: giá */
    GtkWidget *price_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_valign(price_box, GTK_ALIGN_CENTER);
    char *money = fmt_money(price);
    GtkWidget *price_label = ui_label(money, "flight-price");
    gtk_label_set_xalign(GTK_LABEL(price_label), 1);
    gtk_box_append(GTK_BOX(price_box), price_label);
    char *seats = seats_left > 0 && seats_left < 10
        ? g_strdup_printf("Chỉ còn %d ghế", seats_left) : g_strdup("Tổng cho mọi hành khách");
    GtkWidget *seats_label = ui_label(seats, seats_left > 0 && seats_left < 10 ? "seats-low" : "muted");
    gtk_label_set_xalign(GTK_LABEL(seats_label), 1);
    gtk_box_append(GTK_BOX(price_box), seats_label);
    gtk_box_append(GTK_BOX(layout), price_box);

    /* Cột 4: hành động */
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_valign(actions, GTK_ALIGN_CENTER);
    GtkWidget *choose = ui_button("Chọn chuyến", "primary-button", G_CALLBACK(on_choose_flight), app);
    g_object_set_data_full(G_OBJECT(choose), "flight-id", g_strdup(id), g_free);
    gtk_box_append(GTK_BOX(actions), choose);
    GtkWidget *check = gtk_check_button_new_with_label("So sánh");
    g_signal_connect(check, "toggled", G_CALLBACK(on_compare_toggled), NULL);
    gtk_box_append(GTK_BOX(actions), check);
    gtk_box_append(GTK_BOX(layout), actions);

    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), layout);
    g_object_set_data(G_OBJECT(row), "compare-check", check);
    g_object_set_data_full(G_OBJECT(row), "flight-id", g_strdup(id), g_free);
    g_object_set_data_full(G_OBJECT(row), "airline", g_strdup(json_str(f, "airline")), g_free);
    g_object_set_data(G_OBJECT(row), "price-k", GINT_TO_POINTER((int)(price / 1000)));
    g_object_set_data(G_OBJECT(row), "duration", GINT_TO_POINTER(duration));
    char *hour = fmt_time(json_str(f, "departureTime"), "%H");
    char *minute = fmt_time(json_str(f, "departureTime"), "%M");
    g_object_set_data(G_OBJECT(row), "dep-minute", GINT_TO_POINTER(atoi(hour) * 60 + atoi(minute)));
    gtk_list_box_append(GTK_LIST_BOX(fp.results), row);

    g_free(hour); g_free(minute); g_free(dep); g_free(arr); g_free(dur);
    g_free(money); g_free(seats);
}

static void add_airline_filter(const char *airline) {
    for (GtkWidget *c = gtk_widget_get_first_child(fp.airlines); c; c = gtk_widget_get_next_sibling(c))
        if (g_strcmp0(g_object_get_data(G_OBJECT(c), "airline"), airline) == 0) return;
    GtkWidget *check = gtk_check_button_new_with_label(airline);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(check), TRUE);
    g_object_set_data_full(G_OBJECT(check), "airline", g_strdup(airline), g_free);
    g_signal_connect(check, "toggled", G_CALLBACK(on_filter_changed), NULL);
    gtk_box_append(GTK_BOX(fp.airlines), check);
}

static void on_search_reply(App *app, const NetReply *reply) {
    if (reply->error || reply->status) {
        char *msg = fmt_reply_error(reply);
        app_set_inline_error(fp.error, msg);
        gtk_label_set_text(GTK_LABEL(fp.placeholder), "Không tải được danh sách chuyến bay.");
        app_set_status(app, msg);
        g_free(msg);
        return;
    }
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    JsonArray *items = json_arr(obj, "data");
    guint count = items ? json_array_get_length(items) : 0;

    /* Tìm chuyến rẻ nhất / nhanh nhất / cân bằng nhất để gắn nhãn. */
    gint64 cheapest = G_MAXINT64;
    gint64 fastest = G_MAXINT64;
    guint best = 0;
    double best_score = G_MAXDOUBLE;
    for (guint i = 0; i < count; i++) {
        JsonObject *f = json_array_get_object_element(items, i);
        gint64 p = json_int(f, "totalPrice"), d = json_int(f, "durationMinutes");
        if (p < cheapest) cheapest = p;
        if (d < fastest) fastest = d;
        double score = (double)p / 1000000.0 + (double)d / 120.0;
        if (score < best_score) { best_score = score; best = i; }
    }
    for (guint i = 0; i < count; i++) {
        JsonObject *f = json_array_get_object_element(items, i);
        GString *badges = g_string_new(NULL);
        if (count > 1 && json_int(f, "totalPrice") == cheapest) g_string_append(badges, "Rẻ nhất  ");
        if (count > 1 && json_int(f, "durationMinutes") == fastest) g_string_append(badges, "Nhanh nhất  ");
        if (count > 2 && i == best) g_string_append(badges, "Đáng chọn");
        add_flight_row(app, f, badges->str);
        add_airline_filter(json_str(f, "airline"));
        g_string_free(badges, TRUE);
    }
    char *text = g_strdup_printf("%u chuyến bay", count);
    gtk_label_set_text(GTK_LABEL(fp.count), text);
    g_free(text);
    gtk_label_set_text(GTK_LABEL(fp.placeholder), "Không có chuyến bay phù hợp. Hãy đổi ngày hoặc điều chỉnh bộ lọc.");
    refilter();
    app_set_status(app, count ? "Đã tải danh sách chuyến bay từ server." : "Không có chuyến bay phù hợp.");
    if (parser) g_object_unref(parser);
}

void flights_page_search(App *app, const char *from, const char *to, const char *date, const char *return_date) {
    const char *flight_class = home_page_selected_class(app);
    app->last_search.adults = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->adults));
    app->last_search.children = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->children));
    app->last_search.infants = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->infants));
    g_strlcpy(app->last_search.flight_class, flight_class ? flight_class : "economy",
              sizeof app->last_search.flight_class);

    /* Dòng tóm tắt trên đầu trang. */
    char *iso = g_strdup_printf("%sT12:00:00+07:00", date);
    char *day = fmt_date_long(iso);
    GString *pax = g_string_new(NULL);
    g_string_append_printf(pax, "%d người lớn", app->last_search.adults);
    if (app->last_search.children) g_string_append_printf(pax, ", %d trẻ em", app->last_search.children);
    if (app->last_search.infants) g_string_append_printf(pax, ", %d em bé", app->last_search.infants);
    char *summary = g_strdup_printf("%s  →  %s   ·   %s   ·   %s   ·   %s", from, to, day, pax->str,
                                    fmt_class_name(app->last_search.flight_class));
    gtk_label_set_text(GTK_LABEL(fp.summary), summary);
    g_free(summary); g_free(day); g_free(iso);
    g_string_free(pax, TRUE);

    clear_results();
    app_set_inline_error(fp.error, NULL);
    gtk_label_set_text(GTK_LABEL(fp.placeholder), "Đang tìm chuyến bay...");
    gtk_label_set_text(GTK_LABEL(fp.count), "");
    app_show_page(app, PAGE_FLIGHTS);
    app_set_status(app, "Đang tìm chuyến bay...");

    JsonBuilder *b = json_begin();
    json_add_str(b, "departureCity", from);
    json_add_str(b, "arrivalCity", to);
    json_add_str(b, "flightDate", date);
    if (return_date && *return_date) json_add_str(b, "returnDate", return_date);
    json_add_str(b, "class", app->last_search.flight_class);
    json_add_int(b, "adults", app->last_search.adults);
    json_add_int(b, "children", app->last_search.children);
    json_add_int(b, "infants", app->last_search.infants);
    net_request(app, MSG_FLIGHT_SEARCH, json_finish(b), on_search_reply);
}

static void on_edit_search(GtkButton *button, gpointer data) {
    (void)button;
    home_page_focus_search(data);
}

/* ========================================================================= */
/* Dựng trang                                                                 */
/* ========================================================================= */

static GtkWidget *filter_sidebar(void) {
    GtkWidget *side = ui_card("filter-card", 10);
    gtk_widget_set_size_request(side, 250, -1);
    gtk_widget_set_valign(side, GTK_ALIGN_START);

    gtk_box_append(GTK_BOX(side), ui_label("SẮP XẾP", "field-caption"));
    fp.sort = gtk_drop_down_new_from_strings((const char *const[]){
        "Giá thấp nhất", "Bay nhanh nhất", "Khởi hành sớm nhất", "Khởi hành muộn nhất", NULL});
    g_signal_connect(fp.sort, "notify::selected", G_CALLBACK(on_filter_notify), NULL);
    gtk_box_append(GTK_BOX(side), fp.sort);

    gtk_box_append(GTK_BOX(side), ui_label("GIỜ KHỞI HÀNH", "field-caption"));
    fp.time = gtk_drop_down_new_from_strings((const char *const[]){
        "Mọi khung giờ", "Sáng (trước 12h)", "Chiều (12h–18h)", "Tối (sau 18h)", NULL});
    g_signal_connect(fp.time, "notify::selected", G_CALLBACK(on_filter_notify), NULL);
    gtk_box_append(GTK_BOX(side), fp.time);

    gtk_box_append(GTK_BOX(side), ui_label("KHOẢNG GIÁ (NGHÌN ĐỒNG)", "field-caption"));
    GtkWidget *prices = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    fp.min_price = gtk_spin_button_new_with_range(0, 100000, 100);
    fp.max_price = gtk_spin_button_new_with_range(0, 100000, 100);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(fp.max_price), 100000);
    g_signal_connect(fp.min_price, "value-changed", G_CALLBACK(on_filter_changed), NULL);
    g_signal_connect(fp.max_price, "value-changed", G_CALLBACK(on_filter_changed), NULL);
    gtk_box_append(GTK_BOX(prices), fp.min_price);
    gtk_box_append(GTK_BOX(prices), ui_label("–", "muted"));
    gtk_box_append(GTK_BOX(prices), fp.max_price);
    gtk_box_append(GTK_BOX(side), prices);

    gtk_box_append(GTK_BOX(side), ui_label("HÃNG BAY", "field-caption"));
    fp.airlines = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_box_append(GTK_BOX(side), fp.airlines);
    return side;
}

GtkWidget *flights_page_new(App *app) {
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_add_css_class(page, "section");

    /* Thanh tóm tắt lần tìm */
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(bar, "search-summary");
    fp.summary = ui_label("Chưa tìm kiếm.", "search-summary-text");
    gtk_widget_set_hexpand(fp.summary, TRUE);
    gtk_box_append(GTK_BOX(bar), fp.summary);
    gtk_box_append(GTK_BOX(bar), ui_button("✎  Sửa tìm kiếm", "secondary-button", G_CALLBACK(on_edit_search), app));
    gtk_box_append(GTK_BOX(page), bar);

    GtkWidget *columns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 20);
    gtk_widget_set_vexpand(columns, TRUE);
    gtk_box_append(GTK_BOX(columns), filter_sidebar());

    /* Cột phải cuộn: lỗi + danh sách + so sánh */
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_hexpand(scroll, TRUE);
    GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), right);

    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    fp.count = ui_label("", "section-title");
    gtk_box_append(GTK_BOX(head), fp.count);
    gtk_box_append(GTK_BOX(head), ui_spacer());
    fp.compare_button = ui_button("So sánh 0 chuyến đã chọn", "secondary-button", G_CALLBACK(on_compare_clicked), app);
    gtk_widget_set_tooltip_text(fp.compare_button, "Tích \"So sánh\" ở 2–4 chuyến rồi bấm nút này.");
    gtk_widget_set_sensitive(fp.compare_button, FALSE);
    gtk_box_append(GTK_BOX(head), fp.compare_button);
    gtk_box_append(GTK_BOX(right), head);

    fp.error = ui_label("", "form-error");
    gtk_widget_set_visible(fp.error, FALSE);
    gtk_box_append(GTK_BOX(right), fp.error);

    fp.compare_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_box_append(GTK_BOX(right), fp.compare_box);

    fp.results = gtk_list_box_new();
    gtk_widget_add_css_class(fp.results, "results-list");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(fp.results), GTK_SELECTION_NONE);
    fp.placeholder = ui_label("Chưa có chuyến bay. Hãy tìm hành trình ở trang chủ.", "empty-state");
    gtk_label_set_xalign(GTK_LABEL(fp.placeholder), 0.5);
    gtk_list_box_set_placeholder(GTK_LIST_BOX(fp.results), fp.placeholder);
    gtk_list_box_set_filter_func(GTK_LIST_BOX(fp.results), row_visible, NULL, NULL);
    gtk_list_box_set_sort_func(GTK_LIST_BOX(fp.results), row_compare, NULL, NULL);
    gtk_box_append(GTK_BOX(right), fp.results);

    gtk_box_append(GTK_BOX(columns), scroll);
    gtk_box_append(GTK_BOX(page), columns);
    return page;
}
