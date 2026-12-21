package bridge

import "fmt"

// MsgType la ma loai thong diep nghiep vu (u16). Dang nhom theo byte cao:
// 0x01xx xac thuc, 0x02xx chuyen bay, 0x03xx dat ve, 0x04xx thanh toan, 0x05xx quan ly ve,
// 0x06xx thong bao, 0x07xx admin, 0x08xx giam sat,
// 0x09xx noi bo Go -> C (client khong goi duoc). Bang day du trong docs/BRIDGE-PROTOCOL.md.
type MsgType uint16

const (
	// He thong
	MsgSysHealth MsgType = 0x0001

	// Xac thuc (giai doan 4)
	MsgAuthRegister MsgType = 0x0101
	MsgAuthLogin    MsgType = 0x0102
	MsgAuthLogout   MsgType = 0x0103
	MsgAuthToken    MsgType = 0x0104 // gan lai danh tinh cho ket noi moi bang token da co
	MsgAuthResume   MsgType = 0x0105
	MsgAuthProfile  MsgType = 0x0106
	MsgAuthUpdate   MsgType = 0x0107
	MsgAuthPassword MsgType = 0x0108

	// Chuyen bay (giai doan 5)
	MsgFlightSearch  MsgType = 0x0201
	MsgFlightGet     MsgType = 0x0202
	MsgFlightList    MsgType = 0x0203
	MsgAirportList   MsgType = 0x0204
	MsgFlightCompare MsgType = 0x0205

	// Dat ve + giu ghe (Tuan Anh). Xem docs/LUONG-DAT-VE.md.
	MsgSeatMap        MsgType = 0x0301 // so do ghe cua mot chuyen
	MsgBookingCreate  MsgType = 0x0302 // tao don + giu ghe 10 phut
	MsgBookingRelease MsgType = 0x0303 // nha ghe, huy don dang giu

	// Thanh toan mo phong
	MsgPaymentPay MsgType = 0x0401

	// Quan ly ve
	MsgBookingLookup  MsgType = 0x0501 // tra cuu bang PNR + email
	MsgBookingHistory MsgType = 0x0502
	MsgTicketResend   MsgType = 0x0503
	MsgBookingCancel  MsgType = 0x0504 // huy don da thanh toan, hoan tien mo phong

	// Push (server -> client, khong co req_id)
	MsgSeatMapChanged MsgType = 0x0601
	MsgFlightNotice   MsgType = 0x0602 // thong bao chuyen bay, chi gui toi nguoi lien quan

	// Hop thong bao (request thuong, can dang nhap)
	MsgNotifyList     MsgType = 0x0603
	MsgNotifyMarkRead MsgType = 0x0604

	// Quan tri
	MsgAdminFlightDisrupt MsgType = 0x0701 // bao tre / huy / doi gio bay

	// Noi bo: Go gui cho netcore/bin/mail_server. Khong dang ky trong router nen client goi se nhan 501.
	MsgMailSend MsgType = 0x0901
)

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

// String tra ten de doc cho log; loai chua biet in dang 0xNNNN.
func (t MsgType) String() string {
	if name, ok := msgNames[t]; ok {
		return name
	}
	return fmt.Sprintf("0x%04X", uint16(t))
}

// Ma ket qua trong Response (u16). 0 = thanh cong, con lai muon so cua HTTP cho de nho.
const (
	StatusOK            uint16 = 0
	StatusBadRequest    uint16 = 400
	StatusUnauthorized  uint16 = 401
	StatusPaymentFailed uint16 = 402 // thanh toan mo phong bi tu choi
	StatusForbidden     uint16 = 403
	StatusNotFound      uint16 = 404
	StatusConflict      uint16 = 409
	StatusInternal      uint16 = 500
	StatusUnknownType   uint16 = 501
	StatusUnavailable   uint16 = 503
	StatusTimeout       uint16 = 504
)
