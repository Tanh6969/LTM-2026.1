// logger.go - Log từng khung trên kênh netcore <-> Go (logs/bridge.log và stdout).
//
// Mỗi khung vào/ra là một dòng: thời gian, hướng, conn_id, IP client, user, loại, req_id,
// status, kích thước, thời gian xử lý. Ở môi trường development còn ghi cả payload, sau khi
// đã che mật khẩu, token, số thẻ, số giấy tờ (MaskJSON).
//
// Log này bổ sung cho log của gateway: gateway thấy IP thật, khung hỏng, lý do ngắt; Go thấy
// user nào, nội dung gì, xử lý mất bao lâu. Ghép hai log theo conn_id + req_id.

package bridge

import (
	"encoding/json" // json.Unmarshal/Marshal: phân tích payload để che từng khóa nhạy cảm.
	"fmt"           // fmt.Fprintf: định dạng dòng log.
	"io"            // io.Writer, io.WriteString: đích ghi log (stdout, file, hoặc cả hai).
	"strings"       // strings.Builder dựng dòng log; strings.ToLower so tên khóa không phân biệt hoa thường.
	"sync"          // sync.Mutex: giữ mỗi dòng log nguyên vẹn khi nhiều goroutine cùng ghi.
	"time"          // time.Time, time.Duration: thời điểm và thời gian xử lý.
)

// Logger này ghi sự kiện khung trên kênh netcore-Go; khác logger chung của ứng dụng.
// Hướng của một dòng log: IN = vào Go, OUT = ra khỏi Go, SYS = sự kiện hệ thống.
const (
	DirIn  = "IN"
	DirOut = "OUT"
	DirSys = "SYS"
)

// FrameEvent là một sự kiện cần ghi log. Trường bằng 0 thì không in ra.
type FrameEvent struct {
	Time    time.Time // để trống thì LogFrame lấy time.Now()
	Dir     string    // DirIn / DirOut / DirSys
	Remote  string    // IP:port của client
	ConnID  uint32
	UserID  int64 // 0 = chưa đăng nhập, in "-"
	Kind    Kind
	Type    MsgType
	ReqID   uint64
	Status  uint16 // chỉ in với RESPONSE
	Size    int
	Elapsed time.Duration // thời gian từ lúc nhận REQUEST tới lúc gửi RESPONSE
	Note    string        // ghi chú: lỗi chi tiết của handler, sự kiện kết nối...
	Payload []byte        // chỉ dùng khi bật ghi nội dung
}

// FrameLogger nhận mọi sự kiện gửi/nhận trên kênh nội bộ.
// Là interface để test thay bằng NopLogger hoặc logger ghi vào bộ nhớ.
type FrameLogger interface {
	LogFrame(e FrameEvent)
}

// NopLogger bỏ qua mọi log (dùng trong test).
type NopLogger struct{}

// LogFrame của NopLogger không làm gì.
func (NopLogger) LogFrame(FrameEvent) {}

// TextLogger ghi mỗi sự kiện thành một dòng văn bản, ví dụ:
//
//	2026-11-10T09:15:02.113Z IN  conn=17 10.0.0.5:52811 user=-  REQUEST  FLIGHT_SEARCH req=7 412B
//	2026-11-10T09:15:02.140Z OUT conn=17 10.0.0.5:52811 user=-  RESPONSE FLIGHT_SEARCH req=7 status=0 6203B 27ms
type TextLogger struct {
	mu         sync.Mutex
	w          io.Writer
	logPayload bool
}

// NewTextLogger tạo logger ghi vào w. logPayload=true sẽ ghi thêm nội dung (đã che dữ liệu nhạy cảm).
func NewTextLogger(w io.Writer, logPayload bool) *TextLogger {
	return &TextLogger{w: w, logPayload: logPayload}
}

// LogFrame tạo một dòng text từ sự kiện; mutex giữ mỗi dòng nguyên vẹn khi nhiều goroutine ghi.
// Dựng cả dòng trong strings.Builder trước, chỉ khóa lúc ghi một lần, để thời gian giữ khóa ngắn nhất.
func (l *TextLogger) LogFrame(e FrameEvent) {
	if e.Time.IsZero() {
		e.Time = time.Now()
	}
	user := "-"
	if e.UserID != 0 {
		user = fmt.Sprintf("%d", e.UserID)
	}

	var b strings.Builder
	// Giờ in theo UTC (đuôi Z) để khớp với log của gateway khi ghép hai log.
	fmt.Fprintf(&b, "%s %-3s conn=%d %s user=%s", e.Time.UTC().Format("2006-01-02T15:04:05.000Z"), e.Dir, e.ConnID, e.Remote, user)
	if e.Kind != 0 {
		fmt.Fprintf(&b, " %s", e.Kind)
	}
	if e.Type != 0 {
		fmt.Fprintf(&b, " %s", e.Type)
	}
	if e.ReqID != 0 {
		fmt.Fprintf(&b, " req=%d", e.ReqID)
	}
	if e.Kind == KindResponse {
		fmt.Fprintf(&b, " status=%d", e.Status)
	}
	if e.Size > 0 {
		fmt.Fprintf(&b, " %dB", e.Size)
	}
	if e.Elapsed > 0 {
		fmt.Fprintf(&b, " %dms", e.Elapsed.Milliseconds())
	}
	if e.Note != "" {
		fmt.Fprintf(&b, " note=%q", e.Note)
	}
	if l.logPayload && len(e.Payload) > 0 {
		fmt.Fprintf(&b, " payload=%s", truncate(MaskJSON(e.Payload), 300))
	}
	b.WriteByte('\n')

	l.mu.Lock()
	_, _ = io.WriteString(l.w, b.String())
	l.mu.Unlock()
}

// truncate cắt chuỗi còn n byte để một payload lớn (danh sách chuyến bay...) không làm dòng log quá dài.
// Cắt theo byte nên có thể cắt giữa một ký tự UTF-8; chấp nhận được vì chỉ để đọc log.
func truncate(s string, n int) string {
	if len(s) <= n {
		return s
	}
	return s[:n] + "...(cat bot)"
}

// Các khóa JSON bị che giá trị khi ghi payload để log không lộ thông tin nhạy cảm.
// Tên khóa viết thường: maskValue so bằng strings.ToLower nên "newPassword" cũng khớp "newpassword".
var sensitiveKeys = map[string]bool{
	"password": true, "oldpassword": true, "newpassword": true,
	"token": true, "accesstoken": true,
	"cardnumber": true, "cvc": true, "cvv": true, "clientsecret": true,
	"identificationnumber": true, "passportnumber": true,
	// luồng đặt vé: số giấy tờ hành khách, số thẻ thử nghiệm, phiên đăng nhập
	"idnumber": true, "testcard": true, "sessionid": true,
}

// MaskJSON thay giá trị của các khóa nhạy cảm (mật khẩu, token, số thẻ, CCCD...) bằng "****".
// Nếu payload không phải JSON hợp lệ thì che toàn bộ để không lộ dữ liệu.
func MaskJSON(raw []byte) string {
	var v any
	if err := json.Unmarshal(raw, &v); err != nil {
		return "****"
	}
	out, err := json.Marshal(maskValue(v))
	if err != nil {
		return "****"
	}
	return string(out)
}

// maskValue duyệt đệ quy giá trị JSON đã giải mã (object, mảng lồng nhau) và che các khóa nhạy cảm.
// Sửa trực tiếp trên v rồi trả lại v; an toàn vì v là bản giải mã riêng của MaskJSON.
func maskValue(v any) any {
	switch t := v.(type) {
	case map[string]any:
		for k, val := range t {
			if sensitiveKeys[strings.ToLower(k)] {
				t[k] = "****"
				continue
			}
			t[k] = maskValue(val)
		}
		return t
	case []any:
		for i := range t {
			t[i] = maskValue(t[i])
		}
		return t
	}
	return v
}
