/**
 * @file booking_flow.h
 * @brief API công khai của luồng đặt vé (phần của Tuấn Anh). Các trang khác chỉ cần 3 hàm này.
 *
 * Luồng 5 bước giống QAirline:
 *   1. Chuyến bay   — xem lại giờ bay, hạng vé, điều kiện hành lý/đổi/hủy, giá
 *   2. Hành khách   — thông tin liên hệ + từng hành khách
 *   3. Chọn ghế     — sơ đồ ghế thật từ server; "Tiếp tục" gửi BOOKING_CREATE để GIỮ GHẾ 10 phút
 *   4. Thanh toán   — mô phỏng (thẻ thử nghiệm / ví điện tử), có đồng hồ đếm ngược thời gian giữ ghế
 *   5. Hoàn tất     — mã đặt chỗ (PNR) + thẻ lên máy bay của từng hành khách
 *
 * Message dùng: SEAT_MAP_GET, BOOKING_CREATE, BOOKING_RELEASE, PAYMENT_PAY; push SEAT_MAP_CHANGED.
 */
#ifndef LTM_BOOKING_FLOW_H
#define LTM_BOOKING_FLOW_H

#include "core/app.h"

/** Tạo trang đặt vé (thêm vào GtkStack chính với tên PAGE_BOOKING). */
GtkWidget *booking_page_new(App *app);

/**
 * @brief Bắt đầu đặt vé cho một chuyến (gọi từ nút "Chọn chuyến" ở trang kết quả).
 *        Số khách và hạng ghế lấy từ app->last_search.
 */
void booking_start(App *app, const char *flight_id);

/** Push SEAT_MAP_CHANGED: nếu đang chọn ghế đúng chuyến này thì tải lại sơ đồ. */
void booking_on_seat_map_changed(App *app, const char *flight_id);

#endif /* LTM_BOOKING_FLOW_H */
