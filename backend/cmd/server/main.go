// Command server chạy phần Go của hệ thống: nhận yêu cầu từ netcore (C) qua kênh nội bộ
// (infra/bridge), gọi usecase và trả phản hồi. Không còn HTTP/REST.
//
// Thứ tự khởi động:
//  1. đọc backend/.env (config.LoadConfig) và message.json;
//  2. mở pool kết nối PostgreSQL, ping thử;
//  3. dựng repository -> usecase -> handler, đăng ký vào Router;
//  4. tạo bridge.Server, nối hàm Broadcast/PushToUser cho tầng nghiệp vụ;
//  5. chạy các goroutine nền: nhả ghế hết hạn (30 giây), xuất vé, gửi email, cập nhật trạng thái chuyến;
//  6. ListenAndServe trên BRIDGE_ADDRESS (mặc định :9100), chờ gateway C kết nối tới.
//
// Ctrl+C (SIGINT) hoặc SIGTERM hủy ctx: server ngừng Accept, đóng các kết nối, chờ handler xong,
// các goroutine nền thoát, rồi pool DB được đóng.
//
// Chạy (thư mục backend): go run ./cmd/server
package main

import (
	"context"       // context.Background, signal.NotifyContext: ctx dùng chung, hủy khi nhận tín hiệu dừng.
	"io"            // io.Writer, io.MultiWriter: ghi log khung ra nhiều đích.
	"log"           // log.Fatal/Printf/Println: log khởi động và lỗi của goroutine nền.
	"os"            // os.Interrupt, os.Stdout, os.MkdirAll, os.OpenFile: tín hiệu dừng và file log.
	"os/signal"     // signal.NotifyContext: Ctrl+C/SIGTERM -> hủy ctx để tắt êm.
	"path/filepath" // filepath.Dir: lấy thư mục của file log để tạo trước.
	"syscall"       // syscall.SIGTERM: tín hiệu dừng gửi bởi kill/systemd.
	"time"          // time.Minute, NewTicker: cấu hình pool DB và nhịp các worker định kỳ.

	"github.com/jackc/pgx/v5/pgxpool"              // pgxpool.ParseConfig, NewWithConfig: pool kết nối PostgreSQL.
	"ltm-flight/config"                            // config.LoadConfig: đọc .env (DB_SOURCE, BRIDGE_ADDRESS, MAILER_ADDRESS...).
	db "ltm-flight/db/sqlc"                        // db.NewStore: truy vấn sinh bởi sqlc.
	"ltm-flight/internal/domain/usecases"          // usecases.NewHealthUseCase (SYS_HEALTH).
	"ltm-flight/internal/domain/usecases/auth"     // auth.NewLoginUseCase.
	"ltm-flight/internal/domain/usecases/customer" // customer.NewCreateCustomerUseCase.
	"ltm-flight/internal/domain/usecases/flight"   // flight.New...UseCase: tìm, xem, liệt kê chuyến bay.
	"ltm-flight/internal/infra/bridge"             // bridge.NewRouter, NewServer, Config, NewTextLogger, Session.
	"ltm-flight/internal/infra/bridge/handlers"    // handlers.Register, Deps, NativeStore.
	"ltm-flight/internal/infra/postgresql"         // postgresql.New...Repository: repository trên PostgreSQL.
	"ltm-flight/pkg/token"                         // token.NewPasetoMaker: tạo/kiểm token đăng nhập.
	"ltm-flight/pkg/utils"                         // utils.LoadMessages: nạp message.json.
)

func main() {
	cfg, err := config.LoadConfig(".")
	if err != nil {
		log.Fatal("cannot load config: ", err)
	}
	if err := utils.LoadMessages("./message.json"); err != nil {
		log.Fatal("cannot load message.json: ", err)
	}

	// ctx bị hủy khi nhận Ctrl+C hoặc SIGTERM; mọi phần (server, worker) đều theo ctx này để tắt êm.
	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	// --- Kết nối database ---
	// Pool giữ sẵn vài kết nối TCP tới PostgreSQL và cho các handler mượn: mở kết nối mới cho mỗi
	// request sẽ tốn một lần bắt tay TCP + xác thực.
	poolConfig, err := pgxpool.ParseConfig(cfg.DBSource)
	if err != nil {
		log.Fatal("cannot parse DB_SOURCE: ", err)
	}
	poolConfig.MaxConns = 20                      // tối đa 20 truy vấn chạy cùng lúc, request thứ 21 chờ
	poolConfig.MinConns = 2                       // luôn giữ sẵn 2 kết nối
	poolConfig.MaxConnLifetime = 30 * time.Minute // kết nối sống quá 30 phút thì được thay mới
	poolConfig.HealthCheckPeriod = time.Minute    // mỗi phút kiểm tra và bỏ kết nối đã chết

	pool, err := pgxpool.NewWithConfig(ctx, poolConfig)
	if err != nil {
		log.Fatal("cannot connect to database: ", err)
	}
	defer pool.Close()
	// Ping ngay để sai mật khẩu/DB chưa chạy lộ ra lúc khởi động, không phải ở request đầu tiên.
	if err := pool.Ping(ctx); err != nil {
		log.Fatal("database is not reachable: ", err)
	}
	store := db.NewStore(pool)

	// --- Repository -> usecase (tầng domain giữ nguyên từ Qairlines) ---
	tokenMaker, err := token.NewPasetoMaker(cfg.TokenSymmetricKey)
	if err != nil {
		log.Fatal("cannot create token maker: ", err)
	}
	userRepo := postgresql.NewUserRepositoryPostgres(&store, tokenMaker)
	customerRepo := postgresql.NewCustomerRepositoryPostgres(&store, tokenMaker)
	flightRepo := postgresql.NewFlightRepositoryPostgres(&store)
	healthRepo := postgresql.NewHealthRepositoryPostgres(&store)

	deps := handlers.Deps{
		Health:         usecases.NewHealthUseCase(healthRepo),
		Login:          auth.NewLoginUseCase(userRepo, tokenMaker),
		CreateCustomer: customer.NewCreateCustomerUseCase(customerRepo, userRepo),
		GetFlight:      flight.NewGetFlightUseCase(flightRepo),
		SearchFlights:  flight.NewSearchFlightsUseCase(flightRepo),
		ListFlights:    flight.NewlistFlightsUseCase(flightRepo),
		TokenMaker:     tokenMaker,
		Native:         &handlers.NativeStore{Pool: pool, MailerAddress: cfg.MailerAddress},
	}

	// --- Định tuyến message và server kênh nội bộ ---
	// Router chọn handler theo MsgType; Session được gắn với conn_id do netcore cấp.
	router := bridge.NewRouter()
	handlers.Register(router, deps)
	// Phiên hợp lệ khi sessionId còn trong DB và vẫn trỏ đúng người dùng, đúng vai trò mà kết nối
	// đang nhớ: đăng xuất ở nơi khác hay đổi quyền đều làm kiểm tra này thất bại.
	router.ValidateSession = func(ctx context.Context, s *bridge.Session) bool {
		p, err := deps.Native.Resume(ctx, s.SessionID())
		uid, role := s.Identity()
		return err == nil && p.ID == uid && p.Role == role
	}

	logWriter, closeLog := openFrameLog(cfg.BridgeLogPath)
	defer closeLog()

	// Logger này ghi log khung riêng của bridge (logs/bridge.log), không phải log chung zerolog.
	// Chỉ môi trường development mới ghi payload; TextLogger sẽ che các trường nhạy cảm.
	srv := bridge.NewServer(bridge.Config{
		Network: cfg.BridgeNetwork,
		Address: cfg.BridgeAddress,
		Logger:  bridge.NewTextLogger(logWriter, cfg.AppEnv == "development"),
	}, router)

	// Đặt vé: đẩy SEAT_MAP_CHANGED tới mọi client và định kỳ nhả ghế hết hạn giữ.
	// NativeStore chỉ giữ hai hàm này (nil thì bỏ qua việc đẩy tin), không giữ con trỏ tới Server.
	deps.Native.Broadcast = srv.Broadcast
	deps.Native.PushUser = srv.PushToUser
	go func() {
		ticker := time.NewTicker(30 * time.Second)
		defer ticker.Stop()
		for {
			select {
			case <-ctx.Done():
				return
			case <-ticker.C:
				if err := deps.Native.ExpireHolds(ctx); err != nil {
					log.Printf("nha ghe het han that bai: %v", err)
				}
			}
		}
	}()
	go deps.Native.RunOutboxWorker(ctx) // xuất vé (HTML + PDF có QR), ghi SMS mô phỏng
	go deps.Native.RunEmailWorker(ctx)  // gửi email vé qua mail_server (email_outbox.go)
	if cfg.MailerAddress == "" {
		log.Println("MAILER_ADDRESS trong: khong gui email ve")
	}

	// Trạng thái chuyến bay (Boarding/Takeoff/Landed) tự đổi theo giờ; chỉ lúc sang Boarding mới báo khách "sắp khởi hành".
	// Chạy một lần ngay khi khởi động rồi mới chờ nhịp, để server vừa bật đã có trạng thái đúng.
	go func() {
		ticker := time.NewTicker(time.Minute)
		defer ticker.Stop()
		for {
			if err := deps.Native.AdvanceFlightStatuses(ctx); err != nil && ctx.Err() == nil {
				log.Printf("cap nhat trang thai chuyen bay that bai: %v", err)
			}
			select {
			case <-ctx.Done():
				return
			case <-ticker.C:
			}
		}
	}()

	// Chặn tại đây cho tới khi ctx bị hủy.
	log.Printf("bridge dang lang nghe tren %s %s (cho netcore ket noi)", cfg.BridgeNetwork, cfg.BridgeAddress)
	if err := srv.ListenAndServe(ctx); err != nil {
		log.Fatal("bridge server stopped: ", err)
	}
	log.Println("da dung server")
}

// openFrameLog tạo writer cho log khung: ghi ra stdout và file, nếu mở file thành công.
// Lỗi tạo hoặc mở file được báo và vẫn fallback sang stdout để log không bị mất hoàn toàn.
//
// Tham số:
//
//	path : đường dẫn file log (BRIDGE_LOG_PATH); trống thì chỉ ghi stdout.
//
// Trả về: writer để ghi và hàm đóng file (gọi bằng defer).
func openFrameLog(path string) (io.Writer, func()) {
	if path == "" {
		return os.Stdout, func() {}
	}
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		log.Printf("khong tao duoc thu muc log: %v", err)
		return os.Stdout, func() {}
	}
	// O_APPEND: ghi tiếp cuối file, giữ log của các lần chạy trước.
	f, err := os.OpenFile(path, os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0o644)
	if err != nil {
		log.Printf("khong mo duoc file log %s: %v", path, err)
		return os.Stdout, func() {}
	}
	return io.MultiWriter(os.Stdout, f), func() { f.Close() }
}
