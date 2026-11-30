# Chạy hệ thống

Ba tiến trình, chạy theo thứ tự:

```text
Go server (:9100)  ←  C gateway (:9000)  ←  App GTK4 (Windows)
   WSL/Linux            WSL/Linux             MSYS2 UCRT64
```

App gửi frame TCP 32 byte tới C gateway; gateway chuyển nguyên `type` + payload JSON sang Go; Go kiểm tra dữ liệu và đọc/ghi PostgreSQL. Thêm message mới không cần sửa gateway.

## 1. Cơ sở dữ liệu

### 1.1. Chuỗi kết nối

Go và các lệnh dưới đây đọc `DB_SOURCE` trong `backend/.env`. Mỗi máy một mật khẩu PostgreSQL khác nhau, nên **sửa `DB_SOURCE` cho đúng máy mình** (không commit mật khẩu thật). Trong WSL, kiểm tra:

```sh
cd backend
export DB_SOURCE="$(sed -n 's/^DB_SOURCE=//p' .env | tr -d '\r')"
psql "$DB_SOURCE" -c 'SELECT current_database(), current_user;'
```

Báo `password authentication failed` nghĩa là `DB_SOURCE` sai mật khẩu; sửa `.env` rồi chạy lại.

**Nếu PostgreSQL cài trên Windows** (không phải trong WSL): `localhost` trong WSL là máy WSL, không phải Windows, và firewall Windows thường chặn kết nối từ WSL sang. Hai cách:

1. Chạy Go server ngay trên Windows (PowerShell/Git Bash: `cd backend && go run ./cmd/server`), dùng `psql.exe` của Windows cho các lệnh SQL. C gateway trong WSL khi đó nối tới Go qua IP Windows (`ip route show default | awk '{print $3}'` trong WSL) thay cho `127.0.0.1`: `./bin/bridge_gateway 9000 <IP-Windows> 9100`; nếu bị chặn, mở cổng 9100 trong Windows Firewall.
2. Hoặc bật mạng *mirrored* cho WSL (Windows 11): thêm vào `%UserProfile%\.wslconfig` hai dòng `[wsl2]` và `networkingMode=mirrored`, chạy `wsl --shutdown`; sau đó WSL và Windows dùng chung `localhost`. Lưu ý: nếu trong WSL cũng có PostgreSQL chạy cổng 5432 thì phải tắt một trong hai.

### 1.2. Tạo hoặc nâng cấp schema

**DB mới hoặc DB thử nghiệm** — một lệnh tạo đủ schema mới nhất + dữ liệu mẫu (chuyến bay từ ngày mai đến 7 ngày sau, 3 tài khoản mật khẩu `123456`: `admin@qairlines.vn`, `john.doe@example.com`, `alice@example.com`). **Lệnh này XÓA toàn bộ dữ liệu cũ của DB đích.**

```sh
psql "$DB_SOURCE" -f db/full_setup.sql
```

**DB đang dùng, đã có dữ liệu** — chạy script tự áp các migration còn thiếu (an toàn khi chạy lại nhiều lần):

```sh
./db/apply_migrations.sh
```

| Migration | Nội dung | Ai cần |
|---|---|---|
| `000001`–`000004` | Schema gốc, thiết kế lại cho đặt vé qua socket | DB rất cũ (chạy tay bằng `psql -f`) |
| `000005_native_auth` | Bảng `Sessions`, `LoginAttempts` (đăng nhập, nối lại phiên) | Đăng nhập |
| `000006_airports_compare` | Bảng `Airports`, hạng nhất, hành lý/phí đổi/hủy | Tìm kiếm, so sánh, đặt vé |
| `000007_booking_flow` | Chỉ mục cho bộ nhả ghế hết hạn | Đặt vé |

Dự án không dùng công cụ migrate nên không có bảng ghi lại migration đã chạy; script nhận biết qua bảng/chỉ mục mà mỗi migration tạo ra. **Không** chạy `full_setup.sql` rồi lại chạy migration trên cùng DB. Khi thêm migration mới (`000008_...`), nhớ: (1) thêm dòng `apply` vào `db/apply_migrations.sh`; (2) cập nhật `db/full_setup.sql`; (3) thêm dòng vào bảng trên.

Hành lý, phí đổi/hủy là chính sách mẫu trong bảng `FlightFares`, sửa trực tiếp trong DB được.

## 2. Chạy ba tiến trình

Terminal 1 (WSL) — Go server, cũng chạy bộ nhả ghế hết hạn mỗi 30 giây:

```sh
cd backend
go test ./internal/infra/bridge/...   # tùy chọn: unit test, không cần DB
go run ./cmd/server                   # đọc backend/.env, lắng nghe :9100
```

Terminal 2 (WSL) — C gateway:

```sh
cd backend/netcore
make
./bin/bridge_gateway 9000 127.0.0.1 9100
```

Terminal 3 (MSYS2 UCRT64 trên Windows) — app, chi tiết ở [app/README.md](../app/README.md):

```sh
cd app
meson setup build      # chỉ lần đầu; báo lỗi thư mục build cũ thì: rm -rf build rồi chạy lại
meson compile -C build
./build/ltm-flight.exe
```

Hoặc bấm đúp `run-desktop.bat` ở thư mục gốc (sau khi đã build). Nếu Windows không nối được cổng 9000 của WSL, đặt `LTM_SERVER_HOST` thành địa chỉ IP của WSL (`wsl hostname -I`) trước khi mở app.

## 3. Kiểm tra nhanh

1. Thanh dưới cùng của app → **Kiểm tra kết nối** → "Đã kết nối server".
2. Trang chủ: chọn Hà Nội → TP. Hồ Chí Minh, ngày mai → **Tìm chuyến**: có 6 chuyến của 4 hãng; tích 2–4 chuyến để **So sánh**.
3. **Chọn chuyến** → nhập hành khách → chọn ghế → **Giữ ghế & thanh toán** → chọn thẻ `•••• 4242` → **Thanh toán** → nhận mã đặt chỗ. Kịch bản lỗi và tranh ghế: [LUONG-DAT-VE.md](LUONG-DAT-VE.md) mục 5.
4. Đăng nhập `john.doe@example.com` / `123456` → **Vé của tôi**: thấy đơn mẫu `AB12CD` và các đơn vừa đặt.

Ngày về ở form tìm kiếm chỉ để kiểm tra điều kiện ngày; app chưa có luồng đặt vé khứ hồi.

## 4. Đổi đường dẫn/thư mục thì sửa gì

| Thay đổi | Phải sửa |
|---|---|
| Đổi tên/chuyển thư mục `app/` | `run-desktop.bat`, `README.md` gốc, `app/README.md`, các link `../app/` trong `docs/`; xóa `app/build` rồi `meson setup` lại (Meson lưu đường dẫn tuyệt đối) |
| Thêm/xóa file `.c` trong app | Danh sách `sources` trong `app/meson.build` **và** `SRCS` trong `app/Makefile` |
| Thêm ảnh/CSS vào app | `app/resources/` + khai báo trong `app/resources/ltm.gresource.xml` |
| Chuyển video nền | `app/assets/video.mp4`; đường dẫn tìm kiếm ở `video_find_path()` trong `app/src/pages/hero_media.c` và `LTM_VIDEO` trong `run-desktop.bat` |
| Đổi cổng | Go: `BRIDGE_ADDRESS` trong `backend/.env`; gateway: tham số dòng lệnh; app: `LTM_SERVER_PORT` |
| Thêm message | Xem [BRIDGE-PROTOCOL.md](BRIDGE-PROTOCOL.md) mục 4 |
| Thêm migration | Mục 1.2 ở trên |

Thư mục `web/` (React cũ) không được app hay backend dùng; đổi/xóa không ảnh hưởng khi chạy.
