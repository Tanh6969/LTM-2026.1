/**
 * @file format.c
 * @brief Cài đặt định dạng hiển thị và bảng dịch mã lỗi.
 *
 * Hai nhóm việc:
 *   1. Định dạng dữ liệu server trả về cho dễ đọc: tiền VND có dấu chấm nghìn, giờ ISO-8601
 *      đổi sang giờ Việt Nam, thời lượng bay, tên hạng ghế/loại khách/trạng thái chuyến.
 *   2. Dịch lỗi: server (Go) trả lỗi dạng {"message":"MA_LOI"} hoặc "MA_LOI:chi tiết"
 *      (vd "SEAT_TAKEN:12A,12B"). App tra bảng ERRORS hoặc phân tích phần chi tiết để
 *      ra câu tiếng Việt; mã lạ thì hiện nguyên văn để không mất thông tin.
 *
 * Quy ước: hàm trả `char *` cấp phát mới (người gọi g_free); hàm trả `const char *`
 * trả chuỗi hằng (không giải phóng).
 */
#include "util/format.h"     /* khai báo các hàm fmt_*; kéo theo <glib.h> và NetReply */

#include <string.h>          /* strlen (đếm chữ số), strchr (tìm ':' trong mã lỗi) */
#include "util/json_util.h"  /* json_parse_object, json_str: đọc trường "message" của reply */

/*
 * Định dạng số tiền: 1250000 → "1.250.000 đ", -5000 → "-5.000 đ".
 * Cách làm: in trị tuyệt đối ra chuỗi chữ số, rồi chép từng chữ số sang kết quả, chèn
 * dấu '.' trước chữ số nào mà số chữ số còn lại phía sau (kể cả nó) chia hết cho 3.
 * Kết quả: chuỗi cấp phát mới, người gọi g_free.
 */
char *fmt_money(gint64 vnd) {
    char digits[32];  /* gint64 tối đa 19 chữ số, 32 byte là dư. */
    g_snprintf(digits, sizeof digits, "%" G_GINT64_FORMAT, vnd < 0 ? -vnd : vnd);

    GString *out = g_string_new(vnd < 0 ? "-" : "");
    size_t len = strlen(digits);
    for (size_t i = 0; i < len; i++) {
        if (i > 0 && (len - i) % 3 == 0) g_string_append_c(out, '.'); /* chấm phân cách nghìn */
        g_string_append_c(out, digits[i]);
    }
    g_string_append(out, " đ");
    return g_string_free(out, FALSE);  /* FALSE: giữ bộ đệm chuỗi để trả về. */
}

/*
 * Đổi chuỗi ISO-8601 (vd "2026-12-05T01:30:00Z") sang GDateTime giờ Việt Nam (UTC+7).
 * Dùng múi giờ cố định +7 thay vì múi giờ của máy, để giờ bay hiển thị đúng dù máy người
 * dùng đặt múi giờ khác.
 * Kết quả: GDateTime (người gọi g_date_time_unref); NULL nếu chuỗi rỗng hoặc sai định dạng.
 */
static GDateTime *to_vietnam_time(const char *iso) {
    if (!iso || !*iso) return NULL;
    /* Tham số 2 = NULL: chuỗi không ghi múi giờ thì coi như giờ địa phương của máy. */
    GDateTime *dt = g_date_time_new_from_iso8601(iso, NULL);
    if (!dt) return NULL;
    GTimeZone *tz = g_time_zone_new_offset(7 * 3600);  /* Độ lệch tính bằng giây. */
    GDateTime *local = g_date_time_to_timezone(dt, tz);
    g_time_zone_unref(tz);
    g_date_time_unref(dt);
    return local;
}

/*
 * Định dạng giờ theo mẫu của g_date_time_format, vd "%H:%M" → "08:30", "%d/%m" → "05/12".
 * Chuỗi ISO sai thì trả lại nguyên văn (thà hiện thô còn hơn hiện trống).
 * Kết quả: chuỗi cấp phát mới, người gọi g_free.
 */
char *fmt_time(const char *iso, const char *pattern) {
    GDateTime *local = to_vietnam_time(iso);
    if (!local) return g_strdup(iso ? iso : "");
    char *text = g_date_time_format(local, pattern);
    g_date_time_unref(local);
    return text;
}

/*
 * Ngày dạng dài: "Thứ Bảy, 05/12/2026".
 * g_date_time_get_day_of_week trả 1 = Thứ Hai ... 7 = Chủ Nhật, nên mảng weekdays có phần
 * tử 0 rỗng để đánh chỉ số trực tiếp.
 * Kết quả: chuỗi cấp phát mới, người gọi g_free.
 */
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

/*
 * Thời lượng bay: 125 → "2 giờ 5 phút", 120 → "2 giờ", 45 → "45 phút", ≤ 0 → "".
 * Kết quả: chuỗi cấp phát mới, người gọi g_free.
 */
char *fmt_duration(int minutes) {
    if (minutes <= 0) return g_strdup("");  /* Server không gửi thời lượng: không hiện gì. */
    if (minutes % 60 == 0) return g_strdup_printf("%d giờ", minutes / 60);
    if (minutes < 60) return g_strdup_printf("%d phút", minutes);
    return g_strdup_printf("%d giờ %d phút", minutes / 60, minutes % 60);
}

/* Tên hạng ghế tiếng Việt. Giá trị lạ/NULL rơi về "Phổ thông" (hạng mặc định). */
const char *fmt_class_name(const char *c) {
    if (g_strcmp0(c, "business") == 0) return "Thương gia";
    if (g_strcmp0(c, "firstClass") == 0) return "Hạng nhất";
    return "Phổ thông";
}

/* Loại hành khách tiếng Việt từ mã server ("adult"/"child"/"infant"). */
const char *fmt_passenger_type(const char *t) {
    if (g_strcmp0(t, "child") == 0) return "Trẻ em";
    if (g_strcmp0(t, "infant") == 0) return "Em bé";
    return "Người lớn";
}

/*
 * Trạng thái chuyến bay tiếng Việt. Trả "" cho trạng thái bình thường (vd "Scheduled",
 * "OnTime") để giao diện biết không cần hiện huy hiệu trạng thái.
 * Takeoff và Landing gộp chung là "Đang bay" vì với hành khách không cần phân biệt.
 */
const char *fmt_flight_status(const char *s) {
    if (g_strcmp0(s, "Delayed") == 0) return "Bị trễ";
    if (g_strcmp0(s, "Cancelled") == 0) return "Chuyến bị hủy";
    if (g_strcmp0(s, "Boarding") == 0) return "Đang lên máy bay";
    if (g_strcmp0(s, "Takeoff") == 0 || g_strcmp0(s, "Landing") == 0) return "Đang bay";
    if (g_strcmp0(s, "Landed") == 0) return "Đã hạ cánh";
    return "";
}

/* Giới tính tiếng Việt từ mã server ("Male"/"Female"/khác). */
const char *fmt_gender(const char *g) {
    if (g_strcmp0(g, "Male") == 0) return "Nam";
    if (g_strcmp0(g, "Female") == 0) return "Nữ";
    return "Khác";
}

/* ------------------------------------------------------------------------- */
/* Dịch mã lỗi                                                                */
/* ------------------------------------------------------------------------- */

/*
 * Bảng mã lỗi → câu tiếng Việt, cho các mã KHÔNG kèm chi tiết (so khớp nguyên chuỗi).
 * Mã viết hoa do tầng nghiệp vụ Go trả về; mã viết thường ("authentication required",
 * "unknown message type"...) là lỗi chung của tầng bridge Go
 * (backend/internal/infra/bridge/server.go), trước khi request tới nghiệp vụ.
 * Hai mã PAYMENT_DECLINED:* có dấu ':' nhưng vẫn để ở đây vì phần sau ':' là lý do cố
 * định, không phải dữ liệu thay đổi.
 * Thêm mã mới: chỉ cần thêm một dòng vào bảng.
 */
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

/*
 * Dịch tên trường bị lỗi trong mã INVALID_PASSENGER:<số thứ tự>:<trường>
 * (vd "INVALID_PASSENGER:2:idNumber") thành mô tả lỗi tiếng Việt.
 * Trường lạ/NULL (server không gửi phần trường) → câu chung chung.
 */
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

/*
 * Dịch mã lỗi có phần chi tiết sau dấu ':' (phần này thay đổi theo từng lần, nên không
 * thể đưa vào bảng ERRORS). Các dạng hỗ trợ:
 *   [RETURN_]SEAT_TAKEN:12A,12B      ghế vừa bị người khác giữ
 *   [RETURN_]SEAT_REQUIRED:<khách>   khách chưa chọn ghế
 *   [RETURN_]SEAT_DUPLICATE:<ghế>    một ghế chọn cho hai người
 *   SEAT_NOT_FOUND:<ghế>, SEAT_CLASS_MISMATCH:<ghế>
 *   INVALID_PASSENGER:<khách>:<trường>
 * Kết quả: câu tiếng Việt cấp phát mới; NULL nếu không có ':' hoặc mã không thuộc các dạng trên.
 */
static char *translate_detailed(const char *code) {
    const char *detail = strchr(code, ':');
    if (!detail) return NULL;
    detail++;  /* Bỏ qua dấu ':' để detail trỏ vào phần dữ liệu. */

    /* Ghế chiều về có mã riêng (RETURN_...) vì cùng mã ghế có thể có ở cả hai chuyến.
     * Cắt tiền tố đi để dùng chung các nhánh bên dưới, chỉ thêm chữ " chiều về" vào câu. */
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
        /* Tách tối đa 2 phần: parts[0] = số thứ tự khách, parts[1] = tên trường
         * (NULL nếu server không gửi; passenger_field chịu được NULL). */
        char **parts = g_strsplit(detail, ":", 2);
        char *text = g_strdup_printf("Hành khách %s: %s.", parts[0], passenger_field(parts[1]));
        g_strfreev(parts);
        return text;
    }
    return NULL;
}

/*
 * Lấy mã lỗi thô ở trường "message" của body reply (vd "SEAT_TAKEN:12A").
 * Các trang dùng hàm này khi cần rẽ nhánh theo mã (vd. SEAT_TAKEN thì tải lại sơ đồ ghế),
 * còn hiện cho người dùng thì dùng fmt_reply_error.
 * Kết quả: chuỗi cấp phát mới ("" nếu body không phải JSON hoặc không có "message"), cần g_free.
 */
char *reply_error_code(const NetReply *reply) {
    JsonParser *parser = NULL;
    JsonObject *obj = json_parse_object(reply->body, &parser);
    /* Sao chép TRƯỚC khi unref parser vì json_str trỏ vào bên trong cây JSON. */
    char *code = g_strdup(json_str(obj, "message"));
    if (parser) g_object_unref(parser);
    return code;
}

/*
 * Câu báo lỗi tiếng Việt cho một reply thất bại. Thứ tự ưu tiên:
 *   1. Lỗi mạng (reply->error, đã là tiếng Việt từ net_client) → dùng luôn.
 *   2. Mã khớp nguyên văn trong bảng ERRORS.
 *   3. Mã có chi tiết dịch được bằng translate_detailed.
 *   4. Mã lạ nhưng không rỗng → hiện nguyên mã (để còn biết lỗi gì mà báo lại).
 *   5. Không có mã → "Server trả lỗi <status>."
 * Kết quả: chuỗi cấp phát mới, người gọi g_free.
 */
char *fmt_reply_error(const NetReply *reply) {
    if (reply->error) return g_strdup(reply->error);

    char *code = reply_error_code(reply);
    char *text = NULL;
    /* Tìm tuần tự trong bảng; dừng ngay khi tìm thấy (điều kiện !text). */
    for (gsize i = 0; i < G_N_ELEMENTS(ERRORS) && !text; i++)
        if (g_strcmp0(code, ERRORS[i].code) == 0) text = g_strdup(ERRORS[i].text);
    if (!text) text = translate_detailed(code);
    if (!text && *code) text = g_strdup(code);
    if (!text) text = g_strdup_printf("Server trả lỗi %u.", reply->status);
    g_free(code);
    return text;
}
