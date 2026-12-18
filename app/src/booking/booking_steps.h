/**
 * @file booking_steps.h
 * @brief Khai báo NỘI BỘ của thư mục booking/: điều hướng giữa các bước và hàm của từng bước.
 *        Mã bên ngoài booking/ chỉ dùng booking_flow.h.
 *
 * Mỗi bước nằm trong một file riêng và có 2 hàm:
 *   step_xxx_new(app)   dựng giao diện một lần lúc mở app
 *   step_xxx_enter(app) gọi mỗi khi chuyển tới bước đó (làm mới dữ liệu hiển thị)
 */
#ifndef LTM_BOOKING_STEPS_H
#define LTM_BOOKING_STEPS_H

#include <json-glib/json-glib.h>

#include "booking/booking_draft.h"
#include "core/app.h"

typedef enum {
    STEP_FLIGHT,      /* booking/step_flight.c */
    STEP_PASSENGERS,  /* booking/step_passengers.c */
    STEP_SEATS,       /* booking/step_seats.c */
    STEP_PAYMENT,     /* booking/step_payment.c */
    STEP_DONE,        /* booking/step_done.c */
    STEP_COUNT
} BookingStep;

/* ---- booking_flow.c ---- */

/** Chuyển sang bước @p step (cập nhật thanh tiến trình, gọi step_xxx_enter). */
void booking_go(App *app, BookingStep step);

/** Bước đang hiển thị. */
BookingStep booking_current_step(void);

/** Vẽ lại khung "Tóm tắt đặt chỗ" bên phải từ g_booking. */
void booking_refresh_summary(void);

/** Gửi SEAT_MAP_GET cho chặng @p leg (kết quả: cập nhật g_booking.leg[leg]; nếu bước 3 đang
 *  hiện đúng chặng đó thì vẽ lại sơ đồ ghế). */
void booking_reload_seat_map(App *app, int leg);

/** Gửi BOOKING_RELEASE để nhả ghế đang giữ (không chờ kết quả). */
void booking_release_hold(App *app);

/* ---- Bước 1: step_flight.c ---- */
GtkWidget *step_flight_new(App *app);
void step_flight_enter(App *app);
/** Hiện lỗi tải chuyến bay (vd mất mạng) thay cho thẻ thông tin. */
void step_flight_show_error(const char *message);

/* ---- Bước 2: step_passengers.c ---- */
GtkWidget *step_passengers_new(App *app);
void step_passengers_enter(App *app);
/** Hiện lỗi server trả về (vd INVALID_PASSENGER) ở đầu bước 2. */
void step_passengers_show_error(const char *message);

/* ---- Bước 3: step_seats.c ---- */
GtkWidget *step_seats_new(App *app);
void step_seats_enter(App *app);
/** Nạp sơ đồ ghế của chặng @p leg từ phản hồi SEAT_MAP_GET. */
void step_seats_set_map(App *app, int leg, int rows, int columns, JsonArray *seats);
/** Chặng đang hiện ở bước chọn ghế (LEG_OUT / LEG_BACK). */
int step_seats_current_leg(void);

/* ---- Bước 4: step_payment.c ---- */
GtkWidget *step_payment_new(App *app);
void step_payment_enter(App *app);
void step_payment_leave(void);

/* ---- Bước 5: step_done.c ---- */
GtkWidget *step_done_new(App *app);
/** Hiển thị kết quả từ phản hồi PAYMENT_PAY (JSON tóm tắt đơn đã thanh toán). */
void step_done_show(App *app, JsonObject *booking);

#endif /* LTM_BOOKING_STEPS_H */
