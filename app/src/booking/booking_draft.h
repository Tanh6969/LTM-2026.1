/**
 * @file booking_draft.h
 * @brief Dữ liệu của đơn đang đặt (BookingDraft): chuyến bay, hành khách, ghế, mã đặt chỗ.
 *
 * Mọi bước trong luồng đặt vé đọc/ghi CÙNG MỘT biến toàn cục @c g_booking. Widget chỉ để
 * hiển thị; quay lại bước trước dữ liệu vẫn còn vì nằm ở đây chứ không nằm trong ô nhập.
 *
 * Vòng đời:
 *   booking_start()           -> draft_reset(): xóa đơn cũ, ghi số khách/hạng ghế
 *   SEAT_MAP_GET trả về       -> điền thông tin chuyến + giá vé (fare)
 *   Bước 2 "Tiếp tục"         -> điền pax[] + contact
 *   Bước 3 chọn ghế           -> pax[i].seat
 *   BOOKING_CREATE thành công -> pnr, hold_expires, total_amount, holding = TRUE
 *   PAYMENT_PAY thành công    -> paid = TRUE
 */
#ifndef LTM_BOOKING_DRAFT_H
#define LTM_BOOKING_DRAFT_H

#include <glib.h>

#define MAX_PASSENGERS 18 /* tối đa 9 người có ghế + 9 em bé */

typedef enum { PAX_ADULT, PAX_CHILD, PAX_INFANT } PassengerType;

typedef struct {
    PassengerType type;
    char last_name[101];   /**< Họ, vd "Nguyễn" */
    char first_name[101];  /**< Tên đệm + tên, vd "Văn An" */
    char gender[8];        /**< Male | Female | Other */
    char birth[11];        /**< YYYY-MM-DD */
    char id_number[21];    /**< CCCD/hộ chiếu (bắt buộc với người lớn) */
    char seat[5];          /**< "12A"; rỗng = chưa chọn; em bé luôn rỗng */
} Passenger;

typedef struct {
    guint generation;      /**< tăng mỗi lần bắt đầu đơn mới (để các bước biết cần dựng lại form) */

    /* ---- Chuyến bay (từ SEAT_MAP_GET) ---- */
    gboolean loaded;
    char flight_id[24], flight_number[32], airline[101], aircraft[101];
    char from_code[8], from_city[101], to_code[8], to_city[101];
    char departure[40], arrival[40];  /**< ISO-8601 */
    char flight_status[24];
    int duration;                     /**< phút */
    int hold_minutes;                 /**< server giữ ghế bao lâu */

    /* ---- Hạng vé ---- */
    char flight_class[16];            /**< economy | business | firstClass */
    gint64 fare;                      /**< giá người lớn của hạng đã chọn */
    int baggage_kg;
    gint64 change_fee, cancel_fee;

    /* ---- Hành khách ---- */
    int adults, children, infants, count;
    Passenger pax[MAX_PASSENGERS];
    char contact_name[201], contact_email[256], contact_phone[21];

    /* ---- Sau BOOKING_CREATE / PAYMENT_PAY ---- */
    gboolean holding;                 /**< server đang giữ ghế cho đơn này */
    gboolean paid;
    char pnr[8];
    char hold_expires[40];
    gint64 total_amount;              /**< tổng tiền do SERVER tính */
} BookingDraft;

/** Đơn đang đặt (duy nhất trong app). */
extern BookingDraft g_booking;

/** Bắt đầu đơn mới cho chuyến @p flight_id. Người lớn đứng trước, rồi trẻ em, rồi em bé. */
void draft_reset(const char *flight_id, int adults, int children, int infants, const char *flight_class);

/** Giá vé một hành khách theo loại (người lớn 100%, trẻ em 75%, em bé 10%) — giống server. */
gint64 draft_ticket_price(PassengerType type);

/** Tổng tiền: của server nếu đã giữ chỗ, ngược lại là ước tính tại client. */
gint64 draft_total(void);

/** Số hành khách cần ghế (người lớn + trẻ em). */
int draft_seated_count(void);

/** "adult" / "child" / "infant" để gửi server. */
const char *draft_type_code(PassengerType type);

/** "Người lớn" / "Trẻ em" / "Em bé". */
const char *draft_type_label(PassengerType type);

/** Tên hiển thị của hành khách i: "Nguyễn Văn An" hoặc "Hành khách 2" nếu chưa nhập. Cần g_free. */
char *draft_passenger_name(int i);

/** Danh sách ghế đã chọn "12A, 12B" (rỗng nếu chưa có). Cần g_free. */
char *draft_seat_list(void);

/** Tạo payload JSON cho BOOKING_CREATE. Cần g_free. */
char *draft_create_payload(void);

#endif /* LTM_BOOKING_DRAFT_H */
