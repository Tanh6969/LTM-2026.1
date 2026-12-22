/**
 * @file step_passengers.c
 * @brief Bước 2 — Hành khách: thông tin liên hệ (nhận vé) và thông tin từng hành khách.
 *
 * Kiểm tra ở client cùng quy tắc với server (booking_validate.go) để báo lỗi ngay:
 *   - Liên hệ: họ tên, email đúng dạng, SĐT 10 chữ số
 *   - Hành khách: họ, tên, giới tính, ngày sinh; tuổi khớp loại khách tính theo NGÀY BAY
 *     (Người lớn ≥ 12, Trẻ em 2–11, Em bé < 2); CCCD/hộ chiếu bắt buộc với người lớn.
 * Server vẫn kiểm tra lại toàn bộ khi nhận BOOKING_CREATE.
 *
 * Dữ liệu chỉ được ghi vào g_booking khi MỌI ô đều hợp lệ (bấm "Tiếp tục"); nhập dở rồi
 * quay lại bước 1 thì chữ vẫn còn trong ô vì form chỉ dựng lại khi có đơn mới
 * (so g_booking.generation). Đã đăng nhập thì gửi MSG_PROFILE để tự điền các ô còn trống.
 */
#include "booking/booking_steps.h"  /* g_booking, Passenger, PAX_*, MAX_PASSENGERS, booking_go */

#include <stdio.h>                  /* sscanf: tách ngày/tháng/năm từ chuỗi ngày sinh */
#include <string.h>                 /* strlen, strcmp */

#include "net/protocol.h"           /* MSG_PROFILE: lấy hồ sơ để tự điền */
#include "net/request.h"            /* net_request */
#include "ui/widgets.h"             /* ui_field, ui_card, ui_label, ui_button, ui_spacer, ui_clear_box */
#include "util/format.h"            /* fmt_time: lấy ngày bay theo giờ Việt Nam */
#include "util/json_util.h"         /* json_parse_object, json_str: đọc phản hồi hồ sơ */

/* Ô nhập của một hành khách (gender là GtkDropDown, error là nhãn lỗi riêng của thẻ). */
typedef struct {
    GtkWidget *last, *first, *gender, *birth, *id_number, *error;
} PassengerForm;

static struct {
    GtkWidget *banner;           /**< lỗi chung ở đầu bước */
    GtkWidget *forms_box;        /**< chứa các thẻ hành khách (dựng lại khi có đơn mới) */
    GtkWidget *contact_name, *contact_email, *contact_phone, *contact_error;
    PassengerForm forms[MAX_PASSENGERS]; /**< forms[i] ứng với g_booking.pax[i] */
    guint built_generation;      /**< đơn mà form hiện tại đang thuộc về */
} s2;

/* Thứ tự trong ô chọn giới tính; mục 0 là "chưa chọn". */
static const char *GENDER_CODES[] = {"", "Male", "Female", "Other"};

/* Hiện (hoặc ẩn khi NULL) dải lỗi chung ở đầu bước. step_seats.c cũng gọi hàm này khi
 * server trả lỗi thông tin hành khách lúc BOOKING_CREATE và đưa người dùng quay về đây. */
void step_passengers_show_error(const char *message) {
    app_set_inline_error(s2.banner, message);
}

/* ========================================================================= */
/* Kiểm tra dữ liệu                                                           */
/* ========================================================================= */

/* Nhận "05/12/1990", "5/12/1990" hoặc "1990-12-05"; ghi ra "1990-12-05". */
static gboolean parse_birth(const char *text, char out[11]) {
    int d = 0, m = 0, y = 0;
    char tail;  /* Bắt ký tự thừa phía sau: "05/12/1990x" cho 4 giá trị nên bị loại. */
    /* sscanf phải đọc ĐÚNG 3 số. Thử dạng D/M/Y trước, không khớp thì thử Y-M-D. */
    if (sscanf(text, "%d/%d/%d%c", &d, &m, &y, &tail) != 3 &&
        sscanf(text, "%d-%d-%d%c", &y, &m, &d, &tail) != 3)
        return FALSE;
    /* g_date_valid_dmy loại ngày không tồn tại như 31/02 hoặc 29/02 năm không nhuận. */
    if (y < 1900 || !g_date_valid_dmy((GDateDay)d, (GDateMonth)m, (GDateYear)y)) return FALSE;
    g_snprintf(out, 11, "%04d-%02d-%02d", y, m, d);
    return TRUE;
}

/* Tuổi tròn tại ngày bay. birth và flight_day đều dạng YYYY-MM-DD. */
static int age_on(const char *birth, const char *flight_day) {
    int by, bm, bd, fy, fm, fd;
    sscanf(birth, "%d-%d-%d", &by, &bm, &bd);
    sscanf(flight_day, "%d-%d-%d", &fy, &fm, &fd);
    int age = fy - by;
    /* Chưa tới sinh nhật trong năm bay thì chưa tròn tuổi đó. */
    if (fm < bm || (fm == bm && fd < bd)) age--;
    return age;
}

/* Số CCCD/hộ chiếu hợp lệ: 6–20 ký tự, chỉ chữ cái ASCII hoặc chữ số (không dấu cách). */
static gboolean valid_id_number(const char *s) {
    size_t n = strlen(s);
    if (n < 6 || n > 20) return FALSE;
    for (size_t i = 0; i < n; i++) if (!g_ascii_isalnum(s[i])) return FALSE;
    return TRUE;
}

/* Nội dung hiện tại của ô nhập (chuỗi thuộc GTK, không g_free, chỉ dùng ngay). */
static const char *text_of(GtkWidget *entry) {
    return gtk_editable_get_text(GTK_EDITABLE(entry));
}

/* Đánh dấu ô sai (viền đỏ) hoặc bỏ đánh dấu. */
static void mark(GtkWidget *entry, gboolean invalid) {
    if (invalid) gtk_widget_add_css_class(entry, "entry-error");
    else gtk_widget_remove_css_class(entry, "entry-error");
}

/* Kiểm tra một hành khách; trả về câu lỗi (static) hoặc NULL; ghi kết quả vào @p out. */
static const char *check_passenger(int i, const char *flight_day, Passenger *out) {
    PassengerForm *f = &s2.forms[i];
    *out = g_booking.pax[i]; /* giữ loại khách và ghế đã chọn */

    /* Sao chép rồi g_strstrip để bỏ khoảng trắng hai đầu (không sửa được chuỗi của GTK). */
    char *last = g_strstrip(g_strdup(text_of(f->last)));
    char *first = g_strstrip(g_strdup(text_of(f->first)));
    char *id_number = g_strstrip(g_strdup(text_of(f->id_number)));
    g_strlcpy(out->last_name, last, sizeof out->last_name);
    g_strlcpy(out->first_name, first, sizeof out->first_name);
    g_strlcpy(out->id_number, id_number, sizeof out->id_number);
    guint gender = gtk_drop_down_get_selected(GTK_DROP_DOWN(f->gender));
    g_strlcpy(out->gender, gender < G_N_ELEMENTS(GENDER_CODES) ? GENDER_CODES[gender] : "", sizeof out->gender);

    /* Kiểm tra theo thứ tự, dừng ở lỗi ĐẦU TIÊN để mỗi thẻ chỉ hiện một câu lỗi.
     * Viền đỏ thì vẫn đánh dấu riêng cho từng ô sai. */
    const char *error = NULL;
    gboolean bad_birth = FALSE, bad_id = FALSE;
    mark(f->last, !*last);
    mark(f->first, !*first);
    if (!*last) error = "Chưa nhập họ.";
    else if (!*first) error = "Chưa nhập tên đệm và tên.";
    else if (!*out->gender) error = "Chưa chọn giới tính.";
    else if (!parse_birth(text_of(f->birth), out->birth)) {
        error = "Ngày sinh cần theo dạng DD/MM/YYYY, ví dụ 05/12/1990.";
        bad_birth = TRUE;
    } else {
        int age = age_on(out->birth, flight_day);
        if (age < 0) { error = "Ngày sinh sau ngày bay."; bad_birth = TRUE; }
        else if (out->type == PAX_ADULT && age < 12) { error = "Người lớn phải từ 12 tuổi trở lên (tính theo ngày bay)."; bad_birth = TRUE; }
        else if (out->type == PAX_CHILD && (age < 2 || age >= 12)) { error = "Trẻ em phải từ 2 đến 11 tuổi (tính theo ngày bay)."; bad_birth = TRUE; }
        else if (out->type == PAX_INFANT && age >= 2) { error = "Em bé phải dưới 2 tuổi (tính theo ngày bay)."; bad_birth = TRUE; }
        /* Người lớn bắt buộc có giấy tờ; trẻ em/em bé không bắt buộc nhưng nếu nhập thì
         * phải đúng dạng. */
        else if (out->type == PAX_ADULT && !valid_id_number(id_number)) {
            error = "Người lớn cần số CCCD hoặc hộ chiếu (6–20 chữ/số, không dấu cách).";
            bad_id = TRUE;
        } else if (*id_number && !valid_id_number(id_number)) {
            error = "Số giấy tờ chỉ gồm 6–20 chữ hoặc số.";
            bad_id = TRUE;
        }
    }
    mark(f->birth, bad_birth);
    mark(f->id_number, bad_id);
    app_set_inline_error(f->error, error);
    g_free(last); g_free(first); g_free(id_number);
    return error;
}

/*
 * Nút "Tiếp tục: Chọn ghế". Kiểm tra liên hệ + toàn bộ hành khách:
 *   - có lỗi: đánh dấu ô sai, hiện lỗi từng thẻ và dải lỗi chung; KHÔNG ghi gì vào g_booking;
 *   - hợp lệ: chép liên hệ và mảng checked[] vào g_booking rồi sang bước 3.
 * Kiểm tra vào mảng tạm checked[] để dữ liệu sai không lọt vào đơn.
 */
static void on_continue(GtkButton *button, gpointer data) {
    (void)button;
    App *app = data;

    /* Liên hệ */
    char *name = g_strstrip(g_strdup(text_of(s2.contact_name)));
    char *email = g_strstrip(g_strdup(text_of(s2.contact_email)));
    char *phone = g_strstrip(g_strdup(text_of(s2.contact_phone)));
    gboolean name_ok = *name != '\0';
    /* Email: "phần@phần.phần", không chứa khoảng trắng hay '@' thừa. SĐT: đúng 10 chữ số. */
    gboolean email_ok = g_regex_match_simple("^[^[:space:]@]+@[^[:space:]@]+\\.[^[:space:]@]+$", email, 0, 0);
    gboolean phone_ok = g_regex_match_simple("^[0-9]{10}$", phone, 0, 0);
    const char *contact_error = !name_ok ? "Nhập họ tên người liên hệ."
        : !email_ok ? "Email chưa đúng định dạng (vé điện tử gửi về email này)."
        : !phone_ok ? "Số điện thoại cần đúng 10 chữ số." : NULL;
    mark(s2.contact_name, !name_ok);
    mark(s2.contact_email, !email_ok);
    mark(s2.contact_phone, !phone_ok);
    app_set_inline_error(s2.contact_error, contact_error);

    /* Hành khách: kiểm tra hết để mọi thẻ đều hiện lỗi của nó.
     * Ngày bay lấy theo giờ Việt Nam (server có thể trả giờ UTC). */
    char *flight_day = fmt_time(g_booking.leg[LEG_OUT].departure, "%Y-%m-%d");
    Passenger checked[MAX_PASSENGERS];
    int first_bad = -1;
    /* Không dừng ở khách sai đầu tiên: mọi thẻ đều được kiểm tra để hiện lỗi cùng lúc;
     * first_bad chỉ ghi nhớ khách sai đầu tiên để nêu trong thông báo chung. */
    for (int i = 0; i < g_booking.count; i++)
        if (check_passenger(i, flight_day, &checked[i]) && first_bad < 0) first_bad = i;
    g_free(flight_day);

    if (contact_error || first_bad >= 0) {
        char *msg = contact_error
            ? g_strdup("Vui lòng kiểm tra lại thông tin liên hệ.")
            : g_strdup_printf("Vui lòng kiểm tra lại thông tin hành khách %d.", first_bad + 1);
        step_passengers_show_error(msg);
        app_set_status(app, msg);
        g_free(msg);
    } else {
        g_strlcpy(g_booking.contact_name, name, sizeof g_booking.contact_name);
        g_strlcpy(g_booking.contact_email, email, sizeof g_booking.contact_email);
        g_strlcpy(g_booking.contact_phone, phone, sizeof g_booking.contact_phone);
        for (int i = 0; i < g_booking.count; i++) g_booking.pax[i] = checked[i];
        step_passengers_show_error(NULL);
        booking_go(app, STEP_SEATS);
    }
    g_free(name); g_free(email); g_free(phone);
}

/* "Quay lại": về bước 1; chữ đã nhập vẫn nằm trong các ô. */
static void on_back(GtkButton *button, gpointer app) {
    (void)button;
    booking_go(app, STEP_FLIGHT);
}

/* ========================================================================= */
/* Tự điền từ hồ sơ thành viên                                                */
/* ========================================================================= */

/* Chỉ điền khi ô đang trống, để không ghi đè thứ người dùng đã gõ trong lúc chờ mạng. */
static void fill_if_empty(GtkWidget *entry, const char *value) {
    if (value && *value && !*text_of(entry)) gtk_editable_set_text(GTK_EDITABLE(entry), value);
}

/*
 * Nhận hồ sơ (MSG_PROFILE) của tài khoản đang đăng nhập và tự điền: liên hệ = chủ tài
 * khoản; hành khách 1 (nếu là người lớn và chưa nhập tên) = chủ tài khoản.
 * Lỗi thì bỏ qua lặng lẽ vì tự điền chỉ là tiện ích.
 */
static void on_profile_reply(App *app, const NetReply *reply) {
    (void)app;
    if (reply->error || reply->status) return; /* không sao, người dùng tự nhập */
    JsonParser *parser = NULL;
    JsonObject *p = json_parse_object(reply->body, &parser);
    if (!p) return;
    const char *first = json_str(p, "firstName"), *last = json_str(p, "lastName");
    char *full = g_strstrip(g_strdup_printf("%s %s", last, first));
    fill_if_empty(s2.contact_name, full);
    fill_if_empty(s2.contact_email, json_str(p, "email"));
    fill_if_empty(s2.contact_phone, json_str(p, "phoneNumber"));
    g_free(full);

    /* Hành khách 1 thường là chính chủ tài khoản. */
    PassengerForm *f = &s2.forms[0];
    if (g_booking.count > 0 && g_booking.pax[0].type == PAX_ADULT && !*text_of(f->last) && !*text_of(f->first)) {
        fill_if_empty(f->last, last);
        fill_if_empty(f->first, first);
        fill_if_empty(f->id_number, json_str(p, "identificationNumber"));
        const char *birth = json_str(p, "dateOfBirth"); /* YYYY-MM-DD */
        if (strlen(birth) >= 10) {
            /* Đổi "1990-12-05" sang "05/12/1990": %.2s/%.4s lấy đúng số ký tự từ vị trí
             * ngày (+8), tháng (+5), năm (+0). */
            char *shown = g_strdup_printf("%.2s/%.2s/%.4s", birth + 8, birth + 5, birth);
            fill_if_empty(f->birth, shown);
            g_free(shown);
        }
        const char *gender = json_str(p, "gender");
        /* Bắt đầu từ k = 1 vì mục 0 là "— Chọn —". */
        for (guint k = 1; k < G_N_ELEMENTS(GENDER_CODES); k++)
            if (strcmp(gender, GENDER_CODES[k]) == 0 && k != 3) /* "Other" là mặc định của hồ sơ, không tự chọn */
                gtk_drop_down_set_selected(GTK_DROP_DOWN(f->gender), k);
    }
    g_object_unref(parser);
}

/* ========================================================================= */
/* Dựng form                                                                  */
/* ========================================================================= */

/*
 * Dựng thẻ nhập cho hành khách thứ @p i (đếm từ 0) và lưu các ô vào s2.forms[i]:
 *   tiêu đề + chip loại khách + gợi ý độ tuổi
 *   hàng 1: Họ | Tên đệm và tên
 *   hàng 2: Giới tính | Ngày sinh | Giấy tờ (bắt buộc với người lớn)
 *   nhãn lỗi (ẩn)
 * Rồi điền sẵn dữ liệu đang có trong g_booking.pax[i].
 */
static GtkWidget *passenger_card(int i) {
    PassengerForm *f = &s2.forms[i];
    const Passenger *p = &g_booking.pax[i];
    GtkWidget *card = ui_card("content-card", 12);

    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    char *title = g_strdup_printf("Hành khách %d", i + 1);
    gtk_box_append(GTK_BOX(head), ui_label(title, "card-title"));
    g_free(title);
    gtk_box_append(GTK_BOX(head), ui_label(draft_type_label(p->type), "chip"));
    gtk_box_append(GTK_BOX(head), ui_spacer());
    const char *hint = p->type == PAX_ADULT ? "Từ 12 tuổi" : p->type == PAX_CHILD ? "Từ 2 đến 11 tuổi"
                                                                                  : "Dưới 2 tuổi · ngồi cùng người lớn";
    gtk_box_append(GTK_BOX(head), ui_label(hint, "muted"));
    gtk_box_append(GTK_BOX(card), head);

    GtkWidget *row1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    ui_field(row1, "HỌ *", "Ví dụ: Nguyễn", &f->last, FALSE);
    ui_field(row1, "TÊN ĐỆM VÀ TÊN *", "Ví dụ: Văn An", &f->first, FALSE);
    gtk_box_append(GTK_BOX(card), row1);

    GtkWidget *row2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *gender_group = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(gender_group), ui_label("GIỚI TÍNH *", "field-caption"));
    /* Thứ tự mục phải khớp GENDER_CODES ở đầu file. */
    f->gender = gtk_drop_down_new_from_strings((const char *const[]){"— Chọn —", "Nam", "Nữ", "Khác", NULL});
    gtk_widget_add_css_class(f->gender, "form-dropdown");
    gtk_box_append(GTK_BOX(gender_group), f->gender);
    gtk_box_append(GTK_BOX(row2), gender_group);
    ui_field(row2, "NGÀY SINH *", "DD/MM/YYYY", &f->birth, FALSE);
    ui_field(row2, p->type == PAX_ADULT ? "SỐ CCCD / HỘ CHIẾU *" : "SỐ GIẤY TỜ (KHÔNG BẮT BUỘC)",
             p->type == PAX_ADULT ? "12 chữ số CCCD" : "Giấy khai sinh / hộ chiếu", &f->id_number, FALSE);
    gtk_box_append(GTK_BOX(card), row2);

    f->error = ui_label("", "form-error");
    gtk_widget_set_visible(f->error, FALSE);
    gtk_box_append(GTK_BOX(card), f->error);

    /* Nạp lại dữ liệu đã có trong draft (khi quay lại bước này). */
    gtk_editable_set_text(GTK_EDITABLE(f->last), p->last_name);
    gtk_editable_set_text(GTK_EDITABLE(f->first), p->first_name);
    gtk_editable_set_text(GTK_EDITABLE(f->id_number), p->id_number);
    if (*p->birth) {
        char *shown = g_strdup_printf("%.2s/%.2s/%.4s", p->birth + 8, p->birth + 5, p->birth);
        gtk_editable_set_text(GTK_EDITABLE(f->birth), shown);
        g_free(shown);
    }
    for (guint k = 1; k < G_N_ELEMENTS(GENDER_CODES); k++)
        if (strcmp(p->gender, GENDER_CODES[k]) == 0) gtk_drop_down_set_selected(GTK_DROP_DOWN(f->gender), k);
    return card;
}

/*
 * Vào bước 2. Chỉ dựng lại form khi đơn đã đổi (generation khác): mỗi hành khách một thẻ,
 * xóa trắng liên hệ, ẩn lỗi, và nếu đã đăng nhập thì xin hồ sơ để tự điền.
 * Cùng đơn (vd. từ bước 3 quay lại) thì giữ nguyên mọi thứ đã nhập.
 */
void step_passengers_enter(App *app) {
    if (s2.built_generation == g_booking.generation) return; /* cùng đơn: giữ nguyên dữ liệu đã nhập */
    s2.built_generation = g_booking.generation;

    ui_clear_box(s2.forms_box);
    for (int i = 0; i < g_booking.count; i++) gtk_box_append(GTK_BOX(s2.forms_box), passenger_card(i));
    gtk_editable_set_text(GTK_EDITABLE(s2.contact_name), "");
    gtk_editable_set_text(GTK_EDITABLE(s2.contact_email), "");
    gtk_editable_set_text(GTK_EDITABLE(s2.contact_phone), "");
    app_set_inline_error(s2.contact_error, NULL);
    step_passengers_show_error(NULL);

    if (app->logged_in) net_request(app, MSG_PROFILE, g_strdup("{}"), on_profile_reply);
}

/*
 * Dựng khung bước 2 một lần lúc khởi động: tiêu đề, dải lỗi chung (ẩn), thẻ liên hệ,
 * hộp chứa các thẻ hành khách (rỗng, dựng ở enter) và hàng nút.
 */
GtkWidget *step_passengers_new(App *app) {
    GtkWidget *step = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_add_css_class(step, "booking-step");
    gtk_box_append(GTK_BOX(step), ui_label("Thông tin hành khách", "section-title"));
    gtk_box_append(GTK_BOX(step), ui_label("Nhập đúng họ tên như trên CCCD/hộ chiếu. Trường có dấu * là bắt buộc.", "muted"));

    s2.banner = ui_label("", "form-error-banner");
    gtk_widget_set_visible(s2.banner, FALSE);
    gtk_box_append(GTK_BOX(step), s2.banner);

    GtkWidget *contact = ui_card("content-card", 12);
    gtk_box_append(GTK_BOX(contact), ui_label("Thông tin liên hệ", "card-title"));
    gtk_box_append(GTK_BOX(contact), ui_label("Mã đặt chỗ và vé điện tử được gửi tới email này. Dùng email + mã đặt chỗ để tra cứu khi không đăng nhập.", "muted"));
    ui_field(contact, "HỌ TÊN NGƯỜI LIÊN HỆ *", "Ví dụ: Nguyễn Văn An", &s2.contact_name, FALSE);
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    ui_field(row, "EMAIL *", "ten@email.com", &s2.contact_email, FALSE);
    ui_field(row, "SỐ ĐIỆN THOẠI *", "10 chữ số", &s2.contact_phone, FALSE);
    /* input_purpose gợi ý bàn phím ảo/bộ gõ; max_length chặn gõ quá 10 số điện thoại. */
    gtk_entry_set_input_purpose(GTK_ENTRY(s2.contact_email), GTK_INPUT_PURPOSE_EMAIL);
    gtk_entry_set_input_purpose(GTK_ENTRY(s2.contact_phone), GTK_INPUT_PURPOSE_PHONE);
    gtk_entry_set_max_length(GTK_ENTRY(s2.contact_phone), 10);
    gtk_box_append(GTK_BOX(contact), row);
    s2.contact_error = ui_label("", "form-error");
    gtk_widget_set_visible(s2.contact_error, FALSE);
    gtk_box_append(GTK_BOX(contact), s2.contact_error);
    gtk_box_append(GTK_BOX(step), contact);

    s2.forms_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_box_append(GTK_BOX(step), s2.forms_box);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(actions, "step-actions");
    gtk_box_append(GTK_BOX(actions), ui_button("‹  Quay lại", "secondary-button", G_CALLBACK(on_back), app));
    gtk_box_append(GTK_BOX(actions), ui_spacer());
    gtk_box_append(GTK_BOX(actions), ui_button("Tiếp tục: Chọn ghế  ›", "primary-button", G_CALLBACK(on_continue), app));
    gtk_box_append(GTK_BOX(step), actions);
    return step;
}
