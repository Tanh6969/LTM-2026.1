/**
 * @file home_page.c
 * @brief Trang chủ và form tìm chuyến bay (phần của Đức Hiếu, được tách ra từ main.c cũ).
 *
 * Bấm "TÌM CHUYẾN": kiểm tra dữ liệu ngay ở client (mã sân bay, ngày, số khách) rồi gọi
 * flights_page_search() để gửi FLIGHT_SEARCH. Server Go vẫn kiểm tra lại mọi trường.
 */
#include "pages/home_page.h"

#include <string.h>

#include "net/protocol.h"
#include "net/request.h"
#include "pages/flights_page.h"
#include "pages/hero_media.h"
#include "ui/widgets.h"
#include "util/json_util.h"

/* Widget riêng của trang chủ. */
static struct {
    GtkWidget *scroll;            /**< cuộn toàn trang */
    GtkWidget *search_error;      /**< lỗi nhập ngay dưới form */
    GtkWidget *from_list, *to_list;   /**< danh sách sân bay trong popover */
    GtkWidget *from_empty, *to_empty; /**< nhãn "không tìm thấy" */
} home;

/* ========================================================================= */
/* Ô chọn sân bay có tìm kiếm không dấu                                       */
/* ========================================================================= */

/* Bỏ dấu + chữ thường để "ha noi" khớp "Hà Nội". */
static char *fold_text(const char *text) {
    char *normalized = g_utf8_normalize(text ? text : "", -1, G_NORMALIZE_NFD);
    GString *out = g_string_new(NULL);
    for (const char *p = normalized; *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (!g_unichar_combining_class(c)) g_string_append_unichar(out, g_unichar_tolower(c));
    }
    g_free(normalized);
    return g_string_free(out, FALSE);
}

/* Mọi từ trong câu tìm đều xuất hiện trong nhãn, hoặc nhãn chứa chuỗi tìm khi bỏ ký tự đặc biệt. */
static gboolean airport_matches(const char *query, const char *label) {
    char *q = fold_text(query), *l = fold_text(label);
    char **words = g_strsplit_set(q, " \t", -1);
    gboolean ok = TRUE;
    for (int i = 0; words[i] && ok; i++)
        if (*words[i] && !strstr(l, words[i])) ok = FALSE;

    if (!ok) {
        GString *q2 = g_string_new(NULL), *l2 = g_string_new(NULL);
        for (const char *p = q; *p; p = g_utf8_next_char(p))
            if (g_unichar_isalnum(g_utf8_get_char(p))) g_string_append_unichar(q2, g_utf8_get_char(p));
        for (const char *p = l; *p; p = g_utf8_next_char(p))
            if (g_unichar_isalnum(g_utf8_get_char(p))) g_string_append_unichar(l2, g_utf8_get_char(p));
        ok = q2->len > 0 && strstr(l2->str, q2->str) != NULL;
        g_string_free(q2, TRUE);
        g_string_free(l2, TRUE);
    }
    g_strfreev(words);
    g_free(q);
    g_free(l);
    return ok;
}

/* Gõ vào ô điểm đi/đến -> lọc danh sách sân bay trong popover. */
static void on_airport_query_changed(GtkEditable *entry, gpointer list) {
    const char *query = gtk_editable_get_text(entry);
    guint visible_count = 0;
    for (GtkWidget *child = gtk_widget_get_first_child(list); child; child = gtk_widget_get_next_sibling(child)) {
        if (!GTK_IS_BUTTON(child)) continue;
        gboolean visible = airport_matches(query, g_object_get_data(G_OBJECT(child), "airport"));
        gtk_widget_set_visible(child, visible);
        if (visible) visible_count++;
    }
    GtkWidget *empty = g_object_get_data(G_OBJECT(list), "empty");
    if (empty) gtk_widget_set_visible(empty, visible_count == 0);
}

static void on_airport_chosen(GtkButton *button, gpointer entry) {
    gtk_editable_set_text(GTK_EDITABLE(entry), g_object_get_data(G_OBJECT(button), "airport"));
    gtk_popover_popdown(GTK_POPOVER(g_object_get_data(G_OBJECT(button), "popover")));
}

static void on_open_popover(GtkWidget *widget, gpointer popover) {
    (void)widget;
    gtk_popover_popup(GTK_POPOVER(popover));
}

/* Ô "Từ"/"Đến": biểu tượng + nhãn + ô nhập; popover liệt kê sân bay. */
static GtkWidget *airport_field(const char *title, const char *initial, GtkWidget **entry_out,
                                GtkWidget **list_out, GtkWidget **empty_out) {
    GtkWidget *field = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(field, "search-field");
    gtk_widget_set_hexpand(field, TRUE);

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_widget_set_hexpand(content, TRUE);
    gtk_box_append(GTK_BOX(content), ui_label(title, "search-caption"));
    GtkWidget *entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(entry), initial);
    gtk_entry_set_has_frame(GTK_ENTRY(entry), FALSE);
    gtk_widget_add_css_class(entry, "search-entry");
    gtk_box_append(GTK_BOX(content), entry);

    GtkWidget *popover = gtk_popover_new();
    gtk_widget_set_parent(popover, field);
    gtk_popover_set_autohide(GTK_POPOVER(popover), TRUE);
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 320);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
    GtkWidget *list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_margin_start(list, 6);
    gtk_widget_set_margin_end(list, 6);
    gtk_widget_set_margin_top(list, 6);
    gtk_widget_set_margin_bottom(list, 6);
    GtkWidget *empty = ui_label("Đang tải danh sách sân bay...", "muted");
    gtk_box_append(GTK_BOX(list), empty);
    g_object_set_data(G_OBJECT(list), "empty", empty);
    g_object_set_data(G_OBJECT(list), "entry", entry);
    g_object_set_data(G_OBJECT(list), "popover", popover);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
    gtk_popover_set_child(GTK_POPOVER(popover), scroll);

    g_signal_connect(entry, "changed", G_CALLBACK(on_airport_query_changed), list);
    g_signal_connect(entry, "activate", G_CALLBACK(on_open_popover), popover);

    GtkWidget *icon = gtk_button_new();
    gtk_widget_add_css_class(icon, "search-icon-btn");
    gtk_button_set_child(GTK_BUTTON(icon), gtk_image_new_from_resource("/vn/ltm/flight/pin.svg"));
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(icon, "Bấm để chọn nhanh sân bay");
    g_signal_connect(icon, "clicked", G_CALLBACK(on_open_popover), popover);

    gtk_box_append(GTK_BOX(field), icon);
    gtk_box_append(GTK_BOX(field), content);
    *entry_out = entry;
    *list_out = list;
    *empty_out = empty;
    return field;
}

/* Nhận AIRPORT_LIST: điền nút sân bay vào cả hai popover. */
static void on_airports_reply(App *app, const NetReply *reply) {
    if (reply->error || reply->status) return; /* giữ nhãn "Đang tải", người dùng vẫn gõ mã IATA được */

    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    JsonArray *items = json_arr(obj, "data");
    if (!items) { if (parser) g_object_unref(parser); return; }

    if (app->airport_codes) g_hash_table_destroy(app->airport_codes);
    app->airport_codes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

    GtkWidget *lists[2] = {home.from_list, home.to_list};
    GtkWidget *empties[2] = {home.from_empty, home.to_empty};
    guint count = json_array_get_length(items);
    for (int j = 0; j < 2; j++) {
        /* Xóa nút cũ, giữ lại nhãn "không tìm thấy". */
        GtkWidget *child = gtk_widget_get_first_child(lists[j]);
        while (child) {
            GtkWidget *next = gtk_widget_get_next_sibling(child);
            if (child != empties[j]) gtk_box_remove(GTK_BOX(lists[j]), child);
            child = next;
        }
        GtkWidget *entry = g_object_get_data(G_OBJECT(lists[j]), "entry");
        for (guint i = 0; i < count; i++) {
            JsonObject *airport = json_array_get_object_element(items, i);
            const char *code = json_str(airport, "code");
            if (j == 0) g_hash_table_add(app->airport_codes, g_strdup(code));
            char *text = g_strdup_printf("%s (%s)", json_str(airport, "city"), code);
            GtkWidget *item = ui_button(text, "airport-popover-item", G_CALLBACK(on_airport_chosen), entry);
            g_object_set_data_full(G_OBJECT(item), "airport", text, g_free);
            g_object_set_data(G_OBJECT(item), "popover", g_object_get_data(G_OBJECT(lists[j]), "popover"));
            gtk_box_append(GTK_BOX(lists[j]), item);
        }
        gtk_label_set_text(GTK_LABEL(empties[j]), count ? "Không tìm thấy sân bay phù hợp." : "Server chưa có dữ liệu sân bay.");
        on_airport_query_changed(GTK_EDITABLE(entry), lists[j]);
    }
    if (parser) g_object_unref(parser);
}

void home_page_load_airports(App *app) {
    net_request(app, MSG_AIRPORT_LIST, g_strdup("{}"), on_airports_reply);
}

/* ========================================================================= */
/* Ô chọn ngày (lịch trong popover)                                           */
/* ========================================================================= */

static void on_calendar_day(GtkCalendar *calendar, gpointer entry) {
    GDateTime *day = gtk_calendar_get_date(calendar);
    char *text = g_date_time_format(day, "%Y-%m-%d");
    gtk_editable_set_text(GTK_EDITABLE(entry), text);
    g_free(text);
    g_date_time_unref(day);
    gtk_popover_popdown(GTK_POPOVER(g_object_get_data(G_OBJECT(calendar), "popover")));
}

static GtkWidget *date_field(const char *title, const char *initial, const char *placeholder, GtkWidget **entry_out) {
    GtkWidget *field = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(field, "search-field");
    gtk_widget_set_hexpand(field, TRUE);

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_widget_set_hexpand(content, TRUE);
    gtk_box_append(GTK_BOX(content), ui_label(title, "search-caption"));
    GtkWidget *entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(entry), initial ? initial : "");
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), placeholder);
    gtk_entry_set_has_frame(GTK_ENTRY(entry), FALSE);
    gtk_editable_set_width_chars(GTK_EDITABLE(entry), 10);
    gtk_widget_add_css_class(entry, "search-entry");
    gtk_box_append(GTK_BOX(content), entry);

    GtkWidget *popover = gtk_popover_new();
    gtk_widget_set_parent(popover, field);
    GtkWidget *calendar = gtk_calendar_new();
    g_object_set_data(G_OBJECT(calendar), "popover", popover);
    g_signal_connect(calendar, "day-selected", G_CALLBACK(on_calendar_day), entry);
    gtk_popover_set_child(GTK_POPOVER(popover), calendar);

    GtkWidget *icon = gtk_button_new();
    gtk_widget_add_css_class(icon, "search-icon-btn");
    gtk_button_set_child(GTK_BUTTON(icon), gtk_image_new_from_resource("/vn/ltm/flight/calendar.svg"));
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(icon, "Bấm để chọn ngày");
    g_signal_connect(icon, "clicked", G_CALLBACK(on_open_popover), popover);

    gtk_box_append(GTK_BOX(field), icon);
    gtk_box_append(GTK_BOX(field), content);
    *entry_out = entry;
    return field;
}

/* ========================================================================= */
/* Bấm "Tìm chuyến"                                                          */
/* ========================================================================= */

/* "Ha Noi (HAN)" hoặc "han" -> "HAN". Trả về chuỗi cần g_free. */
static char *airport_code(const char *text) {
    const char *open = strrchr(text, '(');
    char *code = (open && strlen(open) == 5) ? g_strndup(open + 1, 3) : g_strstrip(g_strdup(text));
    for (char *p = code; *p; p++) *p = g_ascii_toupper(*p);
    return code;
}

static gboolean valid_airport(App *app, const char *code) {
    if (strlen(code) != 3) return FALSE;
    for (int i = 0; i < 3; i++) if (!g_ascii_isalpha(code[i])) return FALSE;
    return !app->airport_codes || g_hash_table_contains(app->airport_codes, code);
}

/* Ngày YYYY-MM-DD hợp lệ và nằm trong [hôm nay, hôm nay + 1 năm]. */
static gboolean valid_date(const char *text, GDateTime *not_before) {
    char *iso = g_strdup_printf("%sT00:00:00+07:00", text);
    GDateTime *day = g_date_time_new_from_iso8601(iso, NULL);
    g_free(iso);
    if (!day) return FALSE;
    GDateTime *limit = g_date_time_add_years(not_before, 1);
    gboolean ok = g_date_time_compare(day, not_before) >= 0 && g_date_time_compare(day, limit) <= 0;
    g_date_time_unref(limit);
    g_date_time_unref(day);
    return ok;
}

static void on_search_clicked(GtkWidget *widget, gpointer data) {
    (void)widget;
    App *app = data;
    char *from = airport_code(gtk_editable_get_text(GTK_EDITABLE(app->from)));
    char *to = airport_code(gtk_editable_get_text(GTK_EDITABLE(app->to)));
    const char *date = gtk_editable_get_text(GTK_EDITABLE(app->date));
    const char *return_date = gtk_editable_get_text(GTK_EDITABLE(app->return_date));
    int adults = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->adults));
    int children = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->children));
    int infants = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(app->infants));

    GDateTime *now = g_date_time_new_now_local();
    GDateTime *today = g_date_time_new_local(g_date_time_get_year(now), g_date_time_get_month(now),
                                             g_date_time_get_day_of_month(now), 0, 0, 0);

    const char *error = NULL;
    if (!valid_airport(app, from)) error = "Điểm đi chưa hợp lệ. Hãy chọn sân bay trong danh sách.";
    else if (!valid_airport(app, to)) error = "Điểm đến chưa hợp lệ. Hãy chọn sân bay trong danh sách.";
    else if (strcmp(from, to) == 0) error = "Điểm đi và điểm đến phải khác nhau.";
    else if (!valid_date(date, today)) error = "Ngày đi phải theo dạng YYYY-MM-DD, từ hôm nay đến 1 năm tới.";
    else if (*return_date && (!valid_date(return_date, today) || strcmp(return_date, date) < 0))
        error = "Ngày về phải sau ngày đi (hoặc để trống).";
    else if (adults + children > 9) error = "Tối đa 9 hành khách có ghế (người lớn + trẻ em).";
    else if (infants > adults) error = "Mỗi em bé cần đi kèm một người lớn.";

    g_date_time_unref(today);
    g_date_time_unref(now);
    app_set_inline_error(home.search_error, error);
    if (error) {
        app_set_status(app, error);
    } else {
        flights_page_search(app, from, to, date, return_date);
    }
    g_free(from);
    g_free(to);
}

static void on_swap_clicked(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;
    char *from = g_strdup(gtk_editable_get_text(GTK_EDITABLE(app->from)));
    gtk_editable_set_text(GTK_EDITABLE(app->from), gtk_editable_get_text(GTK_EDITABLE(app->to)));
    gtk_editable_set_text(GTK_EDITABLE(app->to), from);
    g_free(from);
}

const char *home_page_selected_class(App *app) {
    static const char *CLASS_CODES[] = {"economy", "business", "firstClass"};
    guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(app->flight_class));
    return i < G_N_ELEMENTS(CLASS_CODES) ? CLASS_CODES[i] : "economy";
}

void home_page_focus_search(App *app) {
    app_show_page(app, PAGE_HOME);
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(home.scroll));
    gtk_adjustment_set_value(adj, gtk_adjustment_get_lower(adj));
    gtk_widget_grab_focus(app->from);
}

static void on_destination_clicked(GtkButton *button, gpointer data) {
    App *app = data;
    gtk_editable_set_text(GTK_EDITABLE(app->from), g_object_get_data(G_OBJECT(button), "from"));
    gtk_editable_set_text(GTK_EDITABLE(app->to), g_object_get_data(G_OBJECT(button), "to"));
    home_page_focus_search(app);
    gtk_widget_grab_focus(app->date);
    app_set_status(app, "Đã điền hành trình. Chọn ngày bay rồi bấm TÌM CHUYẾN.");
}

static void on_show_suggestions(GtkButton *button, gpointer data) {
    on_search_clicked(GTK_WIDGET(button), data);
}

/* ========================================================================= */
/* Dựng giao diện                                                             */
/* ========================================================================= */

static GtkWidget *search_card(App *app) {
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(card, "search-card");
    gtk_widget_set_margin_top(card, 22);

    /* Tab: chỉ "Mua vé" hoạt động; hai tab còn lại chờ handler server. */
    GtkWidget *tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(tabs, "search-tabs");
    GtkWidget *buy = gtk_button_new_with_label("✈  MUA VÉ");
    gtk_widget_add_css_class(buy, "search-tab-active");
    gtk_widget_set_hexpand(buy, TRUE);
    gtk_box_append(GTK_BOX(tabs), buy);
    const char *pending[] = {"▣  QUẢN LÝ ĐẶT VÉ", "◉  LÀM THỦ TỤC"};
    for (gsize i = 0; i < G_N_ELEMENTS(pending); i++) {
        GtkWidget *tab = gtk_button_new_with_label(pending[i]);
        gtk_widget_add_css_class(tab, "search-tab-pending");
        gtk_widget_set_hexpand(tab, TRUE);
        gtk_widget_set_sensitive(tab, FALSE);
        gtk_widget_set_tooltip_text(tab, "Chức năng đang phát triển.");
        gtk_box_append(GTK_BOX(tabs), tab);
    }
    gtk_box_append(GTK_BOX(card), tabs);

    /* Hàng 1: Từ ⇄ Đến | Ngày đi | Ngày về | TÌM */
    GtkWidget *form = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(form, "search-form");
    gtk_box_append(GTK_BOX(form), airport_field("Từ", "Ha Noi (HAN)", &app->from, &home.from_list, &home.from_empty));
    GtkWidget *swap = gtk_button_new();
    gtk_widget_add_css_class(swap, "swap-button");
    gtk_button_set_child(GTK_BUTTON(swap), gtk_image_new_from_resource("/vn/ltm/flight/swap.svg"));
    gtk_widget_set_tooltip_text(swap, "Đổi điểm đi và điểm đến");
    g_signal_connect(swap, "clicked", G_CALLBACK(on_swap_clicked), app);
    gtk_box_append(GTK_BOX(form), swap);
    gtk_box_append(GTK_BOX(form), airport_field("Đến", "Ho Chi Minh City (SGN)", &app->to, &home.to_list, &home.to_empty));

    GDateTime *now = g_date_time_new_now_local();
    GDateTime *tomorrow = g_date_time_add_days(now, 1);
    g_date_time_unref(now);
    char *tomorrow_text = g_date_time_format(tomorrow, "%Y-%m-%d");
    gtk_box_append(GTK_BOX(form), date_field("Ngày đi", tomorrow_text, "YYYY-MM-DD", &app->date));
    gtk_box_append(GTK_BOX(form), date_field("Ngày về", "", "Không bắt buộc", &app->return_date));
    g_free(tomorrow_text);
    g_date_time_unref(tomorrow);

    GtkWidget *submit = gtk_button_new();
    gtk_widget_add_css_class(submit, "search-submit");
    GtkWidget *submit_content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 7);
    gtk_widget_set_halign(submit_content, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(submit_content), gtk_image_new_from_resource("/vn/ltm/flight/search.svg"));
    gtk_box_append(GTK_BOX(submit_content), ui_label("TÌM CHUYẾN", NULL));
    gtk_button_set_child(GTK_BUTTON(submit), submit_content);
    g_signal_connect(submit, "clicked", G_CALLBACK(on_search_clicked), app);
    gtk_box_append(GTK_BOX(form), submit);
    gtk_box_append(GTK_BOX(card), form);

    /* Enter trong các ô cũng là tìm kiếm. */
    g_signal_connect(app->date, "activate", G_CALLBACK(on_search_clicked), app);
    g_signal_connect(app->return_date, "activate", G_CALLBACK(on_search_clicked), app);

    /* Hàng 2: số khách + hạng ghế */
    GtkWidget *options = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(options, "search-options");
    struct { const char *label; const char *hint; int min, max, value; GtkWidget **out; } spins[] = {
        {"Người lớn", "Từ 12 tuổi", 1, 9, 1, &app->adults},
        {"Trẻ em", "2–11 tuổi", 0, 8, 0, &app->children},
        {"Em bé", "Dưới 2 tuổi, ngồi cùng người lớn", 0, 9, 0, &app->infants},
    };
    for (gsize i = 0; i < G_N_ELEMENTS(spins); i++) {
        GtkWidget *caption = ui_label(spins[i].label, "search-caption");
        gtk_widget_set_valign(caption, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(caption, spins[i].hint);
        gtk_box_append(GTK_BOX(options), caption);
        *spins[i].out = gtk_spin_button_new_with_range(spins[i].min, spins[i].max, 1);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(*spins[i].out), spins[i].value);
        gtk_widget_set_tooltip_text(*spins[i].out, spins[i].hint);
        gtk_box_append(GTK_BOX(options), *spins[i].out);
    }
    GtkWidget *class_caption = ui_label("Hạng ghế", "search-caption");
    gtk_widget_set_valign(class_caption, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(options), class_caption);
    /* Thứ tự mục phải khớp CLASS_CODES trong home_page_selected_class(). */
    app->flight_class = gtk_drop_down_new_from_strings(
        (const char *const[]){"Phổ thông", "Thương gia", "Hạng nhất", NULL});
    gtk_box_append(GTK_BOX(options), app->flight_class);
    gtk_box_append(GTK_BOX(options), ui_spacer());
    gtk_box_append(GTK_BOX(options), ui_label("◉  Một chiều", "trip-type"));
    gtk_box_append(GTK_BOX(card), options);

    home.search_error = ui_label("", "form-error");
    gtk_widget_add_css_class(home.search_error, "search-error");
    gtk_widget_set_visible(home.search_error, FALSE);
    gtk_box_append(GTK_BOX(card), home.search_error);
    return card;
}

static GtkWidget *hero_section(App *app) {
    GtkWidget *hero = gtk_overlay_new();
    gtk_widget_add_css_class(hero, "hero");
    gtk_widget_set_size_request(hero, -1, 610);
    gtk_overlay_set_child(GTK_OVERLAY(hero), hero_media_new());

    GtkWidget *scrim = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(scrim, "hero-scrim");
    gtk_overlay_add_overlay(GTK_OVERLAY(hero), scrim);

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 15);
    gtk_widget_add_css_class(content, "hero-content");
    gtk_widget_set_halign(content, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(content, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand(content, TRUE);
    gtk_widget_set_size_request(content, 1040, -1);
    const char *lines[][2] = {
        {"Hãy cùng khám phá", "hero-kicker"},
        {"Bạn muốn bay đến những đâu?", "hero-title"},
        {"Khám phá những điểm đến tuyệt đẹp cùng chúng tôi.", "hero-subtitle"},
    };
    for (gsize i = 0; i < G_N_ELEMENTS(lines); i++) {
        GtkWidget *label = ui_label(lines[i][0], lines[i][1]);
        gtk_widget_set_halign(label, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(content), label);
    }
    gtk_box_append(GTK_BOX(content), search_card(app));
    gtk_box_append(GTK_BOX(scrim), content);

    GtkWidget *controls = hero_media_controls();
    if (controls) gtk_box_append(GTK_BOX(scrim), controls);
    return hero;
}

static GtkWidget *feature_card(const char *icon, const char *title) {
    GtkWidget *card = ui_card("feature-card", 14);
    gtk_widget_set_hexpand(card, TRUE);
    GtkWidget *icon_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(icon_box, "feature-icon-wrapper");
    gtk_widget_set_size_request(icon_box, 64, 64);
    gtk_widget_set_halign(icon_box, GTK_ALIGN_CENTER);
    GtkWidget *symbol = ui_label(icon, "feature-icon-symbol");
    gtk_widget_set_hexpand(symbol, TRUE);
    gtk_widget_set_halign(symbol, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(icon_box), symbol);
    GtkWidget *label = ui_label(title, "feature-title");
    gtk_widget_set_halign(label, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(card), icon_box);
    gtk_box_append(GTK_BOX(card), label);
    return card;
}

static GtkWidget *destination_card(App *app, const char *image, const char *from, const char *to,
                                   const char *from_text, const char *to_text, const char *badge) {
    GtkWidget *button = gtk_button_new();
    gtk_widget_add_css_class(button, "destination-card");
    gtk_widget_set_hexpand(button, TRUE);
    gtk_widget_set_overflow(button, GTK_OVERFLOW_HIDDEN);
    g_object_set_data_full(G_OBJECT(button), "from", g_strdup(from), g_free);
    g_object_set_data_full(G_OBJECT(button), "to", g_strdup(to), g_free);
    g_signal_connect(button, "clicked", G_CALLBACK(on_destination_clicked), app);

    GtkWidget *overlay = gtk_overlay_new();
    GtkWidget *photo = ui_picture(image);
    gtk_widget_set_size_request(photo, 220, 275);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), photo);
    GtkWidget *caption = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(caption, "destination-caption");
    gtk_widget_set_valign(caption, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(caption), ui_label(badge, "destination-badge"));
    char *route = g_strdup_printf("%s → %s", from_text, to_text);
    gtk_box_append(GTK_BOX(caption), ui_label(route, "destination-title"));
    g_free(route);
    gtk_box_append(GTK_BOX(caption), ui_label("Điền vào form tìm chuyến  →", "destination-action"));
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), caption);
    gtk_button_set_child(GTK_BUTTON(button), overlay);
    return button;
}

static GtkWidget *partner_logo(const char *image) {
    GtkWidget *card = ui_card("partner-logo", 0);
    gtk_widget_set_hexpand(card, TRUE);
    GtkWidget *picture = ui_picture(image);
    gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_CONTAIN);
    gtk_widget_set_size_request(picture, 140, 64);
    gtk_box_append(GTK_BOX(card), picture);
    return card;
}

static GtkWidget *about_tile(const char *symbol, const char *title) {
    GtkWidget *tile = ui_card("about-tile", 10);
    gtk_widget_set_hexpand(tile, TRUE);
    gtk_box_append(GTK_BOX(tile), ui_label(symbol, "about-icon"));
    gtk_box_append(GTK_BOX(tile), ui_label(title, "about-tile-title"));
    return tile;
}

GtkWidget *home_page_new(App *app) {
    home.scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(home.scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(home.scroll), page);

    gtk_box_append(GTK_BOX(page), hero_section(app));

    /* Dịch vụ */
    GtkWidget *services = ui_card("section", 12);
    gtk_box_append(GTK_BOX(services), ui_label("TRẢI NGHIỆM CỦA BẠN", "section-kicker"));
    gtk_box_append(GTK_BOX(services), ui_label("Dịch vụ cho hành trình thuận tiện hơn", "section-title"));
    GtkWidget *cards = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    gtk_widget_set_margin_top(cards, 12);
    gtk_box_append(GTK_BOX(cards), feature_card("✈", "Chọn chỗ ngồi"));
    gtk_box_append(GTK_BOX(cards), feature_card("✦", "Hạng ghế linh hoạt"));
    gtk_box_append(GTK_BOX(cards), feature_card("₫", "Thanh toán nhanh"));
    gtk_box_append(GTK_BOX(cards), feature_card("✉", "Vé điện tử"));
    gtk_box_append(GTK_BOX(cards), feature_card("⚑", "Thông báo chuyến bay"));
    gtk_box_append(GTK_BOX(services), cards);
    gtk_box_append(GTK_BOX(page), services);

    /* Điểm đến: chỉ dùng tuyến có trong dữ liệu mẫu để bấm vào là tìm được chuyến. */
    GtkWidget *popular = ui_card("section", 16);
    GtkWidget *kicker = ui_label("ĐIỂM ĐẾN NỔI BẬT", "section-kicker");
    GtkWidget *title = ui_label("Các chuyến bay phổ biến nhất", "popular-title");
    GtkWidget *hint = ui_label("Chọn một điểm đến để điền nhanh hành trình. Giá và lịch bay lấy từ server khi bạn tìm kiếm.", "muted");
    gtk_widget_set_halign(kicker, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(title, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(hint, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(popular), kicker);
    gtk_box_append(GTK_BOX(popular), title);
    gtk_box_append(GTK_BOX(popular), hint);
    GtkWidget *destinations = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_widget_set_margin_top(destinations, 12);
    gtk_box_append(GTK_BOX(destinations), destination_card(app, "golden_bridge.jpg",
        "Ha Noi (HAN)", "Da Nang (DAD)", "Hà Nội", "Đà Nẵng", "PHỔ BIẾN"));
    gtk_box_append(GTK_BOX(destinations), destination_card(app, "phu-quoc.jpg",
        "Ho Chi Minh City (SGN)", "Phu Quoc (PQC)", "TP. Hồ Chí Minh", "Phú Quốc", "BIỂN ĐẢO"));
    gtk_box_append(GTK_BOX(destinations), destination_card(app, "quy-nhon.jpg",
        "Ho Chi Minh City (SGN)", "Nha Trang (CXR)", "TP. Hồ Chí Minh", "Nha Trang", "NGHỈ DƯỠNG"));
    gtk_box_append(GTK_BOX(destinations), destination_card(app, "bangkok.jpg",
        "Ha Noi (HAN)", "Ho Chi Minh City (SGN)", "Hà Nội", "TP. Hồ Chí Minh", "BAY NHIỀU NHẤT"));
    gtk_box_append(GTK_BOX(popular), destinations);
    gtk_box_append(GTK_BOX(page), popular);

    /* Giới thiệu */
    GtkWidget *intro = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 40);
    gtk_widget_add_css_class(intro, "intro-section");
    GtkWidget *intro_image = ui_picture("image-6.jpg");
    gtk_widget_set_size_request(intro_image, 380, 350);
    gtk_widget_set_hexpand(intro_image, TRUE);
    gtk_box_append(GTK_BOX(intro), intro_image);
    GtkWidget *intro_text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_hexpand(intro_text, TRUE);
    gtk_widget_set_valign(intro_text, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(intro_text), ui_label("HÃY ĐẾN VỚI CHÚNG TÔI", "section-kicker"));
    gtk_box_append(GTK_BOX(intro_text), ui_label("Tận hưởng chuyến bay của bạn cùng QAirline", "section-title"));
    gtk_box_append(GTK_BOX(intro_text), ui_label("Tìm chuyến, chọn ghế và thanh toán ngay trên ứng dụng desktop.", "muted"));
    gtk_box_append(GTK_BOX(intro_text), ui_label("✓  Sơ đồ ghế cập nhật theo thời gian thực", "intro-point"));
    gtk_box_append(GTK_BOX(intro_text), ui_label("✓  Giữ ghế 10 phút trong lúc thanh toán", "intro-point"));
    gtk_box_append(GTK_BOX(intro_text), ui_label("✓  Vé điện tử có mã đặt chỗ (PNR) ngay sau thanh toán", "intro-point"));
    GtkWidget *cta = ui_button("TÌM CHUYẾN BAY  →", "primary-button", G_CALLBACK(on_show_suggestions), app);
    gtk_widget_set_halign(cta, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(intro_text), cta);
    gtk_box_append(GTK_BOX(intro), intro_text);
    gtk_box_append(GTK_BOX(page), intro);

    /* Khối nền tối */
    GtkWidget *about = gtk_overlay_new();
    gtk_widget_add_css_class(about, "about-section");
    gtk_widget_set_size_request(about, -1, 390);
    gtk_overlay_set_child(GTK_OVERLAY(about), ui_picture("bg-1.jpg"));
    GtkWidget *about_row = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(about_row), 48);
    gtk_widget_add_css_class(about_row, "about-scrim");
    gtk_overlay_add_overlay(GTK_OVERLAY(about), about_row);
    GtkWidget *about_copy = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_hexpand(about_copy, TRUE);
    gtk_widget_set_valign(about_copy, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(about_copy), ui_label("BẠN ĐÃ SẴN SÀNG ĐỂ BAY CHƯA?", "about-kicker"));
    gtk_box_append(GTK_BOX(about_copy), ui_label("Đặt vé trong vài bước đơn giản", "about-title"));
    gtk_box_append(GTK_BOX(about_copy), ui_label("Ứng dụng kết nối trực tiếp tới server qua TCP, dữ liệu ghế và giá luôn mới nhất.", "about-text"));
    gtk_grid_attach(GTK_GRID(about_row), about_copy, 0, 0, 1, 1);
    GtkWidget *about_grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(about_grid), 12);
    gtk_grid_set_column_spacing(GTK_GRID(about_grid), 12);
    gtk_widget_set_hexpand(about_grid, TRUE);
    gtk_widget_set_valign(about_grid, GTK_ALIGN_CENTER);
    gtk_grid_attach(GTK_GRID(about_grid), about_tile("✈", "1. Tìm chuyến bay"), 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(about_grid), about_tile("☺", "2. Nhập hành khách"), 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(about_grid), about_tile("▦", "3. Chọn ghế ngồi"), 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(about_grid), about_tile("✓", "4. Thanh toán, nhận vé"), 1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(about_row), about_grid, 1, 0, 1, 1);
    gtk_box_append(GTK_BOX(page), about);

    /* Hãng bay */
    GtkWidget *partners = ui_card("partners-section", 16);
    gtk_box_append(GTK_BOX(partners), ui_label("CÁC HÃNG BAY NỔI BẬT", "partners-title"));
    GtkWidget *logos = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
    gtk_box_append(GTK_BOX(logos), partner_logo("vietnam_airline.png"));
    gtk_box_append(GTK_BOX(logos), partner_logo("vietjet.png"));
    gtk_box_append(GTK_BOX(logos), partner_logo("china_airline.png"));
    gtk_box_append(GTK_BOX(logos), partner_logo("hongkong_airline.png"));
    gtk_box_append(GTK_BOX(partners), logos);
    gtk_box_append(GTK_BOX(page), partners);

    return home.scroll;
}
