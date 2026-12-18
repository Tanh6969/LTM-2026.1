/**
 * @file flights_page.h
 * @brief Trang kết quả tìm kiếm: danh sách chuyến, lọc giá/giờ/hãng, sắp xếp, so sánh 2–4 chuyến.
 *        Nút "Chọn chuyến" mở luồng đặt vé (booking_start). Khứ hồi: chọn chuyến đi, trang tự tìm
 *        chiều ngược lại để chọn chuyến về, rồi mới mở luồng đặt vé với cả hai chuyến.
 */
#ifndef LTM_FLIGHTS_PAGE_H
#define LTM_FLIGHTS_PAGE_H

#include "core/app.h"

GtkWidget *flights_page_new(App *app);

/**
 * @brief Gửi FLIGHT_SEARCH và chuyển sang trang kết quả.
 *        Số khách và hạng ghế đọc từ form trang chủ, đồng thời lưu vào app->last_search.
 * @param return_date "" nếu đặt một chiều; có ngày thì là khứ hồi (chọn chuyến đi rồi chuyến về).
 */
void flights_page_search(App *app, const char *from_code, const char *to_code,
                         const char *date, const char *return_date);

#endif /* LTM_FLIGHTS_PAGE_H */
