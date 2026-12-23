/**
 * @file format.h
 * @brief Định dạng dữ liệu để hiển thị (tiền, giờ, tên hạng ghế...) và dịch mã lỗi server
 *        sang câu tiếng Việt dễ hiểu. Mọi chuỗi trả về kiểu char* cần g_free.
 */
#ifndef LTM_FORMAT_H
#define LTM_FORMAT_H

#include <glib.h>
#include "net/net_client.h"

/** 1250000 -> "1.250.000 đ" */
char *fmt_money(gint64 vnd);

/** Đổi thời điểm ISO-8601 sang giờ Việt Nam theo mẫu g_date_time_format (vd "%H:%M"). */
char *fmt_time(const char *iso, const char *pattern);

/** "Thứ Bảy, 05/12/2026" theo giờ Việt Nam. */
char *fmt_date_long(const char *iso);

/** 125 -> "2 giờ 5 phút" */
char *fmt_duration(int minutes);

/** "economy" -> "Phổ thông" ... */
const char *fmt_class_name(const char *flight_class);

/** "adult" -> "Người lớn" ... */
const char *fmt_passenger_type(const char *type);

/** "Boarding" -> "Đang lên máy bay"; "" nếu chuyến chưa tới giờ (không cần hiện). */
const char *fmt_flight_status(const char *status);

/** "Male" -> "Nam" ... */
const char *fmt_gender(const char *gender);

/**
 * @brief Câu thông báo lỗi tiếng Việt cho một reply thất bại (lỗi mạng hoặc status != 0).
 *        Server trả {"message":"MA_LOI[:chi tiết]"}; hàm này tra bảng để dịch.
 */
char *fmt_reply_error(const NetReply *reply);

/** Lấy mã lỗi thô (vd "SEAT_TAKEN:12A") từ reply; "" nếu không có. Cần g_free. */
char *reply_error_code(const NetReply *reply);

#endif /* LTM_FORMAT_H */
