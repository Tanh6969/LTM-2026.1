/**
 * @file ticket_export.h
 * @brief Tải vé về máy: vẽ lại widget vé đang hiển thị thành một file PDF.
 *
 * Không tự dựng lại bố cục vé: lấy ảnh chụp (render node) của chính widget trên màn hình
 * rồi vẽ lên trang PDF bằng cairo, nên file tải về giống hệt vé khách đang xem.
 * Dùng ở bước Hoàn tất (step_done.c) và trang Vé của tôi (pages/tickets_page.c).
 */
#ifndef LTM_TICKET_EXPORT_H
#define LTM_TICKET_EXPORT_H

#include "core/app.h"

/**
 * Mở hộp thoại "Lưu" (tên mặc định Ve-<PNR>.pdf), ghi @p source thành PDF một trang,
 * báo kết quả ở thanh trạng thái và mở file vừa lưu.
 * @p source phải đang hiển thị trên màn hình (đã map) khi gọi.
 */
void ticket_export_pdf(App *app, GtkWidget *source, const char *pnr);

/** Nút "Tải vé (PDF)" xuất @p source; @p pnr được sao chép. */
GtkWidget *ticket_export_button(App *app, GtkWidget *source, const char *pnr, const char *css_class);

#endif /* LTM_TICKET_EXPORT_H */
