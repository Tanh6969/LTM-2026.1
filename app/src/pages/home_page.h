/**
 * @file home_page.h
 * @brief Trang chủ: hero, form tìm chuyến (điểm đi/đến, ngày, số khách, hạng ghế),
 *        điểm đến nổi bật, giới thiệu, hãng bay đối tác.
 */
#ifndef LTM_HOME_PAGE_H
#define LTM_HOME_PAGE_H

#include "core/app.h"

/** Tạo trang chủ; đồng thời gán các ô form tìm kiếm vào App (app->from, app->date...). */
GtkWidget *home_page_new(App *app);

/** Gửi AIRPORT_LIST để nạp danh sách sân bay vào ô chọn điểm đi/đến. */
void home_page_load_airports(App *app);

/** Hạng ghế đang chọn ở form tìm kiếm: "economy" | "business" | "firstClass". */
const char *home_page_selected_class(App *app);

/** Mở trang chủ, cuộn lên form tìm kiếm và đặt con trỏ vào ô "Từ". */
void home_page_focus_search(App *app);

#endif /* LTM_HOME_PAGE_H */
