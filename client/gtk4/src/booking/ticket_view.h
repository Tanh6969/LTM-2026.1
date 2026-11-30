/**
 * @file ticket_view.h
 * @brief Vẽ vé điện tử từ JSON tóm tắt đơn (PAYMENT_PAY / BOOKING_HISTORY trả cùng định dạng):
 *
 *   { pnr, status, totalAmount, createdAt, contact:{...}, payment:{...},
 *     flight:{flightNumber, airline, departureCity, arrivalCity, departureTime, ...},
 *     tickets:[{ticketCode, passengerName, type, seatCode, class, price, status}] }
 *
 * Dùng ở bước Hoàn tất (booking/step_done.c) và trang Vé của tôi (pages/tickets_page.c).
 */
#ifndef LTM_TICKET_VIEW_H
#define LTM_TICKET_VIEW_H

#include <gtk/gtk.h>
#include <json-glib/json-glib.h>

/** Thẻ lên máy bay của một hành khách. */
GtkWidget *ticket_view_pass(JsonObject *booking, JsonObject *ticket);

/** Thẻ tóm tắt một đơn: PNR, trạng thái, chuyến bay, tổng tiền; kèm thẻ lên máy bay nếu đã thanh toán. */
GtkWidget *ticket_view_booking(JsonObject *booking);

#endif /* LTM_TICKET_VIEW_H */
