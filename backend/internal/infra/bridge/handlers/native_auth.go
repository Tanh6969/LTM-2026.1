package handlers

// native_auth.go - Nối các message tài khoản (0x01xx) với NativeStore (native_store.go).
// Mỗi handler: giải mã JSON -> gọi một hàm store -> gắn/xóa danh tính trên Session -> trả kết quả.
//
// Danh tính của kết nối (Session.SetIdentity) chỉ được gán ở LOGIN và RESUME; từ đó các request
// sau trên cùng kết nối được coi là của người dùng này (server.go kiểm lại phiên mỗi lần).

import (
	"context"       // context.Context của request.
	"encoding/json" // json.RawMessage: payload chưa giải mã.

	"ltm-flight/internal/infra/bridge" // bridge.Router, Session, Msg*, AuthNone/AuthUser.
)

// registerNativeAuth đăng ký REGISTER, LOGIN, RESUME, LOGOUT, PROFILE, UPDATE, CHANGE_PASSWORD.
func registerNativeAuth(r *bridge.Router, n *NativeStore) {
	// AUTH_REGISTER: tạo tài khoản. Không tự đăng nhập: app điền sẵn email vào form đăng nhập,
	// người dùng bấm đăng nhập thì mới gửi AUTH_LOGIN.
	r.Handle(bridge.MsgAuthRegister, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q struct {
			First    string `json:"first_name"`
			Last     string `json:"last_name"`
			Email    string `json:"email"`
			Password string `json:"password"`
			Phone    string `json:"phone_number"`
		}
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		p, err := n.Register(ctx, q.First, q.Last, q.Email, q.Password, q.Phone)
		if err != nil {
			return nil, err
		}
		return map[string]any{"user": p}, nil
	})

	// AUTH_LOGIN: đúng mật khẩu thì gắn danh tính vào kết nối này và trả sessionId cho app lưu.
	r.Handle(bridge.MsgAuthLogin, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q struct {
			Email    string `json:"email"`
			Password string `json:"password"`
		}
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		p, id, err := n.Login(ctx, q.Email, q.Password)
		if err != nil {
			return nil, err
		}
		s.SetIdentity(p.ID, p.Role)
		s.SetSessionID(id)
		return map[string]any{"user": map[string]any{"id": p.ID, "name": p.FirstName + " " + p.LastName, "role": p.Role}, "sessionId": id}, nil
	})

	// AUTH_RESUME: app vừa kết nối lại (conn_id mới, Session mới là khách), gửi sessionId đã lưu
	// để lấy lại danh tính mà không phải nhập mật khẩu.
	r.Handle(bridge.MsgAuthResume, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q struct {
			SessionID string `json:"sessionId"`
		}
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		p, err := n.Resume(ctx, q.SessionID)
		if err != nil {
			return nil, err
		}
		s.SetIdentity(p.ID, p.Role)
		s.SetSessionID(q.SessionID)
		return map[string]any{"user": map[string]any{"id": p.ID, "name": p.FirstName + " " + p.LastName, "role": p.Role}, "sessionId": q.SessionID}, nil
	})

	// AUTH_LOGOUT: xóa phiên trong DB rồi đưa kết nối về khách vãng lai.
	r.Handle(bridge.MsgAuthLogout, bridge.AuthUser, func(ctx context.Context, s *bridge.Session, _ json.RawMessage) (any, error) {
		if err := n.Logout(ctx, s.SessionID()); err != nil {
			return nil, err
		}
		s.SetSessionID("")
		s.ClearIdentity()
		return map[string]string{"message": "logged out"}, nil
	})

	// AUTH_PROFILE: hồ sơ của chính người đang đăng nhập (uid lấy từ Session, không nhận từ payload,
	// nên không xem được hồ sơ người khác).
	r.Handle(bridge.MsgAuthProfile, bridge.AuthUser, func(ctx context.Context, s *bridge.Session, _ json.RawMessage) (any, error) {
		uid, _ := s.Identity()
		return n.Profile(ctx, uid)
	})

	// AUTH_UPDATE: sửa hồ sơ của chính mình.
	r.Handle(bridge.MsgAuthUpdate, bridge.AuthUser, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q profile
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		uid, _ := s.Identity()
		return n.Update(ctx, uid, q)
	})

	// AUTH_CHANGE_PASSWORD: đổi mật khẩu, giữ phiên hiện tại, đăng xuất các phiên khác.
	r.Handle(bridge.MsgAuthPassword, bridge.AuthUser, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q struct {
			Old string `json:"oldPassword"`
			New string `json:"newPassword"`
		}
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		uid, _ := s.Identity()
		if err := n.ChangePassword(ctx, uid, s.SessionID(), q.Old, q.New); err != nil {
			return nil, err
		}
		return map[string]string{"message": "password changed"}, nil
	})
}
