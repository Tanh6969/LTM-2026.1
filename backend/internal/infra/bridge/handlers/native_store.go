package handlers

// native_store.go - NativeStore (truy cập PostgreSQL trực tiếp cho các luồng viết mới) và phần
// tài khoản: đăng ký, đăng nhập, nối lại phiên, đăng xuất, xem/sửa hồ sơ, đổi mật khẩu.
//
// Phiên đăng nhập (bảng Sessions):
//   - Login sinh sessionId ngẫu nhiên 32 byte (64 ký tự hex), sống 30 ngày, trả cho app.
//   - App lưu sessionId; mỗi lần kết nối lại gửi AUTH_RESUME để Resume gắn lại danh tính.
//   - server.go gọi Resume (qua ValidateSession) trước request cần đăng nhập, nên xóa dòng
//     Sessions (đăng xuất, đổi mật khẩu) là phiên mất hiệu lực ngay ở mọi kết nối.
//
// Chống dò mật khẩu: sai 5 lần trong 15 phút thì khóa tạm email đó (ACCOUNT_TEMP_LOCKED).

import (
	"context"      // context.Context truyền hạn chót của request vào truy vấn DB.
	"crypto/rand"  // rand.Read: sinh sessionId ngẫu nhiên an toàn (không đoán được).
	"encoding/hex" // hex.EncodeToString/DecodeString: sessionId dạng 64 ký tự hex.
	"errors"       // errors.As lấy mã lỗi PostgreSQL; errors.Is nhận ra pgx.ErrNoRows.
	"regexp"       // regexp.MustCompile: mẫu kiểm email, số điện thoại.
	"strings"      // strings.ToLower/TrimSpace: chuẩn hóa email, họ tên.
	"sync"         // sync.Mutex bảo vệ cache tìm chuyến (nhiều request chạy song song).
	"time"         // time.Time hạn cache; time.Parse kiểm ngày sinh.

	"github.com/jackc/pgx/v5"          // pgx.ErrNoRows: không tìm thấy dòng.
	"github.com/jackc/pgx/v5/pgconn"   // pgconn.PgError: đọc mã lỗi SQLSTATE (23505 = trùng khóa).
	"github.com/jackc/pgx/v5/pgxpool"  // pgxpool.Pool: pool kết nối DB dùng chung.
	"golang.org/x/crypto/bcrypt"       // bcrypt.GenerateFromPassword/CompareHashAndPassword: băm mật khẩu.
	"ltm-flight/internal/infra/bridge" // bridge.NewError, Status*, MsgType.
)

var emailPattern = regexp.MustCompile(`^[^\s@]+@[^\s@]+\.[^\s@]+$`) // dạng a@b.c, không có khoảng trắng
var phonePattern = regexp.MustCompile(`^[0-9]{10}$`)                // đúng 10 chữ số

// NativeStore gom pool DB và các móc nối tới server cho các handler viết mới
// (tài khoản, tìm chuyến, đặt vé, thông báo, vé điện tử, email).
type NativeStore struct {
	Pool  *pgxpool.Pool
	mu    sync.Mutex             // bảo vệ cache
	cache map[string]searchCache // kết quả FLIGHT_SEARCH theo bộ tham số (native_flight.go)
	// Broadcast đẩy tin PUSH tới mọi client (gán bằng Server.Broadcast trong main).
	// Để nil thì bỏ qua (vd trong test).
	Broadcast func(t bridge.MsgType, payload any) error
	// PushUser đẩy tin tới mọi kết nối đang đăng nhập bằng userID (Server.PushToUser). Nil = bỏ qua.
	PushUser func(userID int64, t bridge.MsgType, payload any) int
	// MailerAddress là nơi netcore/bin/mail_server lắng nghe. Rỗng = không gửi email.
	MailerAddress string
}

// searchCache: một kết quả tìm chuyến đã lưu và thời điểm hết hạn.
type searchCache struct {
	until time.Time
	data  []map[string]any
}

// profile là hồ sơ người dùng trả cho app (tên trường JSON theo app).
type profile struct {
	ID             int64  `json:"id"`
	Email          string `json:"email"`
	FirstName      string `json:"firstName"`
	LastName       string `json:"lastName"`
	Phone          string `json:"phoneNumber"`
	Gender         string `json:"gender"`
	BirthDate      string `json:"dateOfBirth"`
	Identification string `json:"identificationNumber"`
	Address        string `json:"address"`
	Role           string `json:"role"`
}

// validPassword: 8-72 ký tự, có ít nhất một chữ cái và một chữ số.
// Trần 72 vì bcrypt chỉ dùng 72 byte đầu của mật khẩu.
func validPassword(s string) bool {
	if len(s) < 8 || len(s) > 72 {
		return false
	}
	letter, digit := false, false
	for _, r := range s {
		if r >= '0' && r <= '9' {
			digit = true
		}
		if r >= 'A' && r <= 'Z' || r >= 'a' && r <= 'z' {
			letter = true
		}
	}
	return letter && digit
}

// Register tạo tài khoản khách hàng mới.
//
// Trả về: hồ sơ vừa tạo; 400 INVALID_REGISTRATION nếu dữ liệu sai; 409 EMAIL_EXISTS nếu email đã dùng.
func (n *NativeStore) Register(ctx context.Context, first, last, email, password, phone string) (profile, error) {
	email = strings.ToLower(strings.TrimSpace(email))
	if !emailPattern.MatchString(email) || !validPassword(password) || !phonePattern.MatchString(phone) || strings.TrimSpace(first) == "" || strings.TrimSpace(last) == "" {
		return profile{}, bridge.NewError(bridge.StatusBadRequest, "INVALID_REGISTRATION")
	}
	// Chỉ lưu bản băm bcrypt (cost 10), không bao giờ lưu mật khẩu gốc.
	hash, err := bcrypt.GenerateFromPassword([]byte(password), 10)
	if err != nil {
		return profile{}, err
	}
	var p profile
	err = n.Pool.QueryRow(ctx, `INSERT INTO Users(email,hashed_password,first_name,last_name,phone_number,role)
		VALUES($1,$2,$3,$4,$5,'customer') RETURNING user_id,email,first_name,last_name,phone_number,role`,
		email, string(hash), strings.TrimSpace(first), strings.TrimSpace(last), phone).
		Scan(&p.ID, &p.Email, &p.FirstName, &p.LastName, &p.Phone, &p.Role)
	// Không kiểm "email đã có chưa" trước khi INSERT (hai người đăng ký cùng lúc vẫn lọt);
	// để ràng buộc UNIQUE của DB chặn, rồi đổi lỗi 23505 thành EMAIL_EXISTS.
	var pe *pgconn.PgError
	if errors.As(err, &pe) && pe.Code == "23505" {
		return profile{}, bridge.NewError(bridge.StatusConflict, "EMAIL_EXISTS")
	}
	return p, err
}

// Login kiểm email/mật khẩu và tạo phiên mới.
//
// Trả về: (hồ sơ, sessionId 64 ký tự hex, nil) khi thành công;
// 401 INVALID_CREDENTIALS khi sai, 401 ACCOUNT_TEMP_LOCKED khi đã sai 5 lần trong 15 phút.
func (n *NativeStore) Login(ctx context.Context, email, password string) (profile, string, error) {
	email = strings.ToLower(strings.TrimSpace(email))
	if !emailPattern.MatchString(email) || password == "" {
		return profile{}, "", bridge.NewError(bridge.StatusBadRequest, "INVALID_CREDENTIALS")
	}
	// Xếp hàng các lần thử của cùng một email, kể cả từ nhiều kết nối cùng lúc: advisory lock
	// theo băm của email, tự nhả khi transaction kết thúc. Không có khóa này, 10 lần thử song song
	// có thể cùng đọc "mới sai 4 lần" và lọt qua giới hạn 5.
	tx, err := n.Pool.Begin(ctx)
	if err != nil {
		return profile{}, "", err
	}
	defer tx.Rollback(ctx)
	if _, err = tx.Exec(ctx, `SELECT pg_advisory_xact_lock(hashtextextended($1, 0))`, email); err != nil {
		return profile{}, "", err
	}
	var failures int
	if err = tx.QueryRow(ctx, `SELECT count(*) FROM LoginAttempts WHERE email=$1 AND attempted_at > now()-interval '15 minutes'`, email).Scan(&failures); err != nil {
		return profile{}, "", err
	}
	if failures >= 5 {
		return profile{}, "", bridge.NewError(bridge.StatusUnauthorized, "ACCOUNT_TEMP_LOCKED")
	}
	var p profile
	var hash string
	err = tx.QueryRow(ctx, `SELECT user_id,email,coalesce(first_name,''),coalesce(last_name,''),coalesce(phone_number,''),role::text,hashed_password
		FROM Users WHERE lower(email)=$1 AND is_active=true AND deleted_at IS NULL`, email).
		Scan(&p.ID, &p.Email, &p.FirstName, &p.LastName, &p.Phone, &p.Role, &hash)
	if err != nil && !errors.Is(err, pgx.ErrNoRows) {
		return profile{}, "", err
	}
	// Email không tồn tại và sai mật khẩu trả cùng một lỗi, để không dò được email nào đã đăng ký.
	if err != nil || bcrypt.CompareHashAndPassword([]byte(hash), []byte(password)) != nil {
		// Ghi lại lần sai rồi COMMIT (không để defer Rollback xóa mất lần đếm này).
		if _, err = tx.Exec(ctx, `INSERT INTO LoginAttempts(email) VALUES($1)`, email); err != nil {
			return profile{}, "", err
		}
		if err = tx.Commit(ctx); err != nil {
			return profile{}, "", err
		}
		return profile{}, "", bridge.NewError(bridge.StatusUnauthorized, "INVALID_CREDENTIALS")
	}
	// Đúng mật khẩu: sinh sessionId 32 byte ngẫu nhiên, xóa bộ đếm sai, lưu phiên 30 ngày.
	var bytes [32]byte
	if _, err = rand.Read(bytes[:]); err != nil {
		return profile{}, "", err
	}
	id := hex.EncodeToString(bytes[:])
	if _, err = tx.Exec(ctx, `DELETE FROM LoginAttempts WHERE email=$1`, email); err != nil {
		return profile{}, "", err
	}
	if _, err = tx.Exec(ctx, `INSERT INTO Sessions(session_id,user_id,expires_at) VALUES($1,$2,now()+interval '30 days')`, id, p.ID); err != nil {
		return profile{}, "", err
	}
	if err = tx.Commit(ctx); err != nil {
		return profile{}, "", err
	}
	return p, id, nil
}

// Resume tra phiên theo sessionId; còn hạn và tài khoản còn hoạt động thì trả hồ sơ.
// Đồng thời cập nhật last_seen_at. Dùng cho AUTH_RESUME và cho ValidateSession của server.
//
// Trả về: 401 INVALID_SESSION nếu id sai dạng, không có, hết hạn, hoặc tài khoản bị khóa/xóa.
func (n *NativeStore) Resume(ctx context.Context, id string) (profile, error) {
	var p profile
	// Kiểm dạng trước (64 ký tự hex) để chuỗi rác không tốn một lần truy vấn DB.
	if len(id) != 64 {
		return p, bridge.NewError(bridge.StatusUnauthorized, "INVALID_SESSION")
	}
	if _, err := hex.DecodeString(id); err != nil {
		return p, bridge.NewError(bridge.StatusUnauthorized, "INVALID_SESSION")
	}
	err := n.Pool.QueryRow(ctx, `UPDATE Sessions s SET last_seen_at=now() FROM Users u
		WHERE s.session_id=$1 AND s.user_id=u.user_id AND s.expires_at>now() AND u.is_active=true AND u.deleted_at IS NULL
		RETURNING u.user_id,u.email,coalesce(u.first_name,''),coalesce(u.last_name,''),coalesce(u.phone_number,''),u.role::text`, id).
		Scan(&p.ID, &p.Email, &p.FirstName, &p.LastName, &p.Phone, &p.Role)
	if errors.Is(err, pgx.ErrNoRows) {
		return p, bridge.NewError(bridge.StatusUnauthorized, "INVALID_SESSION")
	}
	return p, err
}

// Logout xóa phiên trong DB; mọi kết nối đang dùng sessionId này sẽ bị ValidateSession từ chối.
func (n *NativeStore) Logout(ctx context.Context, id string) error {
	_, err := n.Pool.Exec(ctx, `DELETE FROM Sessions WHERE session_id=$1`, id)
	return err
}

// Profile đọc hồ sơ đầy đủ của người dùng uid (AUTH_PROFILE). Trường NULL trả "" cho app dễ hiển thị.
func (n *NativeStore) Profile(ctx context.Context, uid int64) (profile, error) {
	var p profile
	err := n.Pool.QueryRow(ctx, `SELECT user_id,email,coalesce(first_name,''),coalesce(last_name,''),coalesce(phone_number,''),
		gender::text,coalesce(date_of_birth::text,''),coalesce(identification_number,''),coalesce(address,''),role::text
		FROM Users WHERE user_id=$1`, uid).
		Scan(&p.ID, &p.Email, &p.FirstName, &p.LastName, &p.Phone, &p.Gender, &p.BirthDate, &p.Identification, &p.Address, &p.Role)
	return p, err
}

// Update sửa hồ sơ (AUTH_UPDATE) rồi trả hồ sơ mới. Email và vai trò không sửa được ở đây.
//
// Trả về: 400 INVALID_PROFILE (số điện thoại/giới tính sai), 400 INVALID_BIRTH_DATE.
func (n *NativeStore) Update(ctx context.Context, uid int64, p profile) (profile, error) {
	if !phonePattern.MatchString(p.Phone) || (p.Gender != "Male" && p.Gender != "Female" && p.Gender != "Other") {
		return profile{}, bridge.NewError(bridge.StatusBadRequest, "INVALID_PROFILE")
	}
	// birth để kiểu any: không nhập ngày sinh thì truyền nil, DB ghi NULL thay vì ngày 0001-01-01.
	var birth any
	if p.BirthDate != "" {
		d, e := time.Parse("2006-01-02", p.BirthDate)
		if e != nil {
			return profile{}, bridge.NewError(bridge.StatusBadRequest, "INVALID_BIRTH_DATE")
		}
		birth = d
	}
	_, err := n.Pool.Exec(ctx, `UPDATE Users SET first_name=$2,last_name=$3,phone_number=$4,gender=$5,date_of_birth=$6,
		identification_number=$7,address=$8 WHERE user_id=$1`,
		uid, strings.TrimSpace(p.FirstName), strings.TrimSpace(p.LastName), p.Phone, p.Gender, birth, p.Identification, p.Address)
	if err != nil {
		return profile{}, err
	}
	return n.Profile(ctx, uid)
}

// ChangePassword đổi mật khẩu sau khi kiểm mật khẩu cũ, rồi đăng xuất mọi phiên KHÁC.
//
// Tham số:
//
//	uid         : người dùng đang đăng nhập.
//	current     : sessionId của kết nối đang gọi, được giữ lại để người dùng không bị đăng xuất.
//	old         : mật khẩu cũ (bắt buộc đúng).
//	newPassword : mật khẩu mới (theo validPassword).
func (n *NativeStore) ChangePassword(ctx context.Context, uid int64, current, old, newPassword string) error {
	if !validPassword(newPassword) {
		return bridge.NewError(bridge.StatusBadRequest, "INVALID_PASSWORD")
	}
	tx, err := n.Pool.Begin(ctx)
	if err != nil {
		return err
	}
	defer tx.Rollback(ctx)
	var hash string
	// FOR UPDATE khóa dòng người dùng: hai lần đổi mật khẩu cùng lúc chạy lần lượt.
	if err = tx.QueryRow(ctx, `SELECT hashed_password FROM Users WHERE user_id=$1 FOR UPDATE`, uid).Scan(&hash); err != nil {
		return err
	}
	if bcrypt.CompareHashAndPassword([]byte(hash), []byte(old)) != nil {
		return bridge.NewError(bridge.StatusUnauthorized, "INVALID_OLD_PASSWORD")
	}
	newHash, err := bcrypt.GenerateFromPassword([]byte(newPassword), 10)
	if err != nil {
		return err
	}
	if _, err = tx.Exec(ctx, `UPDATE Users SET hashed_password=$2 WHERE user_id=$1`, uid, string(newHash)); err != nil {
		return err
	}
	// Ai đang đăng nhập bằng mật khẩu cũ ở nơi khác sẽ bị đăng xuất.
	if _, err = tx.Exec(ctx, `DELETE FROM Sessions WHERE user_id=$1 AND session_id<>$2`, uid, current); err != nil {
		return err
	}
	return tx.Commit(ctx)
}
