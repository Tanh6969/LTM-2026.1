# LTM Flight desktop (GTK4 + C)

Ứng dụng desktop C gọi C gateway ở cổng `9000` bằng protocol công khai 32 byte. Mọi dữ liệu (sân bay, chuyến bay, sơ đồ ghế, đơn, thanh toán) lấy từ server thật; client không tự sinh dữ liệu.

Chức năng hiện có: đăng ký/đăng nhập/nối lại phiên, tìm kiếm + lọc + so sánh chuyến, **đặt vé 5 bước** (chuyến bay → hành khách → chọn ghế → thanh toán mô phỏng → hoàn tất), **Vé của tôi** (đơn của tài khoản, gửi lại/tải vé PDF), **Thông báo** (thanh toán thành công, chuyến sắp khởi hành), hồ sơ cá nhân. Luồng đặt vé mô tả ở [docs/LUONG-DAT-VE.md](../docs/LUONG-DAT-VE.md).

## Build trên Windows

1. Cài MSYS2 và mở **UCRT64** (không dùng shell MSYS mặc định).
2. Cài các gói trong UCRT64:

   ```sh
   pacman -Syu
   pacman -S mingw-w64-ucrt-x86_64-toolchain mingw-w64-ucrt-x86_64-gtk4 mingw-w64-ucrt-x86_64-json-glib mingw-w64-ucrt-x86_64-meson mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-pkgconf
   ```

3. Vào thư mục `app` (từ gốc dự án: `cd app`) và build bằng **một trong hai cách**:

   ```sh
   # Cách 1: Meson
   meson setup build          # lần đầu; đã có thư mục build cũ thì dùng: meson setup --reconfigure build
   meson compile -C build
   ./build/ltm-flight.exe

   # Cách 2: Makefile (giống bài tập trên lớp)
   make
   ./ltm-flight.exe
   ```

Máy chạy app cần GTK runtime/DLL tương ứng; file `.exe` đơn lẻ chưa đủ để phát hành. Ảnh, logo và CSS được nhúng vào `.exe` bằng GResource lúc build. Nếu Windows báo không ghi được `ltm-flight.exe`, hãy đóng cửa sổ app đang chạy rồi build lại.

## Cấu hình

Video nền trang chủ nằm ở `assets/video.mp4` (chỉ dùng khi build có GStreamer; không có thì app trình chiếu ảnh). Có thể chỉ định file khác bằng biến `LTM_VIDEO`.

Mặc định kết nối `127.0.0.1:9000`. Đặt `LTM_SERVER_HOST` và `LTM_SERVER_PORT` trước khi chạy nếu server ở máy khác hoặc trong WSL. Server Go cần migration tới `000008_ticket_outbox` (hoặc DB mới nạp `backend/db/full_setup.sql`).

## Cấu trúc mã

Mỗi chức năng là một cặp `.h/.c`, mỗi file có chú thích đầu file giải thích nhiệm vụ.

```text
src/
  main.c                  Lắp ráp: tạo TCP client, cửa sổ, header, các trang
  core/app.h/.c           struct App (trạng thái chung), chuyển trang, thanh trạng thái, lưu phiên, xử lý push
  net/protocol.h          Bảng mã message (khớp backend/internal/infra/bridge/types.go)
  net/net_client.h/.c     Socket Winsock/POSIX, frame 32 byte, CRC32, nối lại phiên
  net/request.h/.c        Worker thread + hàng đợi: GTK không bao giờ chờ socket
  util/json_util.h/.c     Đọc/ghi JSON an toàn
  util/format.h/.c        Định dạng tiền/giờ, dịch mã lỗi server sang tiếng Việt
  ui/widgets.h/.c         Widget dùng chung (nhãn, nút, ô nhập, thẻ...)
  pages/                  [Đức Hiếu] trang chủ + form tìm kiếm, đăng nhập/đăng ký, kết quả tìm
                          kiếm + so sánh, tài khoản, nền video/ảnh; [Tuấn Anh] vé của tôi, thông báo
  booking/                [Tuấn Anh] luồng đặt vé: booking_flow (khung), booking_draft (dữ liệu),
                          step_flight, step_passengers, step_seats, step_payment, step_done, ticket_view
resources/                Ảnh, CSS (style.css), GResource
```

Luồng một request: trang gọi `net_request(app, MSG_..., json, callback)` → worker thread gửi frame và chờ đúng `req_id` → kết quả được đưa về GTK main thread bằng `g_main_context_invoke` → `callback(app, reply)` cập nhật giao diện. Push từ server (`SEAT_MAP_CHANGED`, `FLIGHT_NOTICE`) đi qua `app_handle_push()`.

Client lưu `session_id` vào thư mục cấu hình người dùng (`ltm-flight/session`), tự gửi `AUTH_RESUME` khi mở app và sau khi TCP nối lại. Đăng xuất xóa phiên trong DB và file cục bộ.
