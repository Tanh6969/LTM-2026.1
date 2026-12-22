// session.go - Trạng thái của từng client trên kênh bridge: đã đăng nhập chưa, là ai.
//
// Gateway C chỉ biết socket và conn_id, không biết gì về người dùng. Go giữ một Session cho mỗi
// conn_id (tạo khi nhận CONN_OPEN, xóa khi CONN_CLOSE) để:
//   - kiểm quyền mỗi REQUEST (handleRequest đọc IsAuthenticated/IsAdmin);
//   - biết đẩy tin cho ai (PushToUser tìm các Session có đúng userID).
//
// Danh tính chỉ sống trong bộ nhớ, gắn với một kết nối TCP: app mất mạng rồi kết nối lại thì
// có conn_id mới, Session mới (khách vãng lai); app gửi AUTH_RESUME kèm sessionId để lấy lại.

package bridge

import "sync" // sync.RWMutex: handler và PushToUser đọc/ghi danh tính từ nhiều goroutine.

// Session là trạng thái của MỘT kết nối client (conn_id của netcore): đã đăng nhập chưa, là ai.
// netcore không biết gì về người dùng; Go giữ ánh xạ này để biết đẩy tin cho ai.
type Session struct {
	ConnID    uint32
	Remote    string // địa chỉ client, vd "10.0.0.5:51322"
	Transport string // "tcp" hoặc "ws"

	bridge *bridgeConn // kết nối gateway chứa client này, dùng để gửi Push/Kick

	// RWMutex: đọc danh tính (mỗi request) nhiều hơn hẳn ghi (chỉ khi đăng nhập/đăng xuất),
	// nhiều goroutine đọc cùng lúc được.
	mu        sync.RWMutex
	userID    int64
	role      string
	sessionID string // mã phiên trong bảng Sessions, ValidateSession dùng để kiểm lại trong DB
}

// Identity trả về (userID, role); userID = 0 nghĩa là chưa đăng nhập (khách vãng lai).
func (s *Session) Identity() (userID int64, role string) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.userID, s.role
}

// SetIdentity gán danh tính sau khi đăng nhập thành công.
// Gán cả hai trường dưới cùng một khóa để không goroutine nào thấy userID mới với role cũ.
func (s *Session) SetIdentity(userID int64, role string) {
	s.mu.Lock()
	s.userID, s.role = userID, role
	s.mu.Unlock()
}

// ClearIdentity quay về khách vãng lai (đăng xuất, hoặc phiên hết hiệu lực).
func (s *Session) ClearIdentity() { s.SetIdentity(0, "") }

// SetSessionID lưu mã phiên vừa cấp khi đăng nhập/nối lại phiên; "" để xóa.
func (s *Session) SetSessionID(id string) {
	s.mu.Lock()
	s.sessionID = id
	s.mu.Unlock()
}

// SessionID trả mã phiên đang gắn với kết nối ("" nếu chưa đăng nhập).
func (s *Session) SessionID() string {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.sessionID
}

// IsAuthenticated: kết nối đã đăng nhập (userID khác 0).
func (s *Session) IsAuthenticated() bool {
	id, _ := s.Identity()
	return id != 0
}

// IsAdmin: đã đăng nhập và có vai trò "admin". Kiểm cả id != 0 để một role sót lại
// mà không có người dùng không bao giờ được tính là admin.
func (s *Session) IsAdmin() bool {
	id, role := s.Identity()
	return id != 0 && role == "admin"
}

// Push gửi một tin chủ động tới đúng client này (không cần req_id).
func (s *Session) Push(t MsgType, payload any) error {
	return s.bridge.push(s.ConnID, t, payload)
}

// Kick yêu cầu netcore đóng kết nối này (gateway nhận KICK thì đóng socket client).
func (s *Session) Kick() error {
	return s.bridge.send(&Frame{Header: Header{Kind: KindKick, ConnID: s.ConnID}})
}
