// server.go - Server TCP của Go nhận kết nối từ C gateway (netcore/bin/bridge_gateway).
//
// Mô hình: concurrent server, mỗi kết nối một goroutine đọc, mỗi yêu cầu một goroutine xử lý.
//
//	ListenAndServe ── net.Listen(":9100") ──> Serve: vòng lặp Accept
//	    └─ mỗi kết nối gateway mở tới -> một bridgeConn, một goroutine chạy bridgeConn.serve:
//	         vòng lặp ReadFrame -> dispatch:
//	           REQUEST    -> goroutine handleRequest: kiểm quyền, gọi handler, send(RESPONSE)
//	           CONN_OPEN  -> tạo Session cho conn_id (đăng nhập chưa, là ai)
//	           CONN_CLOSE -> xóa Session
//	           PING       -> trả PONG ngay
//
// Gateway mở MỘT kết nối bridge riêng cho MỖI client (bridge_gateway.c, serve_client), nên trên
// thực tế mỗi bridgeConn ứng với đúng một app đang mở và chứa một Session. Code vẫn giữ map
// sessions theo conn_id để chạy được cả khi một kết nối mang nhiều client (vd tools/bridge_cli).
//
// Chiều ngược lại (Go chủ động gửi, không chờ yêu cầu): PushToUser và Broadcast gửi khung PUSH,
// gateway chuyển thẳng xuống client.
//
// Nhiều goroutine cùng ghi lên một kết nối (response của các handler, push từ worker), nên mọi
// lần ghi đi qua bridgeConn.send có khóa wmu, để byte của hai khung không xen vào nhau.

package bridge

import (
	"bufio"         // bufio.NewReaderSize: đệm đọc 64 KiB, giảm số lần gọi recv khi ReadFrame đọc từng phần.
	"context"       // context.WithCancel/WithTimeout: hủy handler khi mất kết nối, giới hạn thời gian xử lý.
	"encoding/json" // json.Marshal/Unmarshal: payload là JSON; json.RawMessage chuyển payload cho handler.
	"errors"        // errors.Is: nhận ra io.EOF, net.ErrClosed (đóng bình thường, không cần log lỗi).
	"fmt"           // fmt.Sprintf/Errorf: tạo nội dung log và lỗi.
	"io"            // io.EOF: gateway đóng kết nối đúng ranh giới khung.
	"net"           // net.Listen, net.Listener.Accept, net.Conn (Write, Close, SetWriteDeadline, RemoteAddr), net.ErrClosed.
	"sync"          // sync.Mutex: khóa map và khóa ghi; sync.WaitGroup: chờ goroutine kết thúc khi tắt.
	"time"          // time.Duration, time.Now, time.Sleep: timeout, deadline ghi, đo thời gian xử lý.
)

// Config của server kênh nội bộ. Trường để trống sẽ lấy giá trị mặc định (xem NewServer).
type Config struct {
	Network        string        // "tcp" (mặc định) hoặc "unix"
	Address        string        // vd ":9100" hoặc "/tmp/ltm-bridge.sock"
	MaxInFlight    int           // số yêu cầu xử lý song song tối đa trên mỗi đường nối (mặc định 64)
	RequestTimeout time.Duration // hạn xử lý một yêu cầu (mặc định 15s)
	WriteTimeout   time.Duration // hạn ghi một khung (mặc định 10s)
	Logger         FrameLogger   // mặc định NopLogger
}

// Server lắng nghe kết nối từ netcore (C), đọc khung, gọi handler và trả phản hồi.
// Gateway mở một kết nối cho mỗi client nên server thường giữ nhiều bridgeConn cùng lúc;
// gateway khởi động lại thì các kết nối cũ đóng và kết nối mới được Accept như bình thường.
type Server struct {
	cfg    Config
	router *Router

	mu      sync.Mutex               // bảo vệ ln và bridges (Accept, push, Stats chạy ở các goroutine khác nhau)
	ln      net.Listener             // socket lắng nghe; nil khi chưa Serve
	bridges map[*bridgeConn]struct{} // các kết nối gateway đang mở (dùng map như một tập hợp)
	wg      sync.WaitGroup           // đếm goroutine serve đang chạy, để Serve chờ hết trước khi trả về
}

// NewServer tạo server với cấu hình cfg (điền mặc định cho trường trống) và bảng định tuyến router.
// Chưa mở cổng: gọi ListenAndServe hoặc Serve để bắt đầu phục vụ.
func NewServer(cfg Config, router *Router) *Server {
	if cfg.Network == "" {
		cfg.Network = "tcp"
	}
	if cfg.MaxInFlight <= 0 {
		cfg.MaxInFlight = 64
	}
	if cfg.RequestTimeout <= 0 {
		cfg.RequestTimeout = 15 * time.Second
	}
	if cfg.WriteTimeout <= 0 {
		cfg.WriteTimeout = 10 * time.Second
	}
	if cfg.Logger == nil {
		cfg.Logger = NopLogger{}
	}
	return &Server{cfg: cfg, router: router, bridges: make(map[*bridgeConn]struct{})}
}

// Addr trả về địa chỉ đang lắng nghe (nil nếu chưa Serve). Hữu ích khi Address là ":0" trong test:
// hệ điều hành tự chọn cổng trống, test đọc lại cổng thật ở đây.
func (s *Server) Addr() net.Addr {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.ln == nil {
		return nil
	}
	return s.ln.Addr()
}

// ListenAndServe mở cổng theo Config (net.Listen = socket + bind + listen) rồi phục vụ
// cho đến khi ctx bị hủy (Ctrl+C trong main.go).
//
// Trả về: lỗi mở cổng (vd cổng đã có tiến trình khác dùng), hoặc nil khi dừng bình thường.
func (s *Server) ListenAndServe(ctx context.Context) error {
	ln, err := net.Listen(s.cfg.Network, s.cfg.Address)
	if err != nil {
		return err
	}
	return s.Serve(ctx, ln)
}

// Serve nhận kết nối từ ln cho đến khi ctx bị hủy (trả nil) hoặc listener lỗi.
//
// Mỗi kết nối được giao cho một goroutine riêng (bridgeConn.serve), nên vòng Accept không bao
// giờ bị một kết nối chậm làm tắc. Khi dừng: đóng listener, đóng mọi kết nối, chờ các goroutine
// thoát hết rồi mới trả về, để main.go đóng pool DB an toàn.
func (s *Server) Serve(ctx context.Context, ln net.Listener) error {
	s.mu.Lock()
	s.ln = ln
	s.mu.Unlock()

	// Accept() chặn và không nhận ctx, nên cách duy nhất để nó thoát là đóng listener:
	// goroutine này đóng ln khi ctx bị hủy. Kênh stop cho goroutine thoát nếu Serve kết thúc vì lý do khác.
	stop := make(chan struct{})
	defer close(stop)
	go func() {
		select {
		case <-ctx.Done():
			ln.Close()
		case <-stop:
		}
	}()

	for {
		conn, err := ln.Accept()
		if err != nil {
			// Listener đã bị đóng (do ctx hủy): thoát vòng lặp, đây là đường dừng bình thường.
			if ctx.Err() != nil || errors.Is(err, net.ErrClosed) {
				break
			}
			// Lỗi tạm thời (hết file descriptor...): nghỉ một chút rồi thử lại, tránh vòng lặp nóng.
			time.Sleep(100 * time.Millisecond)
			continue
		}
		b := newBridgeConn(s, conn)
		s.addBridge(b)
		s.wg.Add(1)
		// Mỗi kết nối netcore có một goroutine đọc khung và điều phối các request.
		go func() {
			defer s.wg.Done()
			defer s.removeBridge(b)
			b.serve(ctx)
		}()
	}

	// Đóng socket của mọi kết nối: ReadFrame trong từng goroutine serve sẽ lỗi và thoát.
	s.closeAllBridges()
	s.wg.Wait()
	return nil
}

// addBridge thêm kết nối mới vào tập bridges (để push và Stats nhìn thấy nó).
func (s *Server) addBridge(b *bridgeConn) {
	s.mu.Lock()
	s.bridges[b] = struct{}{}
	s.mu.Unlock()
}

// removeBridge bỏ kết nối khỏi tập bridges khi goroutine serve của nó kết thúc.
func (s *Server) removeBridge(b *bridgeConn) {
	s.mu.Lock()
	delete(s.bridges, b)
	s.mu.Unlock()
}

// closeAllBridges đóng socket mọi kết nối khi server dừng.
// Chép danh sách ra rồi mới Close ngoài khóa: Close làm goroutine serve thoát và gọi removeBridge,
// hàm đó cũng cần s.mu; nếu còn giữ khóa ở đây sẽ dễ tự khóa chết.
func (s *Server) closeAllBridges() {
	s.mu.Lock()
	list := make([]*bridgeConn, 0, len(s.bridges))
	for b := range s.bridges {
		list = append(list, b)
	}
	s.mu.Unlock()
	for _, b := range list {
		b.conn.Close()
	}
}

// snapshotBridges trả bản chép danh sách kết nối hiện có.
// Người gọi duyệt và ghi mạng trên bản chép mà không giữ s.mu, nên một kết nối chậm không làm
// tắc Accept hay các lần push khác.
func (s *Server) snapshotBridges() []*bridgeConn {
	s.mu.Lock()
	defer s.mu.Unlock()
	list := make([]*bridgeConn, 0, len(s.bridges))
	for b := range s.bridges {
		list = append(list, b)
	}
	return list
}

// PushToUser đẩy một tin tới MỌI kết nối đang đăng nhập bằng userID (một người có thể mở nhiều app).
// Dùng cho FLIGHT_NOTICE: admin báo trễ/hủy chuyến thì chỉ khách có vé chuyến đó nhận.
//
// Tham số:
//
//	userID  : người nhận.
//	t       : loại tin (vd MsgFlightNotice).
//	payload : giá trị sẽ mã hóa JSON làm payload.
//
// Trả về số kết nối đã gửi. 0 nghĩa là người đó đang offline (thông báo vẫn nằm trong bảng
// Notifications, app tải lại bằng NOTIFY_LIST khi đăng nhập).
func (s *Server) PushToUser(userID int64, t MsgType, payload any) int {
	data, err := json.Marshal(payload)
	if err != nil {
		return 0
	}
	sent := 0
	for _, b := range s.snapshotBridges() {
		for _, sess := range b.snapshotSessions() {
			if id, _ := sess.Identity(); id == userID {
				// Kiểm lại phiên trong DB trước khi gửi: phiên có thể đã bị đăng xuất hoặc thu hồi
				// từ nơi khác mà kết nối này chưa biết. Không kiểm thì tin riêng tư có thể tới
				// một app không còn quyền xem.
				validCtx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
				valid := s.router.ValidateSession == nil || s.router.ValidateSession(validCtx, sess)
				cancel()
				if !valid {
					// Phiên hết hiệu lực: đưa kết nối về khách vãng lai, yêu cầu sau sẽ nhận 401.
					sess.ClearIdentity()
					sess.SetSessionID("")
					continue
				}
				f := &Frame{Header: Header{Kind: KindPush, Type: t, ConnID: sess.ConnID}, Payload: data}
				if b.send(f) == nil {
					b.logOut(sess, f, "")
					sent++
				}
			}
		}
	}
	return sent
}

// Broadcast đẩy một tin tới tất cả client (dùng cho SEAT_MAP_CHANGED: ai đang xem sơ đồ ghế
// chuyến đó thì cập nhật ngay).
//
// Gửi một khung PUSH với conn_id = 0 trên mỗi kết nối gateway. Gateway không xét conn_id của
// PUSH mà chuyển thẳng cho client của kết nối đó; vì mỗi client có một kết nối riêng, gửi lên
// mọi kết nối là tới được mọi client.
//
// Trả về lỗi ghi đầu tiên (nếu có); các kết nối còn lại vẫn được gửi.
func (s *Server) Broadcast(t MsgType, payload any) error {
	data, err := json.Marshal(payload)
	if err != nil {
		return err
	}
	var firstErr error
	for _, b := range s.snapshotBridges() {
		f := &Frame{Header: Header{Kind: KindPush, Type: t, ConnID: 0}, Payload: data}
		if err := b.send(f); err != nil && firstErr == nil {
			firstErr = err
		}
	}
	return firstErr
}

// Stats cho giám sát: số đường nối từ netcore và số client đang có.
func (s *Server) Stats() (bridges, sessions int) {
	list := s.snapshotBridges()
	for _, b := range list {
		sessions += len(b.snapshotSessions())
	}
	return len(list), sessions
}

// bridgeConn là một kết nối TCP/Unix từ netcore tới Go (với gateway hiện tại: một client).
type bridgeConn struct {
	srv    *Server
	conn   net.Conn
	remote string // địa chỉ của gateway (RemoteAddr); dùng khi CONN_OPEN chưa cho biết IP thật của client

	wmu sync.Mutex // chỉ cho một goroutine ghi tại một thời điểm để khung không bị trộn

	smu      sync.Mutex          // bảo vệ sessions
	sessions map[uint32]*Session // conn_id -> trạng thái client

	sem      chan struct{}  // giới hạn số handler chạy song song (semaphore bằng kênh có đệm)
	handlers sync.WaitGroup // đếm handler đang chạy, để serve chờ hết trước khi trả về
}

// newBridgeConn bọc một kết nối vừa Accept: ghi lại địa chỉ bên kia và tạo semaphore
// dung lượng MaxInFlight.
func newBridgeConn(s *Server, conn net.Conn) *bridgeConn {
	return &bridgeConn{
		srv:      s,
		conn:     conn,
		remote:   conn.RemoteAddr().String(),
		sessions: make(map[uint32]*Session),
		sem:      make(chan struct{}, s.cfg.MaxInFlight),
	}
}

// serve là vòng lặp đọc của một kết nối: đọc từng khung và điều phối cho tới khi kết nối đóng.
// Chỉ goroutine này đọc socket, nên đọc không cần khóa (ghi thì có, xem send).
// Trước khi trả về, chờ mọi handler của kết nối này kết thúc.
func (b *bridgeConn) serve(ctx context.Context) {
	// Hủy ctx khi đường nối đứt để các handler đang chạy (đang chờ DB...) bỏ cuộc sớm,
	// vì phản hồi của chúng không còn đường để gửi về.
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	defer b.conn.Close()

	b.sysLog(0, "", "netcore connected")
	br := bufio.NewReaderSize(b.conn, 64<<10)
	for {
		f, err := ReadFrame(br)
		if err != nil {
			// EOF / ErrClosed là đóng bình thường (client thoát, server tắt), chỉ log khi là lỗi thật
			// như khung hỏng (ErrBadMagic...) hoặc đứt giữa khung.
			if !errors.Is(err, io.EOF) && !errors.Is(err, net.ErrClosed) && ctx.Err() == nil {
				b.sysLog(0, "", fmt.Sprintf("read error: %v", err))
			}
			break
		}
		b.dispatch(ctx, f)
	}
	cancel()
	b.handlers.Wait()
	b.sysLog(0, "", "netcore disconnected")
}

// dispatch xử lý một khung vừa đọc, theo Kind.
// REQUEST được giao cho goroutine riêng để vòng đọc không bị một yêu cầu chậm làm tắc;
// các loại còn lại xử lý ngay vì chỉ đụng tới bộ nhớ.
func (b *bridgeConn) dispatch(ctx context.Context, f *Frame) {
	switch f.Kind {
	case KindRequest:
		// Mỗi request chạy riêng; semaphore giới hạn đồng thời và tạo backpressure nếu đã đầy:
		// vòng đọc dừng ở đây, không đọc thêm khung, TCP tự làm bên gửi chậm lại.
		// Vì phản hồi có thể về khác thứ tự request, client/gateway ghép bằng req_id.
		// (Gateway hiện chỉ cho mỗi client một yêu cầu đang chờ, nên thực tế mỗi kết nối chạy 1 handler.)
		select {
		case b.sem <- struct{}{}:
		case <-ctx.Done():
			return
		}
		b.handlers.Add(1)
		go func() {
			defer b.handlers.Done()
			defer func() { <-b.sem }()
			b.handleRequest(ctx, f)
		}()

	case KindConnOpen:
		// Gateway báo client mới kèm IP thật (Go chỉ thấy IP của gateway).
		var info struct {
			Remote    string `json:"remote"`
			Transport string `json:"transport"`
		}
		_ = json.Unmarshal(f.Payload, &info) // payload hỏng thì để trống, openSession tự lấy địa chỉ gateway
		b.openSession(f.ConnID, info.Remote, info.Transport)
		b.sysLog(f.ConnID, info.Remote, "client connected via "+info.Transport)

	case KindConnClose:
		if s := b.closeSession(f.ConnID); s != nil {
			b.sysLog(f.ConnID, s.Remote, "client disconnected")
		}

	case KindPing:
		// Trả PONG cùng req_id và payload để bên gửi ghép và đo thời gian vòng.
		_ = b.send(&Frame{Header: Header{Kind: KindPong, ReqID: f.ReqID}, Payload: f.Payload})

	case KindPong:
		// không cần xử lý: Go không tự gửi PING

	default:
		b.sysLog(f.ConnID, "", fmt.Sprintf("bo qua khung kind=%d", f.Kind))
	}
}

// handleRequest xử lý một REQUEST từ đầu tới cuối (chạy trên goroutine riêng):
//  1. ghi log IN;
//  2. kiểm quyền/phiên theo bảng route, sai thì dựng khung lỗi luôn, không gọi handler;
//  3. gọi handler với timeout RequestTimeout;
//  4. gửi RESPONSE (cùng type, conn_id, req_id) và ghi log OUT kèm thời gian xử lý.
//
// Luôn gửi đúng một RESPONSE cho mỗi REQUEST, kể cả khi lỗi: gateway chỉ cho client gửi yêu cầu
// tiếp khi đã nhận phản hồi, thiếu phản hồi thì app treo chờ.
func (b *bridgeConn) handleRequest(ctx context.Context, f *Frame) {
	start := time.Now()
	sess := b.session(f.ConnID)
	uid, _ := sess.Identity()
	// Ghi IN trước khi xử lý; response sẽ dùng lại conn_id/req_id để gateway trả đúng client.
	b.srv.cfg.Logger.LogFrame(FrameEvent{
		Dir: DirIn, Remote: sess.Remote, ConnID: f.ConnID, UserID: uid, Kind: f.Kind, Type: f.Type,
		ReqID: f.ReqID, Size: len(f.Payload), Payload: f.Payload,
	})

	resp := &Frame{Header: Header{Kind: KindResponse, Type: f.Type, ConnID: f.ConnID, ReqID: f.ReqID}}
	note := ""

	rt, ok := b.srv.router.routes[f.Type]
	// Các nhánh được xét theo thứ tự, nhánh đầu tiên đúng sẽ quyết định kết quả.
	switch {
	// Kiểm tra quyền và session trước khi gọi handler nghiệp vụ.
	// Cả nhóm 0x07xx (quản trị) và 0x08xx (giám sát) chỉ cho admin. Nhánh này đứng trước "!ok"
	// nên mã chưa đăng ký trong nhóm cũng nhận 403 chứ không phải 501: người không phải admin
	// không phân biệt được mã nào có thật.
	case (uint16(f.Type)>>8 == 0x07 || uint16(f.Type)>>8 == 0x08) && !sess.IsAdmin():
		failFrame(resp, StatusForbidden, "FORBIDDEN")
	// Trùng với nhánh AuthUser bên dưới (route BOOKING_HISTORY đã đăng ký AuthUser);
	// giữ làm chốt chặn thêm cho dữ liệu cá nhân, không phụ thuộc vào cách đăng ký route.
	case f.Type == MsgBookingHistory && !sess.IsAuthenticated():
		failFrame(resp, StatusUnauthorized, "authentication required")
	case !ok:
		failFrame(resp, StatusUnknownType, "unknown message type")
	case rt.auth >= AuthUser && !sess.IsAuthenticated():
		failFrame(resp, StatusUnauthorized, "authentication required")
	// Kết nối nhớ danh tính từ lúc đăng nhập; kiểm lại phiên trong DB để đăng xuất/hết hạn ở nơi khác
	// có hiệu lực ngay, không đợi app kết nối lại.
	case rt.auth >= AuthUser && b.srv.router.ValidateSession != nil && !b.srv.router.ValidateSession(ctx, sess):
		sess.ClearIdentity()
		sess.SetSessionID("")
		failFrame(resp, StatusUnauthorized, "INVALID_SESSION")
	case rt.auth == AuthAdmin && !sess.IsAdmin():
		failFrame(resp, StatusForbidden, "admin privileges required")
	default:
		cctx, cancel := context.WithTimeout(ctx, b.srv.cfg.RequestTimeout)
		result, err := callHandler(cctx, rt.handler, sess, f.Payload)
		cancel()
		if err != nil {
			status, msg := StatusOf(err)
			failFrame(resp, status, msg)
			note = err.Error() // chỉ ghi vào log server, không gửi cho client
		} else if data, merr := marshalResult(result); merr != nil {
			failFrame(resp, StatusInternal, "internal server error")
			note = merr.Error()
		} else {
			resp.Payload = data
		}
	}

	// Danh tính có thể vừa đổi (đăng nhập/đăng xuất) nên đọc lại để log.
	uid, _ = sess.Identity()
	if err := b.send(resp); err != nil {
		note = "send failed: " + err.Error()
	}
	b.srv.cfg.Logger.LogFrame(FrameEvent{
		Dir: DirOut, Remote: sess.Remote, ConnID: f.ConnID, UserID: uid, Kind: resp.Kind, Type: resp.Type,
		ReqID: resp.ReqID, Status: resp.Status, Size: len(resp.Payload), Elapsed: time.Since(start),
		Note: note, Payload: resp.Payload,
	})
}

// callHandler chạy handler và biến panic thành lỗi 500 để một lỗi không làm sập cả server.
// (Panic không được recover trong một goroutine sẽ dừng toàn bộ tiến trình Go, mọi client mất kết nối.)
//
// Trả về: kết quả và lỗi của handler; err được gán qua giá trị trả về có tên khi panic.
func callHandler(ctx context.Context, h HandlerFunc, s *Session, payload []byte) (result any, err error) {
	defer func() {
		if r := recover(); r != nil {
			err = fmt.Errorf("panic trong handler: %v", r)
		}
	}()
	return h(ctx, s, json.RawMessage(payload))
}

// marshalResult mã hóa kết quả handler thành payload JSON.
// Handler trả nil (không có gì để trả) thì gửi "{}" để app luôn parse được JSON.
// Kết quả quá MaxPayload thì báo lỗi ngay, thay vì để EncodeFrame từ chối lúc gửi và client không nhận được gì.
func marshalResult(v any) ([]byte, error) {
	if v == nil {
		return []byte("{}"), nil
	}
	data, err := json.Marshal(v)
	if err != nil {
		return nil, err
	}
	if len(data) > MaxPayload {
		return nil, ErrPayloadTooLarge
	}
	return data, nil
}

// failFrame biến f thành khung lỗi: đặt status và payload {"message": msg}.
// [OUT] f.Status, f.Payload.
func failFrame(f *Frame, status uint16, msg string) {
	f.Status = status
	f.Payload, _ = json.Marshal(map[string]string{"message": msg})
}

// send mã hóa và ghi một khung. Khóa bảo vệ các response/push từ nhiều goroutine
// không chèn byte vào nhau; deadline ngăn việc ghi bị kẹt vô thời hạn.
//
// Ghi lỗi (kể cả quá deadline) thì đóng luôn kết nối: có thể đã ghi được một phần khung,
// luồng byte phía bên kia đã lệch, không gửi tiếp được khung nào đúng nữa. Đóng socket cũng
// làm vòng đọc serve thoát và dọn dẹp kết nối.
func (b *bridgeConn) send(f *Frame) error {
	buf, err := EncodeFrame(f)
	if err != nil {
		return err
	}
	b.wmu.Lock()
	defer b.wmu.Unlock()
	_ = b.conn.SetWriteDeadline(time.Now().Add(b.srv.cfg.WriteTimeout))
	if _, err := b.conn.Write(buf); err != nil {
		b.conn.Close()
		return err
	}
	return nil
}

// push gửi một khung PUSH tới đúng một client (conn_id) trên kết nối này và ghi log OUT.
// Dùng bởi Session.Push.
func (b *bridgeConn) push(connID uint32, t MsgType, payload any) error {
	data, err := marshalResult(payload)
	if err != nil {
		return err
	}
	f := &Frame{Header: Header{Kind: KindPush, Type: t, ConnID: connID}, Payload: data}
	if err := b.send(f); err != nil {
		return err
	}
	b.logOut(b.session(connID), f, "")
	return nil
}

// logOut ghi log OUT cho một khung Go chủ động gửi (PUSH), kèm user của phiên nhận.
func (b *bridgeConn) logOut(s *Session, f *Frame, note string) {
	uid, _ := s.Identity()
	b.srv.cfg.Logger.LogFrame(FrameEvent{
		Dir: DirOut, Remote: s.Remote, ConnID: f.ConnID, UserID: uid, Kind: f.Kind, Type: f.Type,
		Size: len(f.Payload), Note: note, Payload: f.Payload,
	})
}

// sysLog ghi log SYS (sự kiện kết nối, lỗi đọc). remote trống thì dùng địa chỉ gateway.
func (b *bridgeConn) sysLog(connID uint32, remote, note string) {
	if remote == "" {
		remote = b.remote
	}
	b.srv.cfg.Logger.LogFrame(FrameEvent{Dir: DirSys, Remote: remote, ConnID: connID, Note: note})
}

// session lấy phiên theo conn_id, tự tạo nếu netcore chưa gửi CONN_OPEN (để chịu lỗi hơn).
// Không bao giờ trả nil, nên handleRequest dùng được ngay mà không cần kiểm tra.
func (b *bridgeConn) session(connID uint32) *Session {
	b.smu.Lock()
	defer b.smu.Unlock()
	s, ok := b.sessions[connID]
	if !ok {
		s = &Session{ConnID: connID, Remote: b.remote, bridge: b}
		b.sessions[connID] = s
	}
	return s
}

// openSession tạo phiên mới (chưa đăng nhập) cho conn_id khi nhận CONN_OPEN.
// Nếu conn_id đã có phiên thì bị thay bằng phiên mới: client mới không được thừa hưởng
// danh tính của client cũ.
func (b *bridgeConn) openSession(connID uint32, remote, transport string) {
	b.smu.Lock()
	defer b.smu.Unlock()
	if remote == "" {
		remote = b.remote
	}
	b.sessions[connID] = &Session{ConnID: connID, Remote: remote, Transport: transport, bridge: b}
}

// closeSession xóa phiên của conn_id khi nhận CONN_CLOSE.
// Trả về phiên vừa xóa (để ghi log), hoặc nil nếu không có.
func (b *bridgeConn) closeSession(connID uint32) *Session {
	b.smu.Lock()
	defer b.smu.Unlock()
	s := b.sessions[connID]
	delete(b.sessions, connID)
	return s
}

// snapshotSessions trả bản chép danh sách phiên, để duyệt và gửi push mà không giữ smu.
func (b *bridgeConn) snapshotSessions() []*Session {
	b.smu.Lock()
	defer b.smu.Unlock()
	list := make([]*Session, 0, len(b.sessions))
	for _, s := range b.sessions {
		list = append(list, s)
	}
	return list
}
