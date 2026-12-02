# Cơ chế mạng của dự án (bản hiện tại)

> Tóm tắt **code đang chạy** (không phải bản đề xuất như [KIEN-TRUC-MANG-C-GO.md](KIEN-TRUC-MANG-C-GO.md)). Dùng để nắm hệ thống trước khi làm tiếp và để trả lời câu hỏi bảo vệ. Các khái niệm được đối chiếu với bài giảng Lec03–Lec06.

---

## 1. Tổng quan

```
 App GTK4 (C)                 C gateway (POSIX)               Go server              PostgreSQL
 ┌──────────────┐  TCP :9000  ┌──────────────────┐  TCP :9100  ┌──────────────┐  SQL  ┌────────┐
 │ GTK main     │  khung 32B  │ main: accept()   │  khung 24B  │ accept loop  │──────▶│        │
 │ worker tcp ──┼────────────▶│ 1 pthread/client │────────────▶│ 1 goroutine/ │       │        │
 │ (blocking)   │  + JSON     │ select(2 fd)     │  + JSON     │ kết nối      │       └────────┘
 └──────────────┘  CRC32      └──────────────────┘  không CRC  └──────────────┘
```

- **App**: chỉ nói chuyện với gateway. Có header 32 byte, CRC32, `seq`, `req_id`.
- **Gateway C**: tầng mạng. Đọc header, kiểm tra CRC, chuyển payload JSON sang Go như một hộp đen, không hiểu JSON. Nó gán cho mỗi client một `conn_id`.
- **Go**: nghiệp vụ. Chỉ biết `conn_id`, không biết socket của client. Go giữ phiên (user nào ở `conn_id` nào) và quyết định gửi push cho ai.

| Thành phần | File chính |
|---|---|
| App, TCP client | [app/src/net/net_client.c](../app/src/net/net_client.c), [app/src/net/request.c](../app/src/net/request.c), [app/src/net/protocol.h](../app/src/net/protocol.h) |
| Gateway | [backend/netcore/src/transport/bridge_gateway.c](../backend/netcore/src/transport/bridge_gateway.c) |
| Khung client ⇄ gateway | [backend/netcore/include/echo_transport.h](../backend/netcore/include/echo_transport.h), [backend/netcore/src/protocol/echo_transport.c](../backend/netcore/src/protocol/echo_transport.c) |
| Khung gateway ⇄ Go | [backend/netcore/include/bridge.h](../backend/netcore/include/bridge.h), [backend/netcore/src/bridge/bridge.c](../backend/netcore/src/bridge/bridge.c), [BRIDGE-PROTOCOL.md](BRIDGE-PROTOCOL.md) |
| Go bridge server | [backend/internal/infra/bridge/server.go](../backend/internal/infra/bridge/server.go), [logger.go](../backend/internal/infra/bridge/logger.go) |

---

## 2. Tiến trình và luồng

### 2.1. Tiến trình

| Tiến trình | Số lượng | Ghi chú |
|---|---|---|
| `bridge_gateway` | 1 | Không dùng `fork()` |
| Go server | 1 | |
| PostgreSQL | 1 cụm | |
| App GTK | 1 cho mỗi người dùng | |

### 2.2. Luồng

**Gateway C** dùng mô hình *concurrent server, thread-per-client* (Lec05):

- Luồng main chỉ chạy vòng `accept()`.
- Mỗi client được `pthread_create` + `pthread_detach`. Luồng client tự giải phóng khi kết thúc, không cần `join`.
- **N client → N + 1 luồng**, kèm **N kết nối bridge** sang Go vì mỗi luồng client mở một kết nối :9100 riêng.
- `conn_id` được cấp bằng `atomic_fetch_add`, không cần mutex.
- Gateway hiện **không có tài nguyên dùng chung giữa các luồng**, nên chưa cần mutex. Khi thêm log hoặc biến đếm client thì sẽ cần (mục 7).

**App GTK** có 2 luồng:

| Luồng | Việc |
|---|---|
| GTK main | Vẽ giao diện. **Không bao giờ** gọi socket |
| `tcp-client` (`g_thread_new`) | Lấy task từ `GAsyncQueue` → `net_client_request()` (blocking) → trả kết quả về main bằng `g_main_context_invoke` |

- Khi hàng đợi rỗng quá 100 ms, worker gọi `net_client_poll()` để đọc push.
- `session_mu` (GMutex) bảo vệ `session_id`/`must_resume`, vì hai luồng cùng đọc/ghi hai biến này.

**Go** chạy 1 goroutine cho mỗi kết nối bridge, và mỗi `REQUEST` được xử lý trong goroutine riêng. Số yêu cầu chạy song song bị giới hạn bằng semaphore `MaxInFlight = 64` trên mỗi kết nối. Phản hồi vì thế có thể về khác thứ tự, và được ghép lại theo `req_id`.

---

## 3. Blocking hay non-blocking?

**Mọi socket đều blocking.** Không chỗ nào dùng `O_NONBLOCK`, `fcntl` hay `FIONBIO`.

Theo các mô hình I/O trong Lec05/Lec06, dự án dùng **blocking I/O + I/O multiplexing**. `select`/`poll` dùng để *chờ có dữ liệu* hoặc *đặt timeout*. Đây chưa phải event loop non-blocking một luồng.

Cách xử lý các vấn đề của socket blocking:

| Vấn đề | Cách xử lý | Ở đâu |
|---|---|---|
| `recv` trả về thiếu byte, hoặc nhiều khung dính nhau (byte stream, Lec04) | Vòng `recv_exact`/`read_all` lặp đến khi đủ 32 byte header, rồi đủ `length` byte payload | `echo_transport.c`, `bridge.c`, `net_client.c` |
| `send` gửi thiếu byte | Vòng `send_all`/`write_all` | như trên |
| Bị tín hiệu ngắt (`EINTR`) | `continue` để thử lại | gateway, `bridge.c`, `echo_transport.c` |
| Đầu kia đã đóng → `SIGPIPE` kill tiến trình | `signal(SIGPIPE, SIG_IGN)` + `send(..., MSG_NOSIGNAL)` | gateway |
| Kẹt mãi khi đọc | `poll()` có timeout (gateway: 60 s cho khung đầu, 5 s cho phần còn lại); app dùng `SO_RCVTIMEO`/`SO_SNDTIMEO` = 5 s | `echo_transport.c`, `net_client.c` |
| Khởi động lại bị "Address already in use" | `SO_REUSEADDR` | gateway |

---

## 4. select hay poll?

**Dùng cả hai, mỗi hàm một mục đích:**

| Chỗ | Hàm | Mục đích |
|---|---|---|
| Gateway `serve_client` | `select()` | **Multiplex 2 fd trong một luồng**: `cfd` (client) và `bfd` (bridge). Nếu client gửi thì chuyển sang Go. Nếu Go gửi `RESPONSE`/`PUSH` thì chuyển về client. Nhờ đó push đến client ngay cả khi client không hỏi gì. Hiện timeout là `NULL`, tức chờ vô hạn |
| `echo_recv_frame`, `bridge.c` | `poll()` | Chờ **một** fd có timeout (ms), trước mỗi lần `recv` |
| App `net_client_poll` | `select()` timeout 0 | Kiểm tra nhanh xem có push đang chờ trong socket không, rồi trả về ngay |

Cách trả lời khi bảo vệ:

> Gateway là server đồng thời kiểu lai: mỗi client một luồng (Lec05). Trong mỗi luồng, `select()` theo dõi 2 socket (Lec06): socket client và socket sang Go. Không dùng một `select` cho tất cả client, vì mỗi client có một kết nối bridge riêng và code theo luồng dễ hiểu hơn. Đổi lại, mỗi client tốn một luồng.

---

## 5. Định dạng khung

Mọi số nguyên đều **big-endian** (thứ tự byte mạng). Có `MAGIC = 0x4C54` ("LT"), `VERSION = 1`, payload là JSON UTF-8, tối đa 1 MiB.

### 5.1. App ⇄ Gateway: header 32 byte

| Offset | Size | Trường | Ý nghĩa |
|---:|---:|---|---|
| 0 | 2 | `magic` | `0x4C54` |
| 2 | 1 | `version` | `1` |
| 3 | 1 | `flags` | bit 0 = RETRANS (chưa dùng) |
| 4 | 2 | `kind` | 1 REQUEST, 2 RESPONSE, 3 PING, 4 PONG, 5 PUSH |
| 6 | 2 | `app_type` | REQUEST/PUSH: mã message (`0x0102`...). RESPONSE: **mã trạng thái** (0, 401, 409...) |
| 8 | 4 | `seq` | số thứ tự khung của app |
| 12 | 4 | `ack` | chưa dùng |
| 16 | 4 | `length` | số byte payload |
| 20 | 4 | `crc32` | CRC32 của header (với ô CRC đặt về 0) và payload |
| 24 | 8 | `req_id` | id yêu cầu; RESPONSE trả lại nguyên giá trị |

Bên nhận kiểm tra magic, version, `length ≤ 1 MiB` và CRC. **Sai bất kỳ điều kiện nào thì đóng kết nối.**

### 5.2. Gateway ⇄ Go: header 24 byte

`magic, version, kind, type, status, conn_id, req_id, length`. Không có CRC vì chạy trên máy cục bộ, coi là tin cậy. Chi tiết ở [BRIDGE-PROTOCOL.md](BRIDGE-PROTOCOL.md).

### 5.3. Gateway chuyển đổi khung thế nào

| Từ | Thành | Ghi chú |
|---|---|---|
| (client mới kết nối) | `CONN_OPEN` sang Go | payload `{"remote":"tcp-client",...}`. Chưa có IP thật vì `accept(..., NULL, NULL)` |
| client `REQUEST` (`app_type`, `req_id`) | `REQUEST` (`type`, `conn_id`, `req_id`) | gateway nhớ `pending_id`/`pending_seq` |
| Go `RESPONSE` có `req_id == pending_id` | client `RESPONSE`, `app_type = status` | xóa `pending_id` |
| Go `PUSH` | client `PUSH` | |
| Go `KICK` | đóng kết nối client | |
| client `PING` | gateway tự trả `PONG` | không chuyển sang Go |
| (client ngắt) | `CONN_CLOSE` sang Go | Go xóa phiên của `conn_id` |

**Mỗi client chỉ có 1 yêu cầu đang chờ.** Nếu client gửi REQUEST thứ hai khi chưa có phản hồi, gateway đóng kết nối. App không vi phạm điều này vì worker gửi tuần tự: gửi rồi chờ phản hồi xong mới lấy task tiếp.

---

## 6. Các luồng xử lý chính

### 6.1. Một yêu cầu (ví dụ LOGIN)

```
GTK main ──net_request()──▶ GAsyncQueue ──▶ worker: send_frame(REQUEST 0x0102, req_id=5)
  gateway luồng#12: select → cfd sẵn sàng → echo_recv_frame (CRC ok) → bridge REQUEST conn_id=12 req_id=5
  Go: goroutine → handler → Postgres → RESPONSE status=0 req_id=5
  gateway: select → bfd sẵn sàng → RESPONSE khớp pending_id → gửi client (app_type=0)
worker: read_frame → id khớp → g_main_context_invoke → GTK main cập nhật UI
```

Trong lúc worker chờ RESPONSE, nếu nhận được PUSH thì gọi `push_handler`; nếu nhận PING thì trả PONG. Sau đó worker tiếp tục chờ.

### 6.2. Push (ví dụ SEAT_MAP_CHANGED 0x0601)

1. Ai đó đặt hoặc nhả ghế. Go gọi `Broadcast(MsgSeatMapChanged, {flightId})` ([booking_store.go](../backend/internal/infra/bridge/handlers/booking_store.go)), tức gửi `PUSH` với `conn_id = 0` trên mọi kết nối bridge.
2. Luồng gateway của từng client nhận PUSH qua `select` và chuyển cho client.
3. App: khi rảnh, `net_client_poll()` dùng `select` timeout 0, thấy có dữ liệu thì đọc khung PUSH. Handler đẩy sang GTK main để tải lại sơ đồ ghế.

Go còn có `PushToUser(userID, ...)` để gửi cho mọi `conn_id` mà user đó đang đăng nhập. Hàm này sẽ dùng cho thông báo đổi chuyến.

### 6.3. Mất kết nối và nối lại phiên

- Lỗi socket hoặc CRC: app đóng socket, đặt `must_resume = 1` nếu đã đăng nhập.
- Yêu cầu tiếp theo, hoặc `net_client_poll` sau mỗi 5 s: app kết nối lại, gửi `RESUME 0x0105 {sessionId}` trước, rồi mới gửi yêu cầu thật.
- Nếu RESUME trả `401` thì xóa session, người dùng phải đăng nhập lại.
- Phiên lưu trong bảng `Sessions` của Postgres, nên **gateway hoặc Go khởi động lại thì người dùng vẫn không bị đăng xuất**.

---

## 7. Log: hiện trạng và việc cần làm

**Đã có, phía Go** ([logger.go](../backend/internal/infra/bridge/logger.go), bật trong `cmd/server/main.go`, đường dẫn `BridgeLogPath`):
- Mỗi khung IN/OUT trên đường bridge được ghi 1 dòng: conn, user, kind, type, req_id, status, size, thời gian xử lý. Có thêm dòng SYS.
- Ghi có `sync.Mutex`.
- Ở môi trường `development` thì ghi cả payload, đã che dữ liệu nhạy cảm.

**Chưa có, phía gateway C.** Hiện gateway chỉ có `perror`/`fprintf(stderr)`. Gateway nên ghi những gì **Go không thấy được**:

| Sự kiện | Nội dung |
|---|---|
| `CONNECT` | `conn_id`, **IP:port thật**. Phải sửa thành `accept(listener, (struct sockaddr*)&peer, &len)` rồi dùng `inet_ntop` + `ntohs`, và gửi luôn IP thật trong `CONN_OPEN` |
| `DISCONNECT` | lý do: client đóng (`recv` = 0), lỗi socket, timeout, `KICK`, gửi 2 request cùng lúc, Go không phản hồi; thêm thời gian sống và số khung vào/ra |
| `BAD_FRAME` | sai magic/version/length/**CRC**. Chỉ tầng C mới phát hiện được |
| `BRIDGE_DOWN` | không kết nối được Go (đã trả 503 cho client) |
| `IN`/`OUT`/`PUSH` | chỉ header: `msg_id`, `req_id`, `len`, `status`, độ trễ. **Không** ghi payload, vì Go đã ghi và gateway không nên hiểu JSON |

Thiết kế đề xuất:
- Thêm module `netcore/src/log/log.c` + `include/log.h`.
- Ghi vào **một file chung** cho mọi luồng, dùng `static pthread_mutex_t log_mu`. Mục đích là giải thích được tài nguyên dùng chung và vùng găng theo Lec05. Dòng log được format vào buffer cục bộ **trước khi** lấy khóa; trong khóa chỉ `fputs` + `fflush`.
- Mỗi dòng bắt đầu bằng thời gian đến mili-giây và `c#<conn_id>`, để so khớp được với log Go theo `conn_id` + `req_id`.
- Mức log lấy từ biến môi trường `LOG_LEVEL`.
- Xoay file: vượt ~5 MB thì `rename` sang `.1` (làm trong vùng khóa).

Nên làm cùng lúc, vì đều sửa trong `bridge_gateway.c`:
- **Giới hạn số client** (`MAX_CLIENTS`, biến đếm `atomic`). Vượt ngưỡng thì trả 503 và ghi `REJECT`.
- **Idle timeout**: đổi `select(..., NULL)` thành `struct timeval` (ví dụ 300 s). Hết giờ thì đóng kết nối và ghi `reason=idle`.
- Tách code gateway ra nhiều dòng cho dễ đọc. Hiện nhiều câu lệnh đang dồn trên một dòng.

---

## 8. Hạn chế đã biết

| Hạn chế | Hệ quả | Hướng xử lý |
|---|---|---|
| `select` trong gateway không có timeout | Client treo mà không đóng thì luồng sống mãi | Idle timeout (mục 7) |
| Không giới hạn số client | Nhiều kết nối → nhiều luồng và nhiều kết nối bridge | `MAX_CLIENTS` |
| 1 kết nối bridge cho mỗi client | Tốn socket phía Go | Chấp nhận được với quy mô đồ án |
| Mỗi client 1 yêu cầu đang chờ | Không gửi song song được | App vốn gửi tuần tự nên không ảnh hưởng |
| `seq`/`ack`/`RETRANS` chưa dùng | Không có gửi lại ở tầng giao thức | Thay bằng cơ chế kết nối lại + RESUME |
| `CONN_OPEN` chưa có IP thật | Log Go không biết IP client | Sửa `accept` (mục 7) |
| Push trong app chỉ đọc khi worker rảnh | Trễ tối đa ~100 ms, hoặc trễ đến khi xong yêu cầu đang chạy | Chấp nhận được |

---

## 9. Đối chiếu bài giảng

| Bài | Khái niệm | Nằm ở đâu trong dự án |
|---|---|---|
| Lec03 | `socket`, `bind`, `listen(128)`, `accept`, `connect`, `htons`/`htonl`, `inet_pton` | gateway `main`, `bridge_connect`, `connect_client` (dùng `getaddrinfo`) |
| Lec04 | Byte stream, framing bằng độ dài, `send`/`recv` lặp, thiết kế giao thức tầng ứng dụng | header 32/24 byte, `recv_exact`, `send_all`, bảng message ID |
| Lec05 | Concurrent server, `pthread_create`/`detach`, mutex, mô hình I/O blocking | thread-per-client ở gateway, worker thread + GMutex ở app |
| Lec06 | I/O multiplexing với `select` và `poll` | `select` 2 fd ở gateway, `poll` timeout khi đọc khung, `select` timeout 0 ở app |
