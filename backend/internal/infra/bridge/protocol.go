// Package bridge là tầng giao tiếp của Go với netcore (C) qua kênh nội bộ ("bridge").
//
// Vị trí trong hệ thống:
//
//	app GTK ──TCP :9000──> bridge_gateway (C) ──TCP :9100──> [ package bridge (Go) ] ──> usecase ──> PostgreSQL
//	          khung 32 byte, CRC-32               khung bridge 24 byte
//
// netcore lo mọi thứ về đường truyền với client (TCP, CRC, PING/PONG, giới hạn một yêu cầu
// đang chờ mỗi client...) rồi chuyển từng yêu cầu nghiệp vụ sang đây. Package này thay cho
// tầng HTTP (Gin) của Qairlines: nhận khung, tìm handler theo loại thông điệp, gọi usecase,
// trả khung phản hồi.
//
// Các file trong package:
//   - protocol.go : định dạng khung 24 byte, hàm đọc/ghi khung trên luồng byte TCP (file này).
//   - types.go    : bảng mã loại thông điệp (MsgType) và mã kết quả (Status...).
//   - server.go   : server TCP: accept kết nối từ gateway, đọc khung, điều phối, gửi phản hồi/push.
//   - session.go  : trạng thái đăng nhập của từng client (theo conn_id).
//   - router.go   : bảng MsgType -> handler, mức quyền, đổi lỗi Go thành mã kết quả.
//   - logger.go   : ghi log từng khung IN/OUT/SYS, che dữ liệu nhạy cảm.
//
// Đặc tả đầy đủ: docs/BRIDGE-PROTOCOL.md.
package bridge

import (
	"encoding/binary" // binary.BigEndian.Uint16/32/64, PutUint16/32/64: đọc/ghi số nguyên theo thứ tự byte mạng.
	"errors"          // errors.New tạo lỗi giao thức, errors.Is phân biệt EOF.
	"io"              // io.Reader/io.Writer, io.ReadFull đọc đủ n byte, io.EOF, io.ErrUnexpectedEOF.
)

const (
	// Magic đầu mỗi khung: 0x4C54 = "LT". Đọc sai magic nghĩa là luồng byte đã lệch
	// (đọc nhầm giữa khung) hoặc bên kia không nói giao thức này: không thể đồng bộ lại, phải đóng.
	Magic uint16 = 0x4C54
	// Version của giao thức nội bộ. Đổi định dạng header thì tăng số này để hai bên phát hiện lệch phiên bản.
	Version uint8 = 1
	// HeaderSize là kích thước cố định của phần đầu khung (byte). Cố định nên luôn đọc header
	// bằng đúng một lần ReadFull rồi mới biết payload dài bao nhiêu.
	HeaderSize = 24
	// MaxPayload giới hạn phần dữ liệu một khung (1 MiB). Length do bên gửi khai, nếu không chặn
	// thì một khung khai 4 GB sẽ làm Go cấp phát bộ nhớ theo ý bên gửi.
	MaxPayload = 1 << 20
)

// Các lỗi giao thức. Gặp một trong ba lỗi này thì luồng byte không còn tin được, server đóng kết nối.
var (
	ErrBadMagic        = errors.New("bridge: sai magic, khung khong hop le")
	ErrBadVersion      = errors.New("bridge: phien ban giao thuc khong ho tro")
	ErrPayloadTooLarge = errors.New("bridge: payload vuot qua gioi han")
)

// Kind phân biệt vai trò của khung trên kênh nội bộ (byte thứ 3 của header).
// Khác với MsgType (loại nghiệp vụ, vd FLIGHT_SEARCH): Kind cho biết khung là yêu cầu,
// phản hồi, tin đẩy hay sự kiện kết nối.
type Kind uint8

const (
	KindRequest   Kind = 1 // C -> Go: yêu cầu nghiệp vụ của một client
	KindResponse  Kind = 2 // Go -> C: phản hồi cho một Request (cùng conn_id, req_id)
	KindPush      Kind = 3 // Go -> C: tin đẩy chủ động, không có req_id (vd SEAT_MAP_CHANGED)
	KindConnOpen  Kind = 4 // C -> Go: có client mới, payload JSON {"remote","transport"}
	KindConnClose Kind = 5 // C -> Go: client đã ngắt, Go xóa phiên của conn_id đó
	KindPing      Kind = 6 // hai chiều: kiểm tra kênh còn sống (hiện chỉ tools/bridge_cli gửi)
	KindPong      Kind = 7 // trả lời Ping, giữ nguyên payload
	KindKick      Kind = 8 // Go -> C: yêu cầu gateway đóng kết nối conn_id
)

// String trả tên của Kind để in log, vd KindPush -> "PUSH".
func (k Kind) String() string {
	switch k {
	case KindRequest:
		return "REQUEST"
	case KindResponse:
		return "RESPONSE"
	case KindPush:
		return "PUSH"
	case KindConnOpen:
		return "CONN_OPEN"
	case KindConnClose:
		return "CONN_CLOSE"
	case KindPing:
		return "PING"
	case KindPong:
		return "PONG"
	case KindKick:
		return "KICK"
	}
	return "UNKNOWN"
}

// Header là phần đầu 24 byte của mọi khung, mọi số đều big-endian (thứ tự byte mạng,
// cùng quy ước với htons/htonl phía C):
//
//	offset  trường   kiểu
//	0       magic    u16   luôn 0x4C54
//	2       version  u8    luôn 1
//	3       kind     u8    Kind ở trên
//	4       type     u16   loại thông điệp nghiệp vụ (MsgType)
//	6       status   u16   mã kết quả (chỉ có nghĩa trong Response)
//	8       conn_id  u32   kết nối của client phía netcore (gateway tự đánh số)
//	12      req_id   u64   số yêu cầu do client sinh, trả lại nguyên vẹn
//	20      length   u32   số byte payload ngay sau header
//
// Magic và version không nằm trong struct: chúng cố định, ReadFrame kiểm tra rồi bỏ,
// EncodeFrame tự ghi vào.
type Header struct {
	Kind   Kind
	Type   MsgType
	Status uint16
	ConnID uint32
	ReqID  uint64
	Length uint32
}

// Frame là một khung hoàn chỉnh: Header + Payload (JSON UTF-8; riêng MAIL_SEND là văn bản thư).
type Frame struct {
	Header
	Payload []byte
}

// ReadFrame đọc đúng một khung từ luồng byte.
//
// TCP là luồng byte, không giữ ranh giới gói tin: một lần Read có thể trả nửa header, hoặc
// header của khung này dính với đầu khung sau. Vì vậy phải đọc đủ HeaderSize byte, giải mã
// Length, rồi đọc tiếp đủ Length byte; io.ReadFull tự lặp Read cho tới khi đủ.
//
// Tham số:
//
//	r : nguồn byte (net.Conn hoặc bufio.Reader bọc net.Conn).
//
// Trả về: khung đã giải mã, hoặc lỗi:
//   - io.EOF nếu luồng đóng đúng tại ranh giới khung (bên kia đóng bình thường);
//   - io.ErrUnexpectedEOF nếu đóng giữa chừng một khung;
//   - ErrBadMagic, ErrBadVersion, ErrPayloadTooLarge nếu header sai.
func ReadFrame(r io.Reader) (*Frame, error) {
	var hdr [HeaderSize]byte
	if _, err := io.ReadFull(r, hdr[:]); err != nil {
		return nil, err
	}
	// Kiểm magic/version trước khi tin các trường còn lại.
	if binary.BigEndian.Uint16(hdr[0:2]) != Magic {
		return nil, ErrBadMagic
	}
	if hdr[2] != Version {
		return nil, ErrBadVersion
	}

	f := &Frame{Header: Header{
		Kind:   Kind(hdr[3]),
		Type:   MsgType(binary.BigEndian.Uint16(hdr[4:6])),
		Status: binary.BigEndian.Uint16(hdr[6:8]),
		ConnID: binary.BigEndian.Uint32(hdr[8:12]),
		ReqID:  binary.BigEndian.Uint64(hdr[12:20]),
		Length: binary.BigEndian.Uint32(hdr[20:24]),
	}}
	// Chặn trước khi make(): Length do bên gửi khai, không được để nó quyết định cấp phát bao nhiêu.
	if f.Length > MaxPayload {
		return nil, ErrPayloadTooLarge
	}
	if f.Length > 0 {
		f.Payload = make([]byte, f.Length)
		if _, err := io.ReadFull(r, f.Payload); err != nil {
			// Đã có header mà hết dữ liệu: đây là đóng giữa khung, không phải đóng bình thường.
			// (ReadFull chỉ trả io.EOF khi chưa đọc được byte nào của payload.)
			if errors.Is(err, io.EOF) {
				err = io.ErrUnexpectedEOF
			}
			return nil, err
		}
	}
	return f, nil
}

// EncodeFrame ghép header + payload thành một buffer liền để ghi bằng một lần Write.
// Ghi một lần (thay vì ghi header rồi ghi payload) giúp khung không bị khung của goroutine
// khác chen vào giữa, miễn là người gọi giữ khóa ghi (xem bridgeConn.send).
//
// Tham số:
//
//	f : khung cần mã hóa. Trường Length trong f bị bỏ qua: luôn lấy theo len(f.Payload),
//	    để header không bao giờ khai sai độ dài.
//
// Trả về: buffer HeaderSize+len(Payload) byte, hoặc ErrPayloadTooLarge.
func EncodeFrame(f *Frame) ([]byte, error) {
	if len(f.Payload) > MaxPayload {
		return nil, ErrPayloadTooLarge
	}
	buf := make([]byte, HeaderSize+len(f.Payload))
	binary.BigEndian.PutUint16(buf[0:2], Magic)
	buf[2] = Version
	buf[3] = byte(f.Kind)
	binary.BigEndian.PutUint16(buf[4:6], uint16(f.Type))
	binary.BigEndian.PutUint16(buf[6:8], f.Status)
	binary.BigEndian.PutUint32(buf[8:12], f.ConnID)
	binary.BigEndian.PutUint64(buf[12:20], f.ReqID)
	binary.BigEndian.PutUint32(buf[20:24], uint32(len(f.Payload)))
	copy(buf[HeaderSize:], f.Payload)
	return buf, nil
}

// WriteFrame mã hóa và ghi một khung lên w.
//
// Hàm không tự khóa: nếu nhiều goroutine cùng ghi lên một kết nối thì người gọi phải khóa
// (server dùng bridgeConn.send). Dùng trực tiếp được khi chỉ một goroutine dùng kết nối,
// vd email_outbox.go gửi MAIL_SEND sang mail_server.
//
// Trả về: lỗi mã hóa (payload quá lớn) hoặc lỗi ghi socket.
func WriteFrame(w io.Writer, f *Frame) error {
	buf, err := EncodeFrame(f)
	if err != nil {
		return err
	}
	_, err = w.Write(buf)
	return err
}
