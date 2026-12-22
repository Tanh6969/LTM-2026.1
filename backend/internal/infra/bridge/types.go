// types.go - Bảng mã loại thông điệp (MsgType) và mã kết quả (Status) của kênh bridge.
//
// MsgType nằm ở trường type (offset 4) của header; app, gateway và Go phải dùng cùng một
// bảng mã. Gateway không hiểu MsgType, chỉ chuyển nguyên số này qua lại, nên thêm message
// mới chỉ cần sửa app (net/protocol.h) và Go (file này + đăng ký handler), không sửa gateway.
//
// Status nằm ở trường status (offset 6) của khung RESPONSE. Phía gateway, status được chép
// vào trường app_type của khung 32 byte gửi về app.

package bridge

import "fmt" // fmt.Sprintf in mã chưa biết dạng 0xNNNN.

// MsgType là mã loại thông điệp nghiệp vụ (u16). Đánh nhóm theo byte cao:
// 0x01xx xác thực, 0x02xx chuyến bay, 0x03xx đặt vé, 0x04xx thanh toán, 0x05xx quản lý vé,
// 0x06xx thông báo, 0x07xx admin, 0x08xx giám sát,
// 0x09xx nội bộ Go -> C (client không gọi được). Bảng đầy đủ trong docs/BRIDGE-PROTOCOL.md.
//
// Chia nhóm theo byte cao để server kiểm quyền cả nhóm bằng một phép dịch bit
// (server.go: type>>8 == 0x07 hoặc 0x08 thì phải là admin).
type MsgType uint16

const (
	// Hệ thống: kiểm tra server/DB còn sống (nút "Kiểm tra kết nối" của app).
	MsgSysHealth MsgType = 0x0001

	// Xác thực (giai đoạn 4)
	MsgAuthRegister MsgType = 0x0101
	MsgAuthLogin    MsgType = 0x0102
	MsgAuthLogout   MsgType = 0x0103
	MsgAuthToken    MsgType = 0x0104 // gán lại danh tính cho kết nối mới bằng token đã có
	MsgAuthResume   MsgType = 0x0105 // nối lại phiên bằng sessionId (app gửi ngay khi kết nối lại)
	MsgAuthProfile  MsgType = 0x0106
	MsgAuthUpdate   MsgType = 0x0107
	MsgAuthPassword MsgType = 0x0108

	// Chuyến bay (giai đoạn 5)
	MsgFlightSearch  MsgType = 0x0201
	MsgFlightGet     MsgType = 0x0202
	MsgFlightList    MsgType = 0x0203
	MsgAirportList   MsgType = 0x0204
	MsgFlightCompare MsgType = 0x0205

	// Đặt vé + giữ ghế (Tuấn Anh). Xem docs/LUONG-DAT-VE.md.
	MsgSeatMap        MsgType = 0x0301 // sơ đồ ghế của một chuyến
	MsgBookingCreate  MsgType = 0x0302 // tạo đơn + giữ ghế 10 phút
	MsgBookingRelease MsgType = 0x0303 // nhả ghế, hủy đơn đang giữ

	// Thanh toán mô phỏng
	MsgPaymentPay MsgType = 0x0401

	// Quản lý vé
	MsgBookingLookup  MsgType = 0x0501 // tra cứu bằng PNR + email
	MsgBookingHistory MsgType = 0x0502
	MsgTicketResend   MsgType = 0x0503
	MsgBookingCancel  MsgType = 0x0504 // hủy đơn đã thanh toán, hoàn tiền mô phỏng

	// Push (server -> client, Kind = PUSH, không có req_id)
	MsgSeatMapChanged MsgType = 0x0601 // ghế của một chuyến vừa đổi, gửi tới mọi client (Broadcast)
	MsgFlightNotice   MsgType = 0x0602 // thông báo chuyến bay, chỉ gửi tới người liên quan (PushToUser)

	// Hộp thông báo (request thường, cần đăng nhập)
	MsgNotifyList     MsgType = 0x0603
	MsgNotifyMarkRead MsgType = 0x0604

	// Quản trị
	MsgAdminFlightDisrupt MsgType = 0x0701 // báo trễ / hủy / đổi giờ bay

	// Nội bộ: Go gửi cho netcore/bin/mail_server. Không đăng ký trong router nên client gọi sẽ nhận 501.
	MsgMailSend MsgType = 0x0901
)

// msgNames: tên đọc được của từng MsgType, chỉ dùng cho log.
var msgNames = map[MsgType]string{
	MsgSysHealth:      "SYS_HEALTH",
	MsgAuthRegister:   "AUTH_REGISTER",
	MsgAuthLogin:      "AUTH_LOGIN",
	MsgAuthLogout:     "AUTH_LOGOUT",
	MsgAuthToken:      "AUTH_TOKEN",
	MsgAuthResume:     "AUTH_RESUME",
	MsgAuthProfile:    "AUTH_PROFILE",
	MsgAuthUpdate:     "AUTH_UPDATE",
	MsgAuthPassword:   "AUTH_CHANGE_PASSWORD",
	MsgFlightSearch:   "FLIGHT_SEARCH",
	MsgFlightGet:      "FLIGHT_GET",
	MsgFlightList:     "FLIGHT_LIST",
	MsgAirportList:    "AIRPORT_LIST",
	MsgFlightCompare:  "FLIGHT_COMPARE",
	MsgSeatMap:        "SEAT_MAP_GET",
	MsgBookingCreate:  "BOOKING_CREATE",
	MsgBookingRelease: "BOOKING_RELEASE",
	MsgPaymentPay:     "PAYMENT_PAY",
	MsgBookingHistory: "BOOKING_HISTORY",
	MsgTicketResend:   "TICKET_RESEND",
	MsgSeatMapChanged: "SEAT_MAP_CHANGED",
	MsgBookingLookup:  "BOOKING_LOOKUP",
	MsgBookingCancel:  "BOOKING_CANCEL",
	MsgFlightNotice:   "FLIGHT_NOTICE",
	MsgNotifyList:     "NOTIFY_LIST",
	MsgNotifyMarkRead: "NOTIFY_MARK_READ",

	MsgAdminFlightDisrupt: "ADMIN_FLIGHT_DISRUPT",
	MsgMailSend:           "MAIL_SEND",
}

// String trả tên để đọc cho log; loại chưa biết in dạng 0xNNNN (vd client gửi mã lạ vẫn thấy được mã).
func (t MsgType) String() string {
	if name, ok := msgNames[t]; ok {
		return name
	}
	return fmt.Sprintf("0x%04X", uint16(t))
}

// Mã kết quả trong Response (u16). 0 = thành công, còn lại mượn số của HTTP cho dễ nhớ.
// Payload của khung lỗi luôn là {"message": "..."} (xem failFrame trong server.go).
const (
	StatusOK            uint16 = 0
	StatusBadRequest    uint16 = 400 // dữ liệu gửi lên sai; mail_server cũng dùng: thư bị từ chối hẳn, đừng thử lại
	StatusUnauthorized  uint16 = 401 // chưa đăng nhập, phiên hết hạn, sai mật khẩu
	StatusPaymentFailed uint16 = 402 // thanh toán mô phỏng bị từ chối
	StatusForbidden     uint16 = 403 // đã đăng nhập nhưng không đủ quyền (vd không phải admin)
	StatusNotFound      uint16 = 404
	StatusConflict      uint16 = 409 // xung đột trạng thái: ghế đã có người giữ, email đã dùng, gửi lại quá sớm...
	StatusInternal      uint16 = 500 // lỗi phía server; client chỉ nhận thông điệp chung
	StatusUnknownType   uint16 = 501 // MsgType không có handler
	StatusUnavailable   uint16 = 503 // tạm thời không phục vụ được; gateway cũng tự trả 503 khi không nối được Go
	StatusTimeout       uint16 = 504 // handler chạy quá RequestTimeout
)
