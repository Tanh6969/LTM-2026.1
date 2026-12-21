# Học code tầng giao vận: ai đọc file nào

Chỉ gồm **tầng giao vận phía backend**: C `netcore` (gateway, khung tin, log, SMTP) và gói Go `internal/infra/bridge` (nhận khung, phiên, push). Không gồm nghiệp vụ trong `handlers/` (SQL, tính giá, khóa ghế...) và không gồm app GTK.

Chức năng lấy theo bảng thông tin nhóm 7. Bỏ qua mục 7, 8, 9 (admin, chưa có người) và mục 16 (giao diện).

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
| **14. Quản lý vé** | [server.go](../backend/internal/infra/bridge/server.go), [router.go](../backend/internal/infra/bridge/router.go) | Tra cứu/hủy/gửi lại vé đi qua đường yêu cầu–phản hồi chung; `StatusOf` đổi lỗi thành mã 404/409 |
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

## 4. Gợi ý cách học

1. Chạy `make` trong `backend/netcore`, rồi thử `echo_server` + `echo_client` qua `lossy_proxy` để thấy CRC bắt lỗi và gửi lại.
2. Chạy đủ hệ thống, mở `backend/netcore/logs/gateway.log` và `backend/logs/bridge.log`, bấm một thao tác trong app rồi lần theo một `req_id` qua cả hai file.
3. Người này giải thích phần của mình cho người kia; bảo vệ sẽ hỏi chéo.
