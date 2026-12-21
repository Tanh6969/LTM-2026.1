# Chạy hệ thống

Ba tiến trình, chạy theo thứ tự (thêm `mail_server` nếu muốn gửi vé qua email, xem mục 2.1):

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
| `000008_ticket_outbox` | Mã vé 13 chữ số, TicketOutbox và SmsOutbox | Vé điện tử |
| `000009_email_outbox` | Bảng `EmailOutbox` (hàng đợi gửi email) | Vé điện tử, hủy đơn (bắt buộc kể cả khi không bật email) |

Dự án không dùng công cụ migrate nên không có bảng ghi lại migration đã chạy; script nhận biết qua bảng/chỉ mục mà mỗi migration tạo ra. **Không** chạy `full_setup.sql` rồi lại chạy migration trên cùng DB. Khi thêm migration mới (`000008_...`), nhớ: (1) thêm dòng `apply` vào `db/apply_migrations.sh`; (2) cập nhật `db/full_setup.sql`; (3) thêm dòng vào bảng trên.

Hành lý, phí đổi/hủy là chính sách mẫu trong bảng `FlightFares`, sửa trực tiếp trong DB được.

### 1.3. Lịch bay dày đến cuối năm (dữ liệu demo)

`full_setup.sql` chỉ sinh 7 ngày tính từ lúc chạy, nên sau một tuần tìm kiếm sẽ không còn chuyến nào. Chạy thêm script sau (sau `full_setup.sql` hoặc `apply_migrations.sh`; không xóa dữ liệu cũ, chạy lại được):

```sh
psql "$DB_SOURCE" -v ON_ERROR_STOP=1 -f db/seed_flights_cuoi_nam.sql
```

Kết quả: 20 chuyến mỗi ngày (khoảng 300 chuyến) trên 6 sân bay, 4 hãng, tuyến nào cũng có chiều về để thử khứ hồi, từ hôm nay đến hết 31/12/2026. Chạy mất khoảng 15 giây. Mỗi chuyến chưa bay được đặt sẵn khoảng 25–93% ghế: đông hơn vào cuối tuần, dịp Giáng sinh/cuối năm và giờ cao điểm; khoảng 1/20 số chuyến gần kín (96%). Ghế đã đặt được gom theo hàng thành các đơn 1–3 khách đã thanh toán. Đơn seed là khách vãng lai, không gắn vào tài khoản mẫu và không gửi email vé. Muốn sinh lịch xa hơn thì đổi ngày cuối trong bảng `_seed_range` ở đầu script.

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

### 2.1. Gửi vé qua email (tùy chọn)

Sau khi thanh toán, Go dựng thư (HTML + PDF có QR đính kèm) rồi chuyển cho `mail_server` (C), chương trình này nói chuyện SMTP qua socket:

```text
Go server  ──MAIL_SEND, 127.0.0.1:9200──>  mail_server (C)  ──SMTP + TLS──>  smtp.gmail.com:587
```

Chuẩn bị một lần:

1. Trong WSL: `sudo apt install libssl-dev`, rồi `cd backend/netcore && make`.
2. Chạy `./db/apply_migrations.sh` (cần `000009_email_outbox`).
3. Trong `backend/.env` thêm `MAILER_ADDRESS=127.0.0.1:9200`. Để trống thì hệ thống chạy như cũ, không gửi email.
4. `cp mail.env.example mail.env` trong `backend/netcore`, rồi chọn một trong hai cách dưới. `mail.env` chứa mật khẩu, đã nằm trong `.gitignore`.

**Cách 1: thử trên máy, không cần Gmail.** `tools/smtp_debug.py` là SMTP server giả, lưu mỗi thư thành một file `.eml` trong `mails/`:

```sh
# mail.env:  SMTP_HOST=127.0.0.1  SMTP_PORT=1025  SMTP_TLS=none  SMTP_FROM=demo@qairline.local  (xóa SMTP_USER)
python3 tools/smtp_debug.py        # một terminal
./bin/mail_server                  # terminal khác
```

**Cách 2: gửi thật qua Gmail.** Bật xác minh 2 bước, tạo *mật khẩu ứng dụng* tại <https://myaccount.google.com/apppasswords>, điền `SMTP_USER` (địa chỉ Gmail) và `SMTP_PASS` (16 ký tự, viết liền, bỏ dấu cách) vào `mail.env`, rồi chạy `./bin/mail_server`. Mật khẩu Gmail thường sẽ bị từ chối.

Chạy `mail_server` cùng máy với Go server, hoặc trong WSL khi Go chạy trên Windows (WSL2 tự chuyển tiếp `localhost`). Nó chỉ lắng nghe trên `127.0.0.1` vì ai nối được vào cổng này đều gửi thư được bằng tài khoản của mình.

Kiểm tra và xử lý lỗi:

```sh
psql "$DB_SOURCE" -c 'SELECT email_id,status,attempts,last_error,sent_at FROM EmailOutbox ORDER BY email_id DESC LIMIT 5;'
```

| `status` | Ý nghĩa |
|---|---|
| `pending` | Đang chờ. `mail_server` chưa chạy thì thư nằm chờ, không mất lượt; lỗi mạng, 4xx hoặc sai mật khẩu thì thử lại sau 1, 4, 9, 16 phút |
| `sent` | SMTP server đã nhận thư (thư vẫn có thể vào mục Spam) |
| `failed` | Bị từ chối hẳn (5xx), đã thử đủ 5 lần, hoặc đơn bị hủy trước khi gửi |
| `skipped` | Vé xuất lúc `MAILER_ADDRESS` để trống; bật email sau đó cũng không gửi bù |

Sửa cấu hình xong, muốn gửi lại thì bấm **Vé của tôi → Gửi lại vé**. Trường hợp hiếm là server chết đúng lúc thư vừa đi mà chưa kịp ghi kết quả: thư sẽ được gửi lần hai với cùng `Message-ID`.

Test: `make test-mail` (trong `backend/netcore`) chạy `mail_server` với SMTP server giả: TLS, chứng chỉ giả, mã 4xx/5xx, chèn lệnh.

## 3. Kiểm tra nhanh

1. Thanh dưới cùng của app → **Kiểm tra kết nối** → "Đã kết nối server".
2. Trang chủ: chọn Hà Nội → TP. Hồ Chí Minh, ngày mai → **Tìm chuyến**: có 6 chuyến của 4 hãng; tích 2–4 chuyến để **So sánh**.
3. **Chọn chuyến** → nhập hành khách → chọn ghế → **Giữ ghế & thanh toán** → chọn thẻ `•••• 4242` → **Thanh toán** → nhận mã đặt chỗ. Kịch bản lỗi và tranh ghế: [LUONG-DAT-VE.md](LUONG-DAT-VE.md) mục 5.
4. Đăng nhập `john.doe@example.com` / `123456` → **Vé của tôi**: thấy đơn mẫu `AB23CD` và các đơn vừa đặt.

5. **Vé của tôi** (hoặc tab **Quản lý đặt vé** ở trang chủ): tra cứu đơn bằng mã đặt chỗ + email, kể cả khi chưa đăng nhập; đơn đã thanh toán có nút **Hủy đơn**.
6. Đăng nhập `admin@qairlines.vn` / `123456` → **Thông báo** → báo trễ/đổi giờ/hủy một chuyến; app của khách có vé chuyến đó hiện thông báo ngay. Kịch bản đầy đủ: [LUONG-DAT-VE.md](LUONG-DAT-VE.md) mục 7.

Đặt khứ hồi: bấm **Khứ hồi** ở form tìm kiếm, xem [LUONG-DAT-VE.md](LUONG-DAT-VE.md) mục 1.

### Vé điện tử và thông báo nội bộ

Sau khi cập nhật code, chạy `./db/apply_migrations.sh` trên database hiện có **trước khi khởi động server**. Migration đổi cả mã vé cũ sang 13 chữ số; không chạy lại `full_setup.sql` trên DB cần giữ dữ liệu. Mỗi hãng có `ticket_prefix` 3 chữ số (có thể cấu hình trong bảng `Airlines`); 10 số sau lấy từ `ticket_number_seq`.

`BOOKING_CREATE` hỗ trợ chiều về tùy chọn: thêm `returnFlightId` và `returnSeatCode` cho từng hành khách không phải em bé. Server kiểm tra chiều về đi ngược tuyến, khởi hành sau chiều đi, giữ ghế cả hai chuyến và tạo một mã vé cho mỗi hành khách mỗi chiều.

Sau `PAYMENT_PAY` thành công, worker Go tạo HTML (cột `TicketOutbox.html_content`) và PDF có QR cho từng mã vé (cột `pdf_path`, mặc định thư mục `backend/tickets/`). Vé được gửi tới email liên hệ nếu đã bật ở mục 2.1. Worker cũng ghi SMS mô phỏng vào log và `SmsOutbox`. Nếu tạo vé hoặc ghi SMS lỗi, mỗi tác vụ thử lại sau 5 giây, tối đa 3 lần rồi thành `failed`.

`TICKET_RESEND` với `{pnr,email}` chỉ cho đơn `confirmed`, tạo tác vụ TicketOutbox và SmsOutbox mới từ các mã vé đã có; không thanh toán hoặc cấp mã lại. Mỗi đơn được gửi lại tối đa một lần mỗi phút. Trong app, vào **Vé của tôi → Gửi lại vé**; khách chưa đăng nhập tra cứu đơn bằng PNR và email trước, nút nằm dưới thẻ đơn. Có thể đặt `TICKET_OUTPUT_DIR` trước khi chạy Go server để đổi thư mục PDF; đặt `SMS_DEMO_FAIL=1` để thử nhánh SMS lỗi. Nút **Tải vé (PDF)** hiện có trên app vẫn xuất ảnh của giao diện; PDF có QR do server tạo được xem qua `TicketOutbox.pdf_path`.

```sh
psql "$DB_SOURCE" -c 'SELECT outbox_id,status,attempts,pdf_path FROM TicketOutbox ORDER BY outbox_id DESC LIMIT 5;'
psql "$DB_SOURCE" -c 'SELECT sms_id,status,attempts,message FROM SmsOutbox ORDER BY sms_id DESC LIMIT 5;'
```

## 4. Đổi đường dẫn/thư mục thì sửa gì

| Thay đổi | Phải sửa |
|---|---|
| Đổi tên/chuyển thư mục `app/` | `run-desktop.bat`, `README.md` gốc, `app/README.md`, các link `../app/` trong `docs/`; xóa `app/build` rồi `meson setup` lại (Meson lưu đường dẫn tuyệt đối) |
| Thêm/xóa file `.c` trong app | Danh sách `sources` trong `app/meson.build` **và** `SRCS` trong `app/Makefile` |
| Thêm ảnh/CSS vào app | `app/resources/` + khai báo trong `app/resources/ltm.gresource.xml` |
| Chuyển video nền | `app/assets/video.mp4`; đường dẫn tìm kiếm ở `video_find_path()` trong `app/src/pages/hero_media.c` và `LTM_VIDEO` trong `run-desktop.bat` |
| Đổi cổng | Go: `BRIDGE_ADDRESS` trong `backend/.env`; mail_server: tham số dòng lệnh và `MAILER_ADDRESS`; gateway: tham số dòng lệnh; app: `LTM_SERVER_PORT` |
| Thêm message | Xem [BRIDGE-PROTOCOL.md](BRIDGE-PROTOCOL.md) mục 4 |
| Thêm migration | Mục 1.2 ở trên |

Thư mục `web/` (React cũ) không được app hay backend dùng; đổi/xóa không ảnh hưởng khi chạy.
