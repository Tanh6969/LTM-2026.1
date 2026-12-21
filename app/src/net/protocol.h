/**
 * @file protocol.h
 * @brief Bảng mã loại thông điệp (message type) dùng chung giữa app, C gateway và Go.
 *
 * Mỗi request gửi lên server mang một mã 16 bit. Byte cao là nhóm nghiệp vụ:
 *   0x00xx hệ thống · 0x01xx tài khoản · 0x02xx chuyến bay · 0x03xx đặt vé/giữ ghế
 *   0x04xx thanh toán · 0x05xx quản lý vé · 0x06xx thông báo · 0x07xx quản trị.
 *
 * Phải khớp với backend/internal/infra/bridge/types.go. Đặc tả payload JSON xem
 * docs/BRIDGE-PROTOCOL.md và docs/LUONG-DAT-VE.md.
 */
#ifndef LTM_PROTOCOL_H
#define LTM_PROTOCOL_H

/* ---- Hệ thống ---- */
#define MSG_HEALTH           0x0001

/* ---- Tài khoản (Đức Hiếu) ---- */
#define MSG_REGISTER         0x0101
#define MSG_LOGIN            0x0102
#define MSG_LOGOUT           0x0103
#define MSG_RESUME           0x0105  /**< nối lại phiên bằng sessionId đã lưu */
#define MSG_PROFILE          0x0106
#define MSG_UPDATE_PROFILE   0x0107
#define MSG_CHANGE_PASSWORD  0x0108

/* ---- Chuyến bay (Đức Hiếu) ---- */
#define MSG_FLIGHT_SEARCH    0x0201
#define MSG_AIRPORT_LIST     0x0204
#define MSG_FLIGHT_COMPARE   0x0205

/* ---- Đặt vé + thanh toán mô phỏng (Tuấn Anh) ---- */
#define MSG_SEAT_MAP         0x0301  /**< {flightId} -> sơ đồ ghế + giá theo hạng */
#define MSG_BOOKING_CREATE   0x0302  /**< tạo đơn pending + giữ ghế 10 phút */
#define MSG_BOOKING_RELEASE  0x0303  /**< nhả ghế của đơn chưa thanh toán */
#define MSG_PAYMENT_PAY      0x0401  /**< thanh toán mô phỏng, chốt ghế */
#define MSG_BOOKING_LOOKUP   0x0501  /**< {pnr,email}: tra cứu một đơn, không cần đăng nhập */
#define MSG_BOOKING_HISTORY  0x0502  /**< danh sách vé của tài khoản */
#define MSG_TICKET_RESEND    0x0503  /**< {pnr,email}: tạo HTML/PDF QR và SMS mô phỏng mới */

#define MSG_BOOKING_CANCEL   0x0504  /**< {pnr,email,preview}: hủy đơn; preview = chỉ xem tiền hoàn */

/* ---- Thông báo và quản trị (Tuấn Anh) ---- */
#define MSG_NOTIFY_LIST      0x0603  /**< hộp thông báo của tài khoản + số chưa đọc */
#define MSG_NOTIFY_MARK_READ 0x0604
#define MSG_ADMIN_FLIGHT_DISRUPT 0x0701 /**< admin báo trễ / đổi giờ / hủy chuyến */

/* ---- Push từ server (không có req_id) ---- */
#define PUSH_SEAT_MAP_CHANGED 0x0601 /**< {flightId}: sơ đồ ghế chuyến này vừa đổi */

#define PUSH_FLIGHT_NOTICE    0x0602 /**< {title,message,pnr,...}: chuyến của bạn thay đổi */

/* ---- Sự kiện nội bộ, KHÔNG đi qua mạng ---- */
#define LOCAL_SESSION_RESUMED 0xFFFF /**< net_client vừa tự nối lại phiên sau khi mất mạng */

#endif /* LTM_PROTOCOL_H */
