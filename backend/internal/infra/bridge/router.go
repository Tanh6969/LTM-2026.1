// router.go - Bảng định tuyến MsgType -> handler và cách đổi lỗi Go thành mã kết quả.
//
// Vai trò giống router của một web framework, nhưng khóa là mã thông điệp u16 thay cho URL:
//   - handlers.Register (handlers/handlers.go) gọi Router.Handle cho từng MsgType lúc khởi động;
//   - mỗi REQUEST, server.go tra routes[f.Type], kiểm mức quyền auth rồi gọi handler;
//   - handler trả lỗi thì StatusOf quyết định status và thông điệp gửi về client.

package bridge

import (
	"context"       // context.Context truyền hạn chót/hủy vào handler; context.DeadlineExceeded -> 504.
	"database/sql"  // sql.ErrNoRows: không tìm thấy dòng -> 404.
	"encoding/json" // json.RawMessage: payload chưa giải mã, handler tự Unmarshal theo struct của mình.
	"errors"        // errors.As/errors.Is: nhận diện loại lỗi kể cả khi đã bị bọc (%w).

	"github.com/jackc/pgx/v5"             // pgx.ErrNoRows: không tìm thấy dòng (driver PostgreSQL) -> 404.
	"ltm-flight/internal/domain/adapters" // adapters.Err...NotFound, ErrEmailInUse: lỗi của tầng repository.
	appErrors "ltm-flight/pkg/errors"     // appErrors.AppError: lỗi đăng nhập của usecase login -> 401.
)

// AuthLevel là mức đăng nhập tối thiểu để gọi một handler.
type AuthLevel int

const (
	AuthNone  AuthLevel = iota // khách vãng lai cũng gọi được
	AuthUser                   // phải đăng nhập
	AuthAdmin                  // phải là admin
)

// HandlerFunc xử lý một yêu cầu. Trả về giá trị sẽ được mã hóa JSON thành payload phản hồi,
// hoặc error để ra khung lỗi (xem StatusOf).
//
// Tham số:
//
//	ctx     : hủy khi hết RequestTimeout hoặc khi kết nối gateway đứt.
//	s       : phiên của client gửi yêu cầu (đọc danh tính, hoặc SetIdentity khi đăng nhập).
//	payload : JSON client gửi, chưa giải mã.
type HandlerFunc func(ctx context.Context, s *Session, payload json.RawMessage) (any, error)

// route: một dòng trong bảng định tuyến.
type route struct {
	handler HandlerFunc
	auth    AuthLevel
}

// Router ánh xạ loại thông điệp -> handler. Đăng ký một lần lúc khởi động, chỉ đọc khi chạy
// nên không cần khóa.
type Router struct {
	routes map[MsgType]route
	// Nếu được đặt, server gọi hàm này để kiểm tra session/token trước request cần đăng nhập
	// (main.go đặt: tra phiên trong bảng Sessions và so userID/role).
	ValidateSession func(context.Context, *Session) bool
}

// NewRouter tạo router rỗng.
func NewRouter() *Router {
	return &Router{routes: make(map[MsgType]route)}
}

// Handle đăng ký handler cho loại thông điệp t. Đăng ký trùng sẽ panic để lỗi lộ ngay lúc khởi động.
//
// Tham số:
//
//	t    : mã thông điệp.
//	auth : mức quyền tối thiểu, server kiểm trước khi gọi h.
//	h    : hàm xử lý.
func (r *Router) Handle(t MsgType, auth AuthLevel, h HandlerFunc) {
	if _, dup := r.routes[t]; dup {
		panic("socket: handler dang ky trung cho " + t.String())
	}
	r.routes[t] = route{handler: h, auth: auth}
}

// Error là lỗi nghiệp vụ có mã kết quả rõ ràng để handler trả thẳng về client,
// vd NewError(StatusConflict, "SEAT_TAKEN:12A").
type Error struct {
	Status  uint16
	Message string
}

// Error cho *Error thỏa interface error.
func (e *Error) Error() string { return e.Message }

// NewError tạo lỗi nghiệp vụ với status và thông điệp gửi cho client.
func NewError(status uint16, message string) *Error {
	return &Error{Status: status, Message: message}
}

// StatusOf đổi lỗi usecase/repository thành status và thông điệp trong RESPONSE.
// Lỗi không nhận diện được thành 500 với thông điệp chung, tránh lộ chi tiết nội bộ cho client
// (vd câu SQL, tên bảng); chi tiết thật vẫn được ghi vào log server (note).
//
// Thứ tự kiểm: *Error (handler tự đặt status) -> AppError (sai mật khẩu...) -> các lỗi "không tìm thấy" ->
// trùng email -> hết hạn chót -> 500.
func StatusOf(err error) (uint16, string) {
	var se *Error
	if errors.As(err, &se) {
		return se.Status, se.Message
	}
	var appErr *appErrors.AppError
	if errors.As(err, &appErr) {
		return StatusUnauthorized, appErr.Message
	}
	switch {
	case errors.Is(err, adapters.ErrFlightNotFound),
		errors.Is(err, adapters.ErrNoFlightsFound),
		errors.Is(err, adapters.ErrCustomerNotFound),
		errors.Is(err, adapters.ErrAdminNotFound),
		errors.Is(err, adapters.ErrTicketNotFound),
		errors.Is(err, adapters.ErrBookingNotFound),
		errors.Is(err, adapters.ErrSeatNotFound),
		errors.Is(err, pgx.ErrNoRows),
		errors.Is(err, sql.ErrNoRows):
		return StatusNotFound, err.Error()
	case errors.Is(err, adapters.ErrEmailInUse):
		return StatusConflict, err.Error()
	case errors.Is(err, context.DeadlineExceeded):
		return StatusTimeout, "request timed out"
	}
	return StatusInternal, "internal server error"
}
