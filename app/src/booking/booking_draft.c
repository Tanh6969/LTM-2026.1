/**
 * @file booking_draft.c
 * @brief Cài đặt các hàm trên BookingDraft.
 *
 * Vai trò: "bộ nhớ" của luồng đặt vé. Các bước 1→5 (step_*.c) không giữ dữ liệu trong
 * widget mà đọc/ghi biến toàn cục g_booking ở đây, nên:
 *   - quay lại bước trước vẫn còn dữ liệu đã nhập;
 *   - tính tiền, liệt kê ghế, tạo payload gửi server đều dựa trên một nguồn duy nhất.
 *
 * File này không đụng tới GTK hay mạng: chỉ là dữ liệu + phép tính thuần, dễ kiểm tra.
 * Giá tính ở client chỉ để hiển thị trước; số tiền thật luôn lấy từ server sau
 * BOOKING_CREATE (total_amount).
 */
#include "booking/booking_draft.h"  /* BookingDraft, Passenger, FlightLeg, LEG_*, PAX_*; kéo theo <glib.h> */

#include <string.h>                 /* memset (xóa đơn cũ), strcmp (so mã chuyến) */
#include "util/json_util.h"         /* json_begin, json_add_str, json_finish: dựng payload BOOKING_CREATE */

/* Đơn đang đặt, duy nhất trong app. Biến toàn cục có thời gian sống tĩnh nên ban đầu
 * đã được khởi tạo toàn 0 (generation = 0, leg_count = 0). */
BookingDraft g_booking;

/*
 * Bắt đầu một đơn mới, xóa sạch đơn cũ.
 * Tham số: flight_id        - mã chuyến chiều đi (bắt buộc).
 *          return_flight_id - mã chuyến chiều về; NULL/"" = một chiều.
 *          adults, children, infants - số khách theo loại (lấy từ form tìm kiếm).
 *          flight_class     - "economy" | "business" | "firstClass"; rỗng thì mặc định economy.
 * Số khách được kẹp lại cho hợp lệ:
 *   1 ≤ người lớn ≤ 9; người lớn + trẻ em ≤ 9 (số ghế tối đa); em bé ≤ người lớn
 *   (mỗi em bé ngồi lòng một người lớn).
 */
void draft_reset(const char *flight_id, const char *return_flight_id,
                 int adults, int children, int infants, const char *flight_class) {
    /* Tăng generation để các bước nhận ra "đơn mới" và dựng lại form; phải nhớ giá trị cũ
     * trước memset vì memset xóa luôn trường này. */
    guint generation = g_booking.generation + 1;
    memset(&g_booking, 0, sizeof g_booking);
    g_booking.generation = generation;

    /* g_strlcpy luôn kết thúc bằng '\0' và cắt bớt nếu chuỗi dài hơn mảng đích. */
    g_strlcpy(g_booking.leg[LEG_OUT].flight_id, flight_id ? flight_id : "", sizeof g_booking.leg[LEG_OUT].flight_id);
    g_booking.leg_count = 1;
    if (return_flight_id && *return_flight_id) {
        /* Có chuyến về → đơn khứ hồi, chặng 1 dùng cùng hạng vé và cùng hành khách. */
        g_strlcpy(g_booking.leg[LEG_BACK].flight_id, return_flight_id, sizeof g_booking.leg[LEG_BACK].flight_id);
        g_booking.leg_count = 2;
    }
    g_strlcpy(g_booking.flight_class, flight_class && *flight_class ? flight_class : "economy",
              sizeof g_booking.flight_class);
    g_booking.adults = CLAMP(adults, 1, 9);
    g_booking.children = CLAMP(children, 0, 9 - g_booking.adults);  /* Tổng người có ghế ≤ 9. */
    g_booking.infants = CLAMP(infants, 0, g_booking.adults);        /* Một người lớn bế một em bé. */
    g_booking.count = g_booking.adults + g_booking.children + g_booking.infants;
    g_booking.hold_minutes = 10;  /* Mặc định; server có thể trả giá trị khác trong sơ đồ ghế. */

    /* Xếp loại hành khách theo thứ tự cố định: người lớn → trẻ em → em bé.
     * Bước nhập hành khách và bước chọn ghế đều dựa vào thứ tự này
     * (em bé luôn nằm cuối mảng nên các ghế chỉ cần gán cho draft_seated_count() người đầu). */
    int i = 0;
    for (int k = 0; k < g_booking.adults; k++) g_booking.pax[i++].type = PAX_ADULT;
    for (int k = 0; k < g_booking.children; k++) g_booking.pax[i++].type = PAX_CHILD;
    for (int k = 0; k < g_booking.infants; k++) g_booking.pax[i++].type = PAX_INFANT;
}

/* TRUE nếu đơn có 2 chặng (khứ hồi). */
gboolean draft_is_round_trip(void) {
    return g_booking.leg_count == 2;
}

/*
 * Kiểm tra mọi chặng đã nhận thông tin chuyến + giá từ SEAT_MAP_GET chưa.
 * Khứ hồi cần CẢ HAI phản hồi về; bước 1 chỉ hiện thông tin khi hàm này trả TRUE.
 * Trả FALSE khi chưa có đơn nào (leg_count == 0).
 */
gboolean draft_loaded(void) {
    for (int l = 0; l < g_booking.leg_count; l++)
        if (!g_booking.leg[l].loaded) return FALSE;
    return g_booking.leg_count > 0;
}

/*
 * Tìm chặng có mã chuyến @p flight_id.
 * Dùng khi nhận push SEAT_MAP_CHANGED hoặc phản hồi sơ đồ ghế để biết dữ liệu thuộc chặng nào.
 * Kết quả: LEG_OUT / LEG_BACK; -1 nếu chuyến không thuộc đơn đang đặt (hoặc flight_id NULL).
 */
int draft_leg_of(const char *flight_id) {
    for (int l = 0; l < g_booking.leg_count; l++)
        if (flight_id && strcmp(g_booking.leg[l].flight_id, flight_id) == 0) return l;
    return -1;
}

/* Tiêu đề chặng để hiện trên giao diện. Một chiều không cần phân biệt nên trả "Chuyến bay". */
const char *draft_leg_title(int leg) {
    if (!draft_is_round_trip()) return "Chuyến bay";
    return leg == LEG_BACK ? "Chiều về" : "Chiều đi";
}

/*
 * Giá vé một hành khách trên chặng @p leg, theo tỉ lệ giống server:
 *   người lớn 100% · trẻ em 75% · em bé 10% giá người lớn (fare).
 * Nhân trước rồi chia (fare * 75 / 100) để giữ độ chính xác số nguyên; đơn vị là đồng.
 */
gint64 draft_leg_price(int leg, PassengerType type) {
    gint64 fare = g_booking.leg[leg].fare;
    switch (type) {
    case PAX_CHILD:  return fare * 75 / 100;
    case PAX_INFANT: return fare * 10 / 100;
    default:         return fare;
    }
}

/* Giá vé một hành khách cho cả hành trình: cộng giá các chặng (1 hoặc 2). */
gint64 draft_ticket_price(PassengerType type) {
    gint64 sum = 0;
    for (int l = 0; l < g_booking.leg_count; l++) sum += draft_leg_price(l, type);
    return sum;
}

/*
 * Tổng tiền của đơn.
 * Đã giữ chỗ/đã thanh toán: dùng total_amount server trả về (nguồn sự thật, đã tính mọi
 * quy tắc giá phía server). Chưa giữ chỗ: ước tính tại client bằng cách cộng giá từng khách.
 */
gint64 draft_total(void) {
    if (g_booking.holding || g_booking.paid) return g_booking.total_amount;
    gint64 total = 0;
    for (int i = 0; i < g_booking.count; i++) total += draft_ticket_price(g_booking.pax[i].type);
    return total;
}

/* Số hành khách cần ghế: em bé ngồi cùng người lớn nên không tính. */
int draft_seated_count(void) {
    return g_booking.adults + g_booking.children;
}

/* Mã loại khách gửi lên server trong payload ("type"). */
const char *draft_type_code(PassengerType type) {
    return type == PAX_CHILD ? "child" : type == PAX_INFANT ? "infant" : "adult";
}

/* Nhãn tiếng Việt của loại khách để hiện trên giao diện. */
const char *draft_type_label(PassengerType type) {
    return type == PAX_CHILD ? "Trẻ em" : type == PAX_INFANT ? "Em bé" : "Người lớn";
}

/*
 * Tên hiển thị của hành khách thứ @p i (đếm từ 0).
 * Đã nhập họ hoặc tên: "Họ Tên" (g_strstrip bỏ khoảng trắng thừa khi chỉ có một trong hai).
 * Chưa nhập gì: "Hành khách <i+1>".
 * Kết quả: chuỗi cấp phát mới, người gọi g_free.
 */
char *draft_passenger_name(int i) {
    const Passenger *p = &g_booking.pax[i];
    if (*p->last_name || *p->first_name)
        return g_strstrip(g_strdup_printf("%s %s", p->last_name, p->first_name));
    return g_strdup_printf("Hành khách %d", i + 1);
}

/*
 * Liệt kê ghế đã chọn trên chặng @p leg, cách nhau bởi ", " (vd "12A, 12B").
 * Bỏ qua khách chưa chọn ghế và em bé (seat luôn rỗng).
 * Kết quả: chuỗi cấp phát mới ("" nếu chưa có ghế nào), người gọi g_free.
 */
char *draft_seat_list(int leg) {
    GString *out = g_string_new(NULL);
    for (int i = 0; i < g_booking.count; i++) {
        if (!*g_booking.pax[i].seat[leg]) continue;
        if (out->len) g_string_append(out, ", ");  /* Chỉ chèn dấu phẩy từ ghế thứ hai trở đi. */
        g_string_append(out, g_booking.pax[i].seat[leg]);
    }
    return g_string_free(out, FALSE);  /* FALSE: giữ lại bộ đệm chuỗi để trả về. */
}

/*
 * Dựng payload JSON cho MSG_BOOKING_CREATE từ dữ liệu đơn hiện tại. Dạng:
 *   { "flightId": "...", ["returnFlightId": "...",] "class": "economy",
 *     "contact": { "name", "email", "phone" },
 *     "passengers": [ { "type", "lastName", "firstName", "gender", "dateOfBirth",
 *                       "idNumber", "seatCode", ["returnSeatCode"] }, ... ] }
 * Các trường trong [] chỉ có khi khứ hồi. Em bé gửi seatCode rỗng.
 * Kết quả: chuỗi g_malloc; thường được giao thẳng cho net_request().
 */
char *draft_create_payload(void) {
    gboolean round_trip = draft_is_round_trip();
    JsonBuilder *b = json_begin();
    json_add_str(b, "flightId", g_booking.leg[LEG_OUT].flight_id);
    if (round_trip) json_add_str(b, "returnFlightId", g_booking.leg[LEG_BACK].flight_id);
    json_add_str(b, "class", g_booking.flight_class);

    /* Object con "contact": người nhận email vé/thông báo. */
    json_builder_set_member_name(b, "contact");
    json_builder_begin_object(b);
    json_add_str(b, "name", g_booking.contact_name);
    json_add_str(b, "email", g_booking.contact_email);
    json_add_str(b, "phone", g_booking.contact_phone);
    json_builder_end_object(b);

    /* Mảng "passengers": mỗi khách một object, đúng thứ tự trong pax[]. */
    json_builder_set_member_name(b, "passengers");
    json_builder_begin_array(b);
    for (int i = 0; i < g_booking.count; i++) {
        const Passenger *p = &g_booking.pax[i];
        json_builder_begin_object(b);
        json_add_str(b, "type", draft_type_code(p->type));
        json_add_str(b, "lastName", p->last_name);
        json_add_str(b, "firstName", p->first_name);
        json_add_str(b, "gender", p->gender);
        json_add_str(b, "dateOfBirth", p->birth);
        json_add_str(b, "idNumber", p->id_number);
        json_add_str(b, "seatCode", p->seat[LEG_OUT]);
        if (round_trip) json_add_str(b, "returnSeatCode", p->seat[LEG_BACK]);
        json_builder_end_object(b);
    }
    json_builder_end_array(b);
    return json_finish(b);  /* Đóng object gốc và giải phóng builder. */
}
