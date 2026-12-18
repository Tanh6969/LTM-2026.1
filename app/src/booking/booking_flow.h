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
 * Khứ hồi: cả 5 bước dùng chung, chỉ khác là đơn có 2 chặng. Bước 1 hiện cả hai chuyến, bước 3
 * chọn ghế lần lượt cho chiều đi rồi chiều về, BOOKING_CREATE gửi một lần cho cả hai chặng
 * (server giữ ghế của cả hai trong MỘT transaction, một mã đặt chỗ, một lần thanh toán).
 *
 * Message dùng: SEAT_MAP_GET, BOOKING_CREATE, BOOKING_RELEASE, PAYMENT_PAY; push SEAT_MAP_CHANGED.
 */
#ifndef LTM_BOOKING_FLOW_H
#define LTM_BOOKING_FLOW_H

#include "core/app.h"

/** Tạo trang đặt vé (thêm vào GtkStack chính với tên PAGE_BOOKING). */
GtkWidget *booking_page_new(App *app);

/**
 * @brief Bắt đầu đặt vé (gọi từ nút chọn chuyến ở trang kết quả).
 *        Số khách và hạng ghế lấy từ app->last_search.
 * @param flight_id        chuyến chiều đi
 * @param return_flight_id chuyến chiều về; NULL nếu đặt một chiều
 */
void booking_start(App *app, const char *flight_id, const char *return_flight_id);

/** Push SEAT_MAP_CHANGED: nếu đang chọn ghế đúng chuyến này thì tải lại sơ đồ. */
void booking_on_seat_map_changed(App *app, const char *flight_id);

#endif /* LTM_BOOKING_FLOW_H */
