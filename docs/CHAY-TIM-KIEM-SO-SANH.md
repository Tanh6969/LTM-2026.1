# Chạy tìm kiếm và so sánh chuyến bay

Ứng dụng desktop GTK4 gửi gói TCP đến C gateway (`:9000`). C gateway chuyển nguyên thông điệp `FLIGHT_SEARCH` và `FLIGHT_COMPARE` cho Go (`:9100`); Go kiểm tra dữ liệu và đọc PostgreSQL. Không cần đổi giao thức mạng.

## 1. Chuẩn bị cơ sở dữ liệu

Repo đã có `backend/.env`. Trong WSL, lấy chuỗi kết nối từ đó thay vì dùng các chữ `USER`, `PASSWORD`, `DBNAME` trong ví dụ:

```sh
cd backend
export DB_SOURCE="$(sed -n 's/^DB_SOURCE=//p' .env | tr -d '\r')"
psql "$DB_SOURCE" -c 'SELECT current_database(), current_user;'
```

Nếu lệnh kiểm tra báo sai mật khẩu, sửa `DB_SOURCE` trong `.env` theo tài khoản PostgreSQL thật rồi chạy lại. Với DB đã áp dụng migration 000001–000005, chạy đúng một lần:

```sh
cd backend
psql "$DB_SOURCE" -f db/migrations/000006_airports_compare.up.sql
```

Với DB mới, có thể dùng `psql "$DB_SOURCE" -f db/full_setup.sql`. **Lệnh này xoá dữ liệu cũ trong DB đích** rồi tạo dữ liệu mẫu; chỉ dùng với DB mới hoặc DB thử nghiệm. Dữ liệu mẫu có chuyến bay từ ngày mai đến 7 ngày tiếp theo.

Giá trị hành lý và phí trong migration là chính sách mẫu để demo, lưu trong `FlightFares` và có thể sửa trực tiếp trong DB.

## 2. Chạy ba tiến trình

Trong Linux/WSL, terminal 1:

```sh
cd backend
export DB_SOURCE="$(sed -n 's/^DB_SOURCE=//p' .env | tr -d '\r')"
export TOKEN_SYMMETRIC_KEY='12345678901234567890123456789012'
go test ./internal/infra/bridge/handlers
go run ./cmd/server
```

Terminal 2:

```sh
cd backend/netcore
make
./bin/bridge_gateway 9000 127.0.0.1 9100
```

Trong MSYS2 UCRT64 trên Windows, terminal 3:

```sh
cd client/gtk4
meson setup build  # chỉ lần đầu
meson compile -C build
./build/ltm-flight.exe
```

Nếu Windows không nối được cổng 9000 của WSL, đặt `LTM_SERVER_HOST` thành địa chỉ WSL mà Windows truy cập được trước khi mở ứng dụng. Cần cài PostgreSQL, Go, bộ build C trong WSL và GTK4/Json-GLib/Meson trong MSYS2 UCRT64.

Trên màn hình chính, chọn sân bay, ngày, số khách, hạng ghế rồi tìm. Trên trang kết quả có lọc giá, giờ đi, checkbox hãng, sắp xếp và chọn 2–4 chuyến để so sánh. Ngày về là ô tuỳ chọn để kiểm tra điều kiện ngày; luồng đặt vé khứ hồi chưa có trong ứng dụng desktop.
