# Học code tầng giao vận: ai đọc file nào

Chỉ gồm **tầng giao vận phía backend**: C `netcore` (gateway, khung tin, log, SMTP) và gói Go `internal/infra/bridge` (nhận khung, phiên, push). Không gồm nghiệp vụ trong `handlers/` (SQL, tính giá, khóa ghế...). Phía client chỉ lấy phần mạng của app GTK (thư mục `app/src/net`), xem mục 4.

Chức năng lấy theo bảng thông tin nhóm 7 (xem [README](../README.md)). Bỏ qua mục 7, 8, 9 (admin, nhóm không làm) và mục 16 (giao diện).

Đường đi của một yêu cầu, cần nắm trước khi đọc:

```text
app ──TCP :9000, khung 32 byte + CRC──> bridge_gateway (C) ──TCP :9100, khung 24 byte──> Go bridge server ──> handlers
                                        1 luồng / client                                  1 goroutine / yêu cầu
```

## 1. Cả hai cùng học (mục 1: Kết nối client–server bằng socket)

Đọc theo thứ tự. Mục 1 được chấm chung nên cả hai phải giải thích được toàn bộ đường đi ở trên.

| # | File | Học gì |
|---|---|---|
| 1 | [echo_transport.h](../backend/netcore/include/echo_transport.h), [echo_transport.c](../backend/netcore/src/protocol/echo_transport.c) | Khung 32 byte client ⇄ gateway: vì sao phải đóng khung trên TCP, big-endian, CRC-32 (`echo_crc32`), đọc đủ byte (`recv_exact`, `send_all`), các mã `ECHO_RECV_*` |
| 2 | [bridge.h](../backend/netcore/include/bridge.h), [bridge.c](../backend/netcore/src/bridge/bridge.c) | Khung 24 byte gateway ⇄ Go: `kind`, `conn_id`, `req_id`; `bridge_connect`, `bridge_send_frame`, `bridge_recv_frame` |
| 3 | [bridge_gateway.c](../backend/netcore/src/transport/bridge_gateway.c) | Server đồng thời: `main` (socket, bind, listen, accept, `pthread_create`), `serve_client` (`select` trên 2 socket, đổi khung 32 ⇄ 24 byte, `pending_id`, lý do ngắt kết nối) |
| 4 | [protocol.go](../backend/internal/infra/bridge/protocol.go) | Phía Go của khung 24 byte: `ReadFrame` (`io.ReadFull`), `EncodeFrame`, giới hạn `MaxPayload` |
| 5 | [server.go](../backend/internal/infra/bridge/server.go) | `Serve` (vòng accept), `bridgeConn.serve`, `dispatch` (theo `kind`), `handleRequest`, `send` (khóa ghi) |
| 6 | [types.go](../backend/internal/infra/bridge/types.go), [BRIDGE-PROTOCOL.md](BRIDGE-PROTOCOL.md) | Bảng mã thông điệp `0x01xx`–`0x09xx` và mã trạng thái 400/401/409/503... |
| 7 | [CO-CHE-MANG.md](CO-CHE-MANG.md) | Tóm tắt cơ chế mạng đang chạy, đối chiếu bài giảng |

Công cụ để tự chạy thử: [echo_server.c](../backend/netcore/src/transport/echo_server.c) + [echo_client.c](../backend/netcore/tools/echo_client.c) (tầng khung chạy riêng, không cần Go), [bridge_cli.c](../backend/netcore/tools/bridge_cli.c) (gọi thẳng Go qua cổng 9100), [test_bridge.c](../backend/netcore/tests/test_bridge.c), [protocol_test.go](../backend/internal/infra/bridge/protocol_test.go). Cách chạy: [README-CHUC-NANG-1.md](../backend/netcore/README-CHUC-NANG-1.md).

## 2. Nguyễn Tuấn Anh (20235650)

| Chức năng | File | Phần cần đọc |
|---|---|---|
| **10. Ghi log message** | [log.h](../backend/netcore/include/log.h), [log.c](../backend/netcore/src/log/log.c) | `log_write` (mutex vì nhiều luồng cùng ghi), xoay file `rotate_locked`, `log_init_from_env` |
| | [bridge_gateway.c](../backend/netcore/src/transport/bridge_gateway.c) | Các dòng `log_write`: CONNECT, IN/OUT/PUSH, DISCONNECT kèm `reason`, đo thời gian `now_ms`; vì sao không ghi payload |
| | [logger.go](../backend/internal/infra/bridge/logger.go) | `TextLogger.LogFrame`, che dữ liệu nhạy cảm `MaskJSON` / `maskValue` |
| | [server.go](../backend/internal/infra/bridge/server.go) | `logOut`, `sysLog`, phần ghi log trong `handleRequest` |
| **11. Chọn ghế** | [server.go](../backend/internal/infra/bridge/server.go) | `Broadcast`: đẩy `SEAT_MAP_CHANGED` với `conn_id = 0` tới mọi kết nối |
| | [bridge_gateway.c](../backend/netcore/src/transport/bridge_gateway.c) | Nhánh `BRIDGE_PUSH` trong `serve_client`: đổi thành khung `ECHO_TYPE_PUSH` gửi client |
| **12. Đặt vé và thanh toán** | [echo_transport.h](../backend/netcore/include/echo_transport.h) | `req_id`, cờ `ECHO_FLAG_RETRANS`: gửi lại vẫn giữ `req_id` |
| | [bridge_gateway.c](../backend/netcore/src/transport/bridge_gateway.c) | `pending_id`: mỗi client chỉ một yêu cầu đang chờ; trả phản hồi đúng `seq` |
| | [echo_server.c](../backend/netcore/src/transport/echo_server.c) | Bảng chống xử lý trùng theo `req_id` (cache vòng + mutex). Mẫu này **chưa** đưa vào gateway; thanh toán chống trùng ở Go bằng PNR |
| | [lossy_proxy.c](../backend/netcore/tools/lossy_proxy.c) | Giả lập mất trả lời, hỏng byte (CRC bắt lỗi), trễ: dùng để demo |
| | [server.go](../backend/internal/infra/bridge/server.go) | `RequestTimeout` (15 s → 504), `MaxInFlight` (giới hạn yêu cầu song song, tự dồn áp lực về TCP) |
| **14. Quản lý vé** | [server.go](../backend/internal/infra/bridge/server.go), [router.go](../backend/internal/infra/bridge/router.go) | Xem lịch sử/gửi lại vé đi qua đường yêu cầu–phản hồi chung; `StatusOf` đổi lỗi thành mã 404/409 |
| **15. Nhận thông báo** | [server.go](../backend/internal/infra/bridge/server.go) | `PushToUser`: tìm mọi kết nối của một user (nhiều thiết bị), kiểm tra phiên còn hạn rồi đẩy `FLIGHT_NOTICE` |
| | [session.go](../backend/internal/infra/bridge/session.go) | `Session.Push`, `Session.Kick` |
| | [bridge_gateway.c](../backend/netcore/src/transport/bridge_gateway.c) | Nhánh `BRIDGE_PUSH`; PING → PONG do gateway tự trả |

Phần đọc thêm cho mục 1 (Tuấn Anh chủ trì server): toàn bộ `serve_client` và `main` trong [bridge_gateway.c](../backend/netcore/src/transport/bridge_gateway.c), `send_client_error`, `client_recv_reason`.

**Chưa có trong code** (bị hỏi thì trả lời là chưa làm): push đáng tin có `ack`/phát lại (hiện khách offline xem lại qua `NOTIFY_LIST`), chống trùng `req_id` ngay ở gateway, file log xoay theo ngày.

## 3. Nguyễn Đức Hiếu (20235712)

| Chức năng | File | Phần cần đọc |
|---|---|---|
| **2. Đăng nhập** | [session.go](../backend/internal/infra/bridge/session.go) | Danh tính gắn theo `conn_id`: `SetIdentity`, `Identity`, `IsAuthenticated`, `IsAdmin` |
| | [server.go](../backend/internal/infra/bridge/server.go) | `dispatch` nhánh `KindConnOpen` / `KindConnClose` (`openSession`, `closeSession`); trong `handleRequest`: chặn `0x07xx`/`0x08xx` khi không phải admin, chặn khi chưa đăng nhập, `ValidateSession` |
| | [router.go](../backend/internal/infra/bridge/router.go) | `AuthLevel` (`AuthNone`, `AuthUser`, `AuthAdmin`), `Handle`, `ValidateSession` |
| | [bridge_gateway.c](../backend/netcore/src/transport/bridge_gateway.c) | Gửi `CONN_OPEN` kèm IP client, `CONN_CLOSE` khi ngắt, nhánh `BRIDGE_KICK` (Go yêu cầu đóng một kết nối; hiện Go chưa gọi `Kick`, đổi mật khẩu chỉ xóa phiên trong DB và `ValidateSession` từ chối ở yêu cầu sau) |
| | | Mất kết nối = kết nối mới = `conn_id` mới, nên phải gửi `AUTH_RESUME` để Go gắn lại danh tính |
| **3. Đăng ký** | [router.go](../backend/internal/infra/bridge/router.go) | `Error`, `NewError`, `StatusOf`: lỗi nghiệp vụ → mã 400 / 409 `EMAIL_EXISTS` trong khung phản hồi |
| | [server.go](../backend/internal/infra/bridge/server.go) | `failFrame`, `callHandler` (panic → 500, không sập server), chi tiết lỗi chỉ ghi log |
| **4–6. Tìm kiếm, lọc, so sánh** | [server.go](../backend/internal/infra/bridge/server.go) | Đường yêu cầu–phản hồi: `dispatch` → `handleRequest` → `marshalResult` → `send`; `MaxInFlight` khi nhiều người cùng tìm; `RequestTimeout` |
| | [protocol.go](../backend/internal/infra/bridge/protocol.go), [echo_transport.h](../backend/netcore/include/echo_transport.h) | Giới hạn payload 1 MiB ở cả hai khung (kết quả tìm kiếm lớn) |
| | [types.go](../backend/internal/infra/bridge/types.go) | Mã `FLIGHT_SEARCH`, `AIRPORT_LIST`, `FLIGHT_COMPARE`; lọc sai trả 400 |
| **13. Gửi vé qua mail** | [smtp.h](../backend/netcore/include/smtp.h) | Đọc trước: trình tự EHLO, STARTTLS, AUTH, MAIL FROM, RCPT TO, DATA, QUIT; ý nghĩa mã 2xx/4xx/5xx |
| | [smtp.c](../backend/netcore/src/smtp/smtp.c) | `read_line` (TCP là dòng byte), `read_reply` (trả lời nhiều dòng), `send_body` (dot stuffing), `start_tls` (kiểm tra chứng chỉ, tên miền), `login` (AUTH PLAIN), `smtp_address_ok` (chặn chèn lệnh) |
| | [mail_server.c](../backend/netcore/src/smtp/mail_server.c) | Server nhận `MAIL_SEND` từ Go trên `127.0.0.1:9200`, gọi `smtp_send`, trả 0 / 503 / 400 |
| | [email_outbox.go](../backend/internal/infra/bridge/handlers/email_outbox.go) | Chỉ phần mạng: `sendMail` (Go làm client, deadline), `ProcessEmailOutbox` (kết nối trước khi nhận việc, thử lại). Phần dựng MIME là nghiệp vụ |
| | [smtp_debug.py](../backend/netcore/tools/smtp_debug.py), [test_mail_server.py](../backend/netcore/tests/test_mail_server.py) | SMTP server giả để demo; các kịch bản lỗi: chứng chỉ giả, 4xx/5xx, chèn lệnh |
| | [BRIDGE-PROTOCOL.md](BRIDGE-PROTOCOL.md) mục 4.2, [CHAY-HE-THONG.md](CHAY-HE-THONG.md) mục 2.1 | Khung `MAIL_SEND` và cách chạy |

Phần đọc thêm cho mục 1: [bridge.c](../backend/netcore/src/bridge/bridge.c) (`bridge_connect`, `bridge_wait_readable`), [server_test.go](../backend/internal/infra/bridge/server_test.go), [e2e_bridge.sh](../backend/netcore/tests/e2e_bridge.sh).

**Lưu ý khi bảo vệ:** đăng nhập sai 5 lần bị khóa, băm bcrypt, cache tìm kiếm 30 s đều là nghiệp vụ trong `handlers/`, không phải tầng giao vận. Nếu được hỏi thì chỉ ra chúng nằm ở `handlers/native_store.go` (đăng nhập, khóa 5 lần sai, bcrypt) và `handlers/native_flight.go` (cache tìm kiếm), rồi quay về phần mạng ở trên.

## 4. Phía client (app GTK, chỉ phần mạng)

Client thật không phải chương trình dòng lệnh như bài tập mà nằm trong app: [net_client.c](../app/src/net/net_client.c) giữ vai trò `client.c`. App chạy trên Windows nên client tự cài lại khung 32 byte bằng Winsock, không dùng [echo_transport.c](../backend/netcore/src/protocol/echo_transport.c). Đặt hai file cạnh nhau sẽ thấy cùng một định dạng khung. Các trang giao diện (`pages/`, `booking/`) thuộc mục 16, chỉ cần biết tên hàm nhận dữ liệu.

### 4.1. Cả hai cùng học (mục 1)

| # | File | Học gì |
|---|---|---|
| 1 | [protocol.h](../app/src/net/protocol.h) | Mã thông điệp phía client, phải khớp [types.go](../backend/internal/infra/bridge/types.go). `PUSH_*` là tin server đẩy về. `LOCAL_SESSION_RESUMED` (0xFFFF) chỉ dùng trong app, không đi trên mạng |
| 2 | [net_client.h](../app/src/net/net_client.h), [net_client.c](../app/src/net/net_client.c) | `net_client_new` (`WSAStartup` 2.2, kết nối lười: chưa nối khi tạo). `connect_client` (`getaddrinfo`, thử lần lượt từng địa chỉ IPv4/IPv6, `SO_RCVTIMEO`/`SO_SNDTIMEO` 5 s, `connect`). `write_all`/`read_all` (lặp tới khi đủ byte). `send_frame` (đóng khung big-endian, CRC tính khi ô crc còn bằng 0). `read_frame` (kiểm magic, version, độ dài **trước** `malloc`, rồi kiểm CRC). `wait_response` (chờ đúng `req_id`, bỏ phản hồi đến muộn). `net_client_request` |
| 3 | [request.c](../app/src/net/request.c) | Vì sao cần worker thread: socket chặn tới 5 s, GTK chỉ cho main thread sửa widget. `net_request` xếp việc vào `GAsyncQueue`, `worker_main` gửi, `g_main_context_invoke` trả kết quả về main thread. Chỉ một worker vì gateway chỉ nhận một yêu cầu đang chờ mỗi kết nối (`pending_id`) |
| 4 | [main.c](../app/src/main.c) | Đọc `LTM_SERVER_HOST`, `LTM_SERVER_PORT` (mặc định 127.0.0.1:9000), gọi `net_client_new` |

### 4.2. Tuấn Anh

| Chức năng | File | Phần cần đọc |
|---|---|---|
| **11. Chọn ghế** | [net_client.c](../app/src/net/net_client.c) | Nhánh `KIND_PUSH` trong `wait_response`: tin đẩy đến giữa lúc chờ phản hồi không được làm mất |
| | [request.c](../app/src/net/request.c) | `on_push` chạy trên worker thread, chỉ sao chép rồi chuyển qua `deliver_push` sang main thread |
| | [app.c](../app/src/core/app.c) | `app_handle_push` nhánh `PUSH_SEAT_MAP_CHANGED` gọi `booking_on_seat_map_changed` để màn chọn ghế tải lại |
| **12. Đặt vé và thanh toán** | [net_client.c](../app/src/net/net_client.c) | `next_id` (mỗi yêu cầu một `req_id` mới), `seq`. Nhãn `network_error` trong `net_client_request`: lỗi mạng thì đóng socket và báo lỗi, **không** tự gửi lại, vì gửi lại thanh toán có thể bị xử lý hai lần. Lần gửi sau tự nối lại |
| **14. Quản lý vé** | [net_client.c](../app/src/net/net_client.c) | Xem lịch sử, gửi lại vé đều qua `net_client_request`. `NetReply.status` mang mã 404/409 của server |
| **15. Nhận thông báo** | [net_client.c](../app/src/net/net_client.c) | `net_client_poll`: `select` với timeout 0 nên không chặn, đọc PUSH đang chờ, trả PONG nếu nhận PING, mất kết nối thì `disconnect_client` |
| | [request.c](../app/src/net/request.c) | `worker_main` gọi `net_client_poll` mỗi 100 ms khi hàng đợi rảnh |
| | [app.c](../app/src/core/app.c) | Nhánh `PUSH_FLIGHT_NOTICE` gọi `notify_on_push`. Nhánh `LOCAL_SESSION_RESUMED` gọi `notify_refresh` để tải thông báo bị lỡ lúc mất mạng |

**Chưa có trong code:** app không tự gửi lại yêu cầu và không dùng cờ `ECHO_FLAG_RETRANS` (chỉ [echo_client.c](../backend/netcore/tools/echo_client.c) có). App không ghi log ra file. Gateway không chủ động gửi PING cho app, nên nhánh trả PONG trong app hiện chưa được dùng.

### 4.3. Hiếu

| Chức năng | File | Phần cần đọc |
|---|---|---|
| **2. Đăng nhập** | [net_client.c](../app/src/net/net_client.c) | Server gắn danh tính theo kết nối, nên kết nối mới phải gửi `AUTH_RESUME`: `net_client_set_session`, cờ `must_resume`, `disconnect_client` bật lại cờ. "Bước 1" trong `net_client_request` gửi `AUTH_RESUME` trước yêu cầu thật; bị 401 thì quên phiên. `net_client_poll` tự nối lại tối đa 5 s một lần khi đang đăng nhập. `session_mu`: vì sao cần mutex (main thread đăng nhập/đăng xuất, worker thread đọc) |
| | [app.c](../app/src/core/app.c) | `app_save_session`, `app_load_session`: lưu `sessionId` ra file để mở lại app vẫn còn đăng nhập |
| | [request.c](../app/src/net/request.c) | `deliver_result`: nhận 401 ở yêu cầu cần đăng nhập thì đăng xuất cục bộ |
| **3. Đăng ký** | [net_client.h](../app/src/net/net_client.h) | `NetReply`: `error` là lỗi mạng (không nối được, khung hỏng), `status` là lỗi server trả về (vd 409 `EMAIL_EXISTS`). Phải phân biệt hai loại khi bị hỏi |
| **4–6. Tìm kiếm, lọc, so sánh** | [net_client.c](../app/src/net/net_client.c) | `MAX_PAYLOAD` 1 MiB khớp gateway, kiểm trước `malloc` trong `read_frame`. Timeout nhận 5 s (`SO_RCVTIMEO`) ngắn hơn `RequestTimeout` 15 s của Go: yêu cầu chậm hơn 5 s thì app báo lỗi trước |
| **13. Gửi vé qua mail** | [tickets_page.c](../app/src/pages/tickets_page.c) | App không nói chuyện với mail server. Nó chỉ gửi `TICKET_RESEND` qua đường chung, `on_resend_reply` đọc `emailEnabled`. Phần mạng của mail nằm hết ở server (mục 3) |

## 5. Gợi ý cách học

1. Chạy `make` trong `backend/netcore`, rồi thử `echo_server` + `echo_client` qua `lossy_proxy` để thấy CRC bắt lỗi và gửi lại.
2. Chạy đủ hệ thống, mở `backend/netcore/logs/gateway.log` và `backend/logs/bridge.log`, bấm một thao tác trong app rồi lần theo một `req_id` qua cả hai file.
3. Người này giải thích phần của mình cho người kia; bảo vệ sẽ hỏi chéo.
