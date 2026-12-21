# Giao thức bridge: netcore (C) ⇄ server nghiệp vụ (Go)

> Đặc tả **đường nội bộ** giữa `netcore` (tầng mạng bằng C) và `backend` (Go). Đây **không phải** giao thức client ↔ netcore (header 24 byte có CRC/seq/ack ở [KIEN-TRUC-MANG-C-GO.md](KIEN-TRUC-MANG-C-GO.md) mục 3 — sẽ có `PROTOCOL.md` riêng). Đường nội bộ chạy trên máy cục bộ, tin cậy, nên không cần CRC/ack/retry: netcore đã lo các việc đó với client rồi mới chuyển yêu cầu sang đây.

Mã nguồn tương ứng:

| Thành phần | Go | C |
|---|---|---|
| Khung, đọc/ghi, mã loại | [protocol.go](../backend/internal/infra/bridge/protocol.go), [types.go](../backend/internal/infra/bridge/types.go) | [bridge.h](../backend/netcore/include/bridge.h), [bridge.c](../backend/netcore/src/bridge/bridge.c) |
| Server, định tuyến, phiên, push | [server.go](../backend/internal/infra/bridge/server.go), [router.go](../backend/internal/infra/bridge/router.go), [session.go](../backend/internal/infra/bridge/session.go) | — (netcore dùng thư viện `bridge`) |
| Handler nghiệp vụ | [handlers/](../backend/internal/infra/bridge/handlers/) | — |
| Client thử | — | [bridge_cli.c](../backend/netcore/tools/bridge_cli.c) |

## 1. Vai trò

```mermaid
flowchart LR
    CLI["Client<br/>(trình duyệt / console)"] -- "giao thức client<br/>(TCP/WebSocket)" --> NC["netcore (C)<br/>kết nối, đóng gói,<br/>tin cậy, log"]
    NC -- "bridge: khung 24 byte + JSON<br/>(TCP :9100 hoặc Unix socket)" --> GO["Go<br/>handler → usecase → Postgres"]
```

- **netcore là bên chủ động kết nối** tới Go (Go lắng nghe, mặc định `:9100`). `bridge_gateway` hiện mở **một kết nối bridge cho mỗi client** (thread riêng); Go hỗ trợ nhiều kết nối bridge cùng lúc và `Broadcast` gửi tới tất cả.
- netcore gán cho mỗi client một **`conn_id`** (u32, khác 0) và chuyển yêu cầu của client đó thành khung `REQUEST`.
- **Go không biết gì về TCP/WebSocket của client.** Go chỉ thấy `conn_id`. Go tự nhớ `conn_id` nào đã đăng nhập là ai (`Session`), nên khi cần đẩy thông báo cho một người dùng, Go tự tìm các `conn_id` của họ rồi gửi `PUSH` với từng `conn_id`. netcore không cần biết user.

## 2. Khung (frame)

Mỗi thông điệp = **header 24 byte** + **payload** (JSON UTF-8, `length` byte). Số nguyên **big-endian** (byte cao trước).

| Offset | Size | Trường | Ý nghĩa |
|---:|---:|---|---|
| 0 | 2 | `magic` | `0x4C54` ("LT"). Sai magic → bên nhận đóng kết nối |
| 2 | 1 | `version` | `1`. Khác → đóng kết nối |
| 3 | 1 | `kind` | vai trò khung (mục 3) |
| 4 | 2 | `type` | loại thông điệp nghiệp vụ (mục 4) |
| 6 | 2 | `status` | mã kết quả (mục 5); chỉ có nghĩa trong `RESPONSE`, còn lại là 0 |
| 8 | 4 | `conn_id` | kết nối của client phía netcore |
| 12 | 8 | `req_id` | số yêu cầu do netcore sinh; `RESPONSE` trả lại đúng giá trị này |
| 20 | 4 | `length` | số byte payload, tối đa `1 MiB` (1 048 576) |

Ví dụ header của `REQUEST AUTH_LOGIN`, `conn_id=7`, `req_id=0x0102030405060708`, payload 33 byte:

```
4C 54 | 01 | 01 | 01 02 | 00 00 | 00 00 00 07 | 01 02 03 04 05 06 07 08 | 00 00 00 21
magic  ver  kind   type   status      conn_id              req_id               length
```

Chuỗi byte này có trong cả hai bộ test (Go: `TestEncodeDecodeRoundTrip`; C: `make test`) để bảo đảm hai bên hiểu header giống nhau.

**Đọc khung từ luồng TCP** (TCP không giữ ranh giới thông điệp): đọc đủ 24 byte → kiểm tra magic/version/length → đọc đủ `length` byte. Mỗi lần `recv()` có thể trả về ít hơn yêu cầu hoặc nhiều khung dính nhau, nên phải lặp đến khi đủ. Cả hai phía đã được test với dữ liệu đến từng byte một.

## 3. Loại khung (`kind`)

| Giá trị | Tên | Hướng | Mô tả |
|---:|---|---|---|
| 1 | `REQUEST` | C → Go | Yêu cầu nghiệp vụ của một client. Có `type`, `conn_id`, `req_id`, payload JSON |
| 2 | `RESPONSE` | Go → C | Phản hồi cho một `REQUEST`; giữ nguyên `type`, `conn_id`, `req_id`; `status` cho biết kết quả |
| 3 | `PUSH` | Go → C | Tin đẩy chủ động (thông báo trễ chuyến...). `conn_id` = kết nối đích; **`conn_id = 0` = gửi cho mọi kết nối**. Không có `req_id` |
| 4 | `CONN_OPEN` | C → Go | Có client mới. Payload `{"remote":"1.2.3.4:5555","transport":"tcp"\|"ws"}` |
| 5 | `CONN_CLOSE` | C → Go | Client đã ngắt; Go xoá phiên của `conn_id` đó |
| 6 | `PING` | hai chiều | Kiểm tra đường nội bộ còn sống |
| 7 | `PONG` | hai chiều | Trả lời `PING`, giữ nguyên `req_id` và payload |
| 8 | `KICK` | Go → C | Yêu cầu netcore đóng kết nối `conn_id` |

Quy tắc:
- Go chấp nhận `REQUEST` của một `conn_id` chưa từng `CONN_OPEN` (tự tạo phiên) để chịu lỗi tốt hơn, nhưng netcore nên luôn gửi `CONN_OPEN` trước.
- Các `REQUEST` được Go xử lý **song song** (tối đa 64 yêu cầu đồng thời mỗi đường nội bộ) nên **thứ tự phản hồi có thể khác thứ tự yêu cầu** — hãy ghép bằng `req_id`.
- Khung có `kind` lạ bị Go bỏ qua (ghi log), không đóng kết nối.

## 4. Loại thông điệp (`type`)

Nhóm mã theo byte cao: `0x00xx` hệ thống, `0x01xx` xác thực, `0x02xx` chuyến bay, `0x03xx` đặt vé/giữ ghế, `0x04xx` thanh toán, `0x05xx` quản lý vé, `0x06xx` thông báo (push), `0x07xx` admin, `0x08xx` giám sát, `0x09xx` nội bộ Go → C. Hằng số khai báo ở [types.go](../backend/internal/infra/bridge/types.go) (Go) và [protocol.h](../app/src/net/protocol.h) (app); hai file phải khớp nhau.

**Thêm message mới:** (1) thêm hằng + tên ở `types.go`; (2) thêm `#define` ở `app/src/net/protocol.h`; (3) viết handler trong `backend/internal/infra/bridge/handlers/` và `router.Handle(...)`; (4) cập nhật bảng dưới. C gateway chuyển nguyên `type` nên **không cần sửa** netcore.

### 4.1. Message đang dùng

`main.go` luôn khởi tạo `NativeStore`, nên đây là bộ message server thực sự đăng ký. Phiên đăng nhập lưu trong bảng `Sessions` (migration `000005`).

| Mã | Tên | Payload | Kết quả |
|---:|---|---|---|
| `0x0001` | `SYS_HEALTH` | `{}` | `{status, version, cpuPercent, cpuCore}` |
| `0x0101` | `AUTH_REGISTER` | `{first_name,last_name,email,password,phone_number}` | `{user}`; lỗi trùng email `EMAIL_EXISTS` |
| `0x0102` | `AUTH_LOGIN` | `{email,password}` | `{sessionId,user}`; khóa sau 5 lần sai trong 15 phút |
| `0x0103` | `AUTH_LOGOUT` | `{}` | Xóa phiên hiện tại |
| `0x0105` | `AUTH_RESUME` | `{sessionId}` | `{sessionId,user}` |
| `0x0106` | `AUTH_PROFILE` | `{}` | Hồ sơ cá nhân |
| `0x0107` | `AUTH_UPDATE` | Các trường hồ sơ | Hồ sơ đã cập nhật |
| `0x0108` | `AUTH_CHANGE_PASSWORD` | `{oldPassword,newPassword}` | Hủy các phiên khác |
| `0x0201` | `FLIGHT_SEARCH` | `{departureCity,arrivalCity,flightDate,returnDate?,class,adults,children,infants}`; điểm đi/đến là mã IATA | `{data:[{...,durationMinutes,basePrice,totalPrice}]}` |
| `0x0204` | `AIRPORT_LIST` | `{}` | `{data:[{code,city,airport}]}` |
| `0x0205` | `FLIGHT_COMPARE` | `{flightIds:[2–4 ID],class}` | `{data:[{airline,departureTime,arrivalTime,durationMinutes,economyPrice,businessPrice,firstPrice,checkedBaggageKg,changeFee,cancelFee}]}` |
| `0x0301` | `SEAT_MAP_GET` | `{flightId}` | `{flight,rows,columns,fares,seats:[{code,class,status}],holdMinutes}` |
| `0x0302` | `BOOKING_CREATE` | `{flightId,returnFlightId?,class,contact,passengers[]}`; mỗi hành khách có `seatCode` và `returnSeatCode` nếu đặt khứ hồi | Đơn `pending`, ghế hai chiều được giữ 10 phút; một mã vé 13 chữ số cho mỗi hành khách mỗi chiều; trùng ghế → 409 `SEAT_TAKEN:…` |
| `0x0303` | `BOOKING_RELEASE` | `{pnr,email}` | Nhả ghế của đơn chưa thanh toán |
| `0x0401` | `PAYMENT_PAY` | `{pnr,email,method,testCard\|wallet}` | Tóm tắt đơn `confirmed`; idempotent; thẻ bị từ chối → 402 |
| `0x0501` | `BOOKING_LOOKUP` | `{pnr,email}` (không cần đăng nhập) | Tóm tắt đơn; sai cặp PNR/email → 404 `BOOKING_NOT_FOUND` |
| `0x0502` | `BOOKING_HISTORY` | `{}` (cần đăng nhập) | `{data:[tóm tắt đơn]}` |
| `0x0503` | `TICKET_RESEND` | `{pnr,email}` | Đơn `confirmed`: xếp hàng tạo lại HTML/PDF QR, gửi lại email và SMS mô phỏng; `{pnr,status:"queued",emailEnabled}` |
| `0x0504` | `BOOKING_CANCEL` | `{pnr,email,preview?}` | `preview:true`: `{pnr,email,totalAmount,cancelFee,refundAmount}`, chưa hủy; không có `preview`: hủy cả đơn, trả tóm tắt đơn có `refund`; idempotent |
| `0x0601` | `SEAT_MAP_CHANGED` (push) | — | `{event,flightId}` tới mọi client |
| `0x0602` | `FLIGHT_NOTICE` (push) | — | `{notificationId,pnr,flightId,type,title,message,isRead,createdAt}`, chỉ tới các kết nối của khách có đơn liên quan |
| `0x0603` | `NOTIFY_LIST` | `{}` (cần đăng nhập) | `{data:[50 thông báo mới nhất],unread}` |
| `0x0604` | `NOTIFY_MARK_READ` | `{notificationId?}` (cần đăng nhập); bỏ trống = tất cả | `{unread}` |
| `0x0701` | `ADMIN_FLIGHT_DISRUPT` | `{flightNumber,action:"delay"\|"reschedule"\|"cancel",delayMinutes?,newDeparture?,reason?}` (chỉ admin); `newDeparture` dạng `YYYY-MM-DD HH:MM` giờ Việt Nam | `{flightId,flightNumber,status,departureTime,arrivalTime,notified}` |

Chi tiết payload, mã lỗi và cơ chế chống bán trùng ghế: [LUONG-DAT-VE.md](LUONG-DAT-VE.md). Cần áp dụng migration đến `000009_email_outbox`.

`sessionId` là 32 byte ngẫu nhiên mã hóa hex. Hạng ghế: `economy`, `business`, `firstClass`. `flightDate` dùng `YYYY-MM-DD`. Trên giao thức công khai (app ↔ C gateway), frame push dùng kind `5` và trường `type` mang mã push.

### 4.2. `MAIL_SEND` (`0x0901`): Go gọi C

Thông điệp duy nhất đi chiều Go → C dạng yêu cầu. Nó dùng **kết nối riêng** tới `netcore/bin/mail_server` (`MAILER_ADDRESS`), không đi qua gateway và không đăng ký trong router, nên client gọi mã này chỉ nhận 501. Định dạng khung 24 byte giữ nguyên.

| | `REQUEST` (Go → C) | `RESPONSE` (C → Go) |
|---|---|---|
| `req_id` | `EmailOutbox.email_id` | giữ nguyên |
| `status` | 0 | 0 = SMTP server đã nhận; 503 = lỗi tạm thời, Go thử lại; 400 = từ chối hẳn |
| payload | `<email người nhận>\n` + thư MIME hoàn chỉnh, không có dòng `From:` | mô tả lỗi, rỗng nếu thành công |

Payload không phải JSON: thư đã là văn bản MIME, C chỉ cần tách dòng đầu. Thư tối đa 1 MiB như mọi khung.

### 4.3. Message lưu trữ (giai đoạn 3, không còn đăng ký)

Chỉ dùng khi chạy Go **không** có `NativeStore` (hiện không còn cấu hình nào làm vậy). Giữ lại để đối chiếu với `bridge_cli` và test cũ: `AUTH_TOKEN` `0x0104` (đăng nhập lại bằng token PASETO), `FLIGHT_GET` `0x0202`, `FLIGHT_LIST` `0x0203`, `AUTH_REGISTER` không có `phone_number`, `FLIGHT_SEARCH` chỉ có `departureCity/arrivalCity/flightDate`. App GTK4 không gọi các message này.

## 5. Mã kết quả (`status` trong `RESPONSE`)

| Mã | Ý nghĩa | Ví dụ |
|---:|---|---|
| 0 | Thành công | |
| 400 | Dữ liệu yêu cầu sai | JSON hỏng, thiếu trường, ngày sai định dạng, `INVALID_PASSENGER:2:age` |
| 401 | Chưa đăng nhập / sai thông tin / phiên hết hạn | `INVALID_CREDENTIALS`, `INVALID_SESSION`; gọi thông điệp cần đăng nhập khi còn là khách |
| 402 | Thanh toán mô phỏng bị từ chối | `PAYMENT_DECLINED:CARD_DECLINED` |
| 403 | Không đủ quyền | không phải admin |
| 404 | Không tìm thấy | `FLIGHT_NOT_FOUND`, `BOOKING_NOT_FOUND` |
| 409 | Xung đột | `EMAIL_EXISTS`, `SEAT_TAKEN:12A`, `BOOKING_EXPIRED` |
| 500 | Lỗi nội bộ | chi tiết **chỉ ghi vào log server**, client chỉ nhận `internal server error` |
| 501 | Loại thông điệp không biết | |
| 503 | Dịch vụ tạm không dùng được | (dành riêng) |
| 504 | Quá thời gian xử lý | handler chạy quá 15 giây |

Payload của phản hồi lỗi luôn là `{"message":"..."}`.

## 6. Phiên và đăng nhập

- Danh tính gắn theo **`conn_id`**, do Go giữ. Hai tab của cùng một người là hai `conn_id`, cùng `user_id`.
- `AUTH_LOGIN` hoặc `AUTH_RESUME` thành công → từ đó các thông điệp cần đăng nhập trên `conn_id` đó chạy được. `AUTH_LOGOUT` hoặc `CONN_CLOSE` → xoá danh tính của kết nối.
- `sessionId` lưu trong bảng `Sessions` (hạn 30 ngày). Mỗi thông điệp cần đăng nhập, Go kiểm tra lại phiên trong DB; phiên bị xóa (đăng xuất nơi khác, đổi mật khẩu) → `401 INVALID_SESSION`.
- Mất kết nối TCP → app tự nối lại và gửi `AUTH_RESUME` với `sessionId` đã lưu (`ltm-flight/session` trong thư mục cấu hình người dùng), người dùng không phải đăng nhập lại.
- Sai mật khẩu 5 lần trong 15 phút → `ACCOUNT_TEMP_LOCKED` (bảng `LoginAttempts`).

## 7. Đẩy thông báo (PUSH)

Go gọi `server.PushToUser(userID, type, payload)` (đến mọi `conn_id` đang đăng nhập bằng `userID`, trả về số kết nối đã gửi; `0` = đang offline, thông báo vẫn nằm trong bảng `Notifications`) hoặc `server.Broadcast(type, payload)`. netcore nhận `PUSH`, tra `conn_id` rồi gửi tiếp cho client. Cơ chế có test `TestPushToUserAndBroadcast`.

Push nghiệp vụ đang dùng:

- `FLIGHT_NOTICE` (`0x0602`), `PushToUser` khi chuyến của khách bị trễ/đổi giờ/hủy, tự chuyển trạng thái, hoặc khi đơn bị hủy. Thông báo được ghi vào bảng `Notifications` trong cùng transaction rồi mới push. Khách mất mạng không mất tin: khi TCP nối lại và `AUTH_RESUME` xong, app gọi `NOTIFY_LIST`. Chi tiết: [LUONG-DAT-VE.md](LUONG-DAT-VE.md) mục 7.
- `SEAT_MAP_CHANGED` (`0x0601`), `Broadcast` mỗi khi ghế được giữ/nhả/chốt, để màn chọn ghế của mọi app tải lại sơ đồ. App nhận push ở worker thread, chuyển về GTK main thread rồi gọi `app_handle_push()` ([app.c](../app/src/core/app.c)).

## 8. Giới hạn và an toàn

| Hạng mục | Giá trị |
|---|---|
| Payload tối đa | 1 MiB (vượt → đóng đường nội bộ) |
| Yêu cầu xử lý song song | 64 mỗi đường nội bộ; đầy thì Go ngừng đọc, TCP tự dồn áp lực về netcore |
| Thời gian xử lý một yêu cầu | 15 giây (→ 504) |
| Thời gian ghi một khung | 10 giây (quá hạn → đóng đường nội bộ) |
| Panic trong handler | bị chặn, trả 500, server vẫn chạy |
| Log | mỗi khung vào/ra một dòng (`BRIDGE_LOG_PATH`, mặc định `logs/bridge.log`); khi `APP_ENV=development` ghi thêm payload đã **che** `password`, `token`, `sessionId`, số thẻ (`cardNumber`, `testCard`), CCCD/hộ chiếu (`identificationNumber`, `idNumber`, `passportNumber`) |

Ví dụ dòng log:

```
2026-11-10T15:55:21.646Z IN  conn=1 127.0.0.1:0 user=4 REQUEST AUTH_LOGIN req=20 50B payload={"email":"admin@qairlines.vn","password":"****"}
2026-11-10T15:55:21.654Z OUT conn=1 127.0.0.1:0 user=4 RESPONSE AUTH_LOGIN req=20 status=401 48B 8ms
```

## 9. Chạy và kiểm thử

```bash
# 1) Database: nạp schema + dữ liệu mẫu
psql -U postgres -d ltm -f backend/db/full_setup.sql

# 2) Server Go (đọc backend/.env hoặc biến môi trường; xem backend/.env.example)
cd backend && go run ./cmd/server          # lắng nghe BRIDGE_ADDRESS (mặc định :9100)

# 3) Client C thử đường nội bộ (Linux/WSL)
cd backend/netcore && make
./bin/bridge_cli                           # gõ "help"; ví dụ: login john.doe@example.com 123456

# 4) Test
cd backend && go test ./internal/infra/bridge/...     # giao thức, server, handler
cd backend/netcore && make test                       # header C trùng byte với Go
cd backend/netcore && ./tests/e2e_bridge.sh           # đầu cuối: C → Go → Postgres (cần bước 1–3)
```

Các ca đã được kiểm chứng đầu cuối, gồm khung gửi **từng byte một** (`slow`), khung rác (server đóng kết nối), loại thông điệp lạ (501), JSON hỏng (400), đăng ký trùng email (409), đăng nhập sai (401).
