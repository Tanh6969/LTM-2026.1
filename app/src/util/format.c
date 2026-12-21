/**
 * @file format.c
 * @brief Cài đặt định dạng hiển thị và bảng dịch mã lỗi.
 */
#include "util/format.h"

#include <string.h>
#include "util/json_util.h"

char *fmt_money(gint64 vnd) {
    char digits[32];
    g_snprintf(digits, sizeof digits, "%" G_GINT64_FORMAT, vnd < 0 ? -vnd : vnd);

    GString *out = g_string_new(vnd < 0 ? "-" : "");
    size_t len = strlen(digits);
    for (size_t i = 0; i < len; i++) {
        if (i > 0 && (len - i) % 3 == 0) g_string_append_c(out, '.'); /* chấm phân cách nghìn */
        g_string_append_c(out, digits[i]);
    }
    g_string_append(out, " đ");
    return g_string_free(out, FALSE);
}

/* Đổi ISO-8601 sang GDateTime giờ Việt Nam (UTC+7). NULL nếu chuỗi sai. */
static GDateTime *to_vietnam_time(const char *iso) {
    if (!iso || !*iso) return NULL;
    GDateTime *dt = g_date_time_new_from_iso8601(iso, NULL);
    if (!dt) return NULL;
    GTimeZone *tz = g_time_zone_new_offset(7 * 3600);
    GDateTime *local = g_date_time_to_timezone(dt, tz);
    g_time_zone_unref(tz);
    g_date_time_unref(dt);
    return local;
}

char *fmt_time(const char *iso, const char *pattern) {
    GDateTime *local = to_vietnam_time(iso);
    if (!local) return g_strdup(iso ? iso : "");
    char *text = g_date_time_format(local, pattern);
    g_date_time_unref(local);
    return text;
}

char *fmt_date_long(const char *iso) {
    static const char *weekdays[] = {"", "Thứ Hai", "Thứ Ba", "Thứ Tư", "Thứ Năm",
                                     "Thứ Sáu", "Thứ Bảy", "Chủ Nhật"};
    GDateTime *local = to_vietnam_time(iso);
    if (!local) return g_strdup(iso ? iso : "");
    char *date = g_date_time_format(local, "%d/%m/%Y");
    char *text = g_strdup_printf("%s, %s", weekdays[g_date_time_get_day_of_week(local)], date);
    g_free(date);
    g_date_time_unref(local);
    return text;
}

char *fmt_duration(int minutes) {
    if (minutes <= 0) return g_strdup("");
    if (minutes % 60 == 0) return g_strdup_printf("%d giờ", minutes / 60);
    if (minutes < 60) return g_strdup_printf("%d phút", minutes);
    return g_strdup_printf("%d giờ %d phút", minutes / 60, minutes % 60);
}

const char *fmt_class_name(const char *c) {
    if (g_strcmp0(c, "business") == 0) return "Thương gia";
    if (g_strcmp0(c, "firstClass") == 0) return "Hạng nhất";
    return "Phổ thông";
}

const char *fmt_passenger_type(const char *t) {
    if (g_strcmp0(t, "child") == 0) return "Trẻ em";
    if (g_strcmp0(t, "infant") == 0) return "Em bé";
    return "Người lớn";
}

const char *fmt_flight_status(const char *s) {
    if (g_strcmp0(s, "Delayed") == 0) return "Bị trễ";
    if (g_strcmp0(s, "Cancelled") == 0) return "Chuyến bị hủy";
    if (g_strcmp0(s, "Boarding") == 0) return "Đang lên máy bay";
    if (g_strcmp0(s, "Takeoff") == 0 || g_strcmp0(s, "Landing") == 0) return "Đang bay";
    if (g_strcmp0(s, "Landed") == 0) return "Đã hạ cánh";
    return "";
}

const char *fmt_gender(const char *g) {
    if (g_strcmp0(g, "Male") == 0) return "Nam";
    if (g_strcmp0(g, "Female") == 0) return "Nữ";
    return "Khác";
}

/* ------------------------------------------------------------------------- */
/* Dịch mã lỗi                                                                */
/* ------------------------------------------------------------------------- */

/* Mã lỗi không kèm chi tiết. */
static const struct { const char *code; const char *text; } ERRORS[] = {
    /* tài khoản */
    {"INVALID_REGISTRATION", "Thông tin chưa hợp lệ. Kiểm tra email, mật khẩu (ít nhất 8 ký tự gồm chữ và số) và SĐT 10 chữ số."},
    {"EMAIL_EXISTS", "Email này đã được đăng ký."},
    {"INVALID_CREDENTIALS", "Email hoặc mật khẩu không đúng."},
    {"ACCOUNT_TEMP_LOCKED", "Tài khoản tạm khóa do đăng nhập sai quá 5 lần. Thử lại sau 15 phút."},
    {"INVALID_OLD_PASSWORD", "Mật khẩu hiện tại không đúng."},
    {"INVALID_PASSWORD", "Mật khẩu mới cần ít nhất 8 ký tự, gồm chữ cái và chữ số."},
    {"INVALID_PROFILE", "Số điện thoại cần đúng 10 chữ số; hãy kiểm tra giới tính đã chọn."},
    {"INVALID_BIRTH_DATE", "Ngày sinh phải theo định dạng YYYY-MM-DD."},
    {"INVALID_SESSION", "Phiên đăng nhập hết hạn. Vui lòng đăng nhập lại."},
    {"authentication required", "Bạn cần đăng nhập để dùng chức năng này."},
    /* đặt vé */
    {"FLIGHT_NOT_FOUND", "Không tìm thấy chuyến bay. Hãy tìm lại chuyến khác."},
    {"FLIGHT_CLOSED", "Chuyến bay đã khởi hành hoặc bị hủy, không thể đặt vé."},
    {"RETURN_FLIGHT_NOT_FOUND", "Không tìm thấy chuyến chiều về hoặc chuyến này không bán hạng vé đã chọn."},
    {"INVALID_RETURN_FLIGHT", "Chuyến chiều về không hợp lệ: phải bay ngược hành trình và cất cánh sau khi chuyến đi hạ cánh."},
    {"INVALID_CLASS", "Hạng ghế không hợp lệ."},
    {"INVALID_CONTACT", "Thông tin liên hệ chưa hợp lệ: cần họ tên, email đúng định dạng và SĐT 10 chữ số."},
    {"INVALID_PASSENGERS", "Số hành khách không hợp lệ: cần ít nhất 1 người lớn, tối đa 9 người có ghế, số em bé không vượt số người lớn."},
    {"BOOKING_NOT_FOUND", "Không tìm thấy đơn đặt chỗ."},
    {"BOOKING_EXPIRED", "Đã hết thời gian giữ ghế. Vui lòng chọn lại ghế để đặt tiếp."},
    {"BOOKING_CONFIRMED", "Đơn này đã được thanh toán."},
    {"INVALID_BOOKING_REF", "Mã đặt chỗ gồm 6 ký tự và email liên hệ phải đúng định dạng."},
    {"BOOKING_NOT_CONFIRMED", "Đơn này chưa thanh toán, đã hết hạn hoặc đã hủy."},
    {"TICKET_RESEND_TOO_SOON", "Vé vừa được gửi lại. Vui lòng chờ 1 phút rồi thử lại."},
    {"FLIGHT_DEPARTED", "Chuyến bay đã khởi hành nên không thực hiện được."},
    /* quản trị chuyến bay */
    {"FORBIDDEN", "Chỉ tài khoản quản trị được dùng chức năng này."},
    {"admin privileges required", "Chỉ tài khoản quản trị được dùng chức năng này."},
    {"FLIGHT_ALREADY_CANCELLED", "Chuyến bay này đã bị hủy trước đó."},
    {"INVALID_DELAY", "Số phút trễ phải từ 1 đến 1440."},
    {"INVALID_NEW_DEPARTURE", "Giờ khởi hành mới phải theo dạng YYYY-MM-DD HH:MM, ở tương lai và khác giờ hiện tại."},
    {"INVALID_REASON", "Lý do dài quá 300 ký tự."},
    /* thanh toán */
    {"INVALID_CARD", "Số thẻ thử nghiệm không hợp lệ."},
    {"INVALID_WALLET", "Ví điện tử không được hỗ trợ."},
    {"INVALID_PAYMENT_METHOD", "Phương thức thanh toán không hợp lệ."},
    {"PAYMENT_DECLINED:CARD_DECLINED", "Ngân hàng (mô phỏng) từ chối thẻ này. Hãy chọn thẻ khác hoặc ví điện tử."},
    {"PAYMENT_DECLINED:INSUFFICIENT_FUNDS", "Thẻ không đủ số dư (mô phỏng). Hãy chọn thẻ khác hoặc ví điện tử."},
    /* chung */
    {"unknown message type", "Server chưa hỗ trợ chức năng này. Hãy cập nhật server Go."},
    {"internal server error", "Server gặp lỗi nội bộ. Vui lòng thử lại."},
    {"request timed out", "Server xử lý quá lâu. Vui lòng thử lại."},
};

/* Tên trường trong INVALID_PASSENGER:<n>:<trường> */
static const char *passenger_field(const char *field) {
    if (!g_strcmp0(field, "firstName")) return "tên chưa hợp lệ";
    if (!g_strcmp0(field, "lastName")) return "họ chưa hợp lệ";
    if (!g_strcmp0(field, "gender")) return "chưa chọn giới tính";
    if (!g_strcmp0(field, "dateOfBirth")) return "ngày sinh không hợp lệ";
    if (!g_strcmp0(field, "age")) return "tuổi không khớp loại khách (Người lớn từ 12 tuổi, Trẻ em 2–11 tuổi, Em bé dưới 2 tuổi)";
    if (!g_strcmp0(field, "idNumber")) return "số CCCD/hộ chiếu cần 6–20 chữ hoặc số";
    if (!g_strcmp0(field, "seatCode")) return "em bé không có ghế riêng";
    if (!g_strcmp0(field, "returnSeatCode")) return "ghế chiều về không hợp lệ";
    return "thông tin chưa hợp lệ";
}

/* Dịch mã có phần chi tiết sau dấu ':' */
static char *translate_detailed(const char *code) {
    const char *detail = strchr(code, ':');
    if (!detail) return NULL;
    detail++;

    /* Ghế chiều về có mã riêng (RETURN_...) vì cùng mã ghế có thể có ở cả hai chuyến. */
    gboolean back = g_str_has_prefix(code, "RETURN_");
    const char *leg = back ? " chiều về" : "";
    if (back) code += strlen("RETURN_");

    if (g_str_has_prefix(code, "SEAT_TAKEN:")) {
        char **seats = g_strsplit(detail, ",", -1);   /* "12A,12B" -> "12A, 12B" */
        char *list = g_strjoinv(", ", seats);
        g_strfreev(seats);
        char *text = g_strdup_printf("Ghế%s %s vừa được khách khác giữ. Sơ đồ đã cập nhật, vui lòng chọn ghế khác.", leg, list);
        g_free(list);
        return text;
    }
    if (g_str_has_prefix(code, "SEAT_REQUIRED:"))
        return g_strdup_printf("Hành khách %s chưa chọn ghế%s.", detail, leg);
    if (g_str_has_prefix(code, "SEAT_DUPLICATE:"))
        return g_strdup_printf("Ghế%s %s đang được chọn cho hai hành khách.", leg, detail);
    if (g_str_has_prefix(code, "SEAT_NOT_FOUND:"))
        return g_strdup_printf("Ghế %s không tồn tại trên chuyến bay.", detail);
    if (g_str_has_prefix(code, "SEAT_CLASS_MISMATCH:"))
        return g_strdup_printf("Ghế %s không thuộc hạng vé bạn đã chọn.", detail);
    if (g_str_has_prefix(code, "INVALID_PASSENGER:")) {
        char **parts = g_strsplit(detail, ":", 2);
        char *text = g_strdup_printf("Hành khách %s: %s.", parts[0], passenger_field(parts[1]));
        g_strfreev(parts);
        return text;
    }
    return NULL;
}

char *reply_error_code(const NetReply *reply) {
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    char *code = g_strdup(json_str(obj, "message"));
    if (parser) g_object_unref(parser);
    return code;
}

char *fmt_reply_error(const NetReply *reply) {
    if (reply->error) return g_strdup(reply->error);

    char *code = reply_error_code(reply);
    char *text = NULL;
    for (gsize i = 0; i < G_N_ELEMENTS(ERRORS) && !text; i++)
        if (g_strcmp0(code, ERRORS[i].code) == 0) text = g_strdup(ERRORS[i].text);
    if (!text) text = translate_detailed(code);
    if (!text && *code) text = g_strdup(code);
    if (!text) text = g_strdup_printf("Server trả lỗi %u.", reply->status);
    g_free(code);
    return text;
}
