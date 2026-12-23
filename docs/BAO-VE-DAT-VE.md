# Ôn bảo vệ: luồng đặt vé và giữ ghế (phần của Nguyễn Tuấn Anh)

> Tài liệu ôn tập trước buổi bảo vệ. Mọi đường dẫn đều có số dòng để mở code ngay khi bị hỏi.
> Tài liệu tham chiếu đầy đủ (bảng message, mã lỗi): [LUONG-DAT-VE.md](LUONG-DAT-VE.md).
> Cập nhật 22/12/2026, khớp với code hiện tại.

## 0. Phạm vi phụ trách

Theo [KE-HOACH-GTK4-C.md](KE-HOACH-GTK4-C.md) mục 7 và [PHAN-CONG-NHOM-7.md](PHAN-CONG-NHOM-7.md) mục 3:

| Việc | Ở đâu trong code |
|---|---|
| Server C (gateway): nhiều client, đóng khung, log | `backend/netcore/src/transport/bridge_gateway.c` |
| **Giữ/chọn ghế, chống bán trùng, hết hạn giữ** | `handlers/booking_store.go`, `handlers/booking_legs.go` |
| **Đặt vé, thanh toán mô phỏng** | `handlers/booking_store.go` (`CreateBooking`, `Pay`), `handlers/booking_validate.go` |
| Vé của tôi (lịch sử đơn), thông báo (thanh toán thành công, chuyến sắp bay) | `handlers/booking_store.go` (`History`), `handlers/flight_notice.go` |
| Giao diện GTK4: chọn ghế, đặt vé, vé | `app/src/booking/*`, `app/src/pages/tickets_page.c`, `notify_page.c` |

Câu mở đầu nên nói: *"Em phụ trách C gateway và toàn bộ luồng đặt vé: từ lúc chọn chuyến, nhập
khách, giữ ghế, thanh toán mô phỏng đến lúc ra vé. Quy tắc nghiệp vụ nằm ở Go để transaction và
truy vấn DB ở cùng một chỗ; C gateway chỉ lo đường truyền."*

---

## 1. Bức tranh chung: một request đi qua những đâu

```text
 App GTK4 (Windows)            C gateway (WSL)               Go server (:9100)          PostgreSQL
 ───────────────────          ─────────────────             ──────────────────          ──────────
 net_request() ─queue─> worker ──khung 32 byte──> :9000 ──khung 24 byte──> ReadFrame
                        thread   (CRC-32, req_id)   kiểm CRC, thêm conn_id    router -> handler ──SQL──>
 on_*_reply() <─main thread──── <──RESPONSE 32B──── đổi lại 32 byte <──RESPONSE 24B── send()     <──────
```

- **App** ([request.c:132](../app/src/net/request.c#L132)): `net_request` chỉ xếp việc vào hàng đợi
  rồi trả về ngay, nên giao diện không đứng. Luồng mạng gửi/nhận; kết quả được đưa về main thread
  rồi gọi `on_*_reply`.
- **Gateway** ([bridge_gateway.c:224-236](../backend/netcore/src/transport/bridge_gateway.c#L224-L236)):
  mỗi client có một luồng và **một kết nối riêng sang Go**. Gateway kiểm CRC, đổi header 32 byte
  sang 24 byte (thêm `conn_id`), **payload JSON chuyển nguyên vẹn**. Mỗi client chỉ được có một
  yêu cầu đang chờ (`pending_id`).
- **Go** ([server.go](../backend/internal/infra/bridge/server.go)): đọc khung, tra handler theo
  `type`, kiểm quyền, gọi handler (timeout 15 s), trả RESPONSE cùng `req_id`.

Ví dụ thật lấy từ log khi đặt đơn CCC454:

```text
REQUEST BOOKING_CREATE payload={"class":"business","contact":{...},"flightId":"979",
        "passengers":[{"firstName":"Tuấn Anh",...,"seatCode":"2C","type":"adult"}]}
REQUEST PAYMENT_PAY    payload={"email":"...","method":"card","pnr":"CCC454","testCard":"****"}
```

---

## 2. Luồng 5 bước, từng bước gọi gì

| Bước | App (hàm) | Message | Server (hàm) | DB |
|---|---|---|---|---|
| Chọn chuyến | `on_choose_flight` → `booking_start` ([booking_flow.c:365](../app/src/booking/booking_flow.c#L365)) | `SEAT_MAP_GET` | `SeatMap` ([booking_store.go:146](../backend/internal/infra/bridge/handlers/booking_store.go#L146)) | chỉ đọc |
| 1. Chuyến bay | `step_flight_enter` | — | — | — |
| 2. Hành khách | `step_passengers.c`, kiểm tra ngay ở client | `AUTH_PROFILE` (nếu đã đăng nhập, để tự điền) | — | — |
| 3. Chọn ghế | `on_continue` ([step_seats.c:424](../app/src/booking/step_seats.c#L424)) | `BOOKING_CREATE` | `CreateBooking` ([booking_store.go:210](../backend/internal/infra/bridge/handlers/booking_store.go#L210)) | **giữ ghế** |
| 4. Thanh toán | `on_pay` ([step_payment.c:192](../app/src/booking/step_payment.c#L192)) | `PAYMENT_PAY` | `Pay` ([booking_store.go:465](../backend/internal/infra/bridge/handlers/booking_store.go#L465)) | **chốt ghế** |
| 4. "Đổi ghế" | `booking_release_hold` ([booking_flow.c:317](../app/src/booking/booking_flow.c#L317)) | `BOOKING_RELEASE` | `ReleaseBooking` ([booking_store.go:418](../backend/internal/infra/bridge/handlers/booking_store.go#L418)) | **nhả ghế** |
| 5. Hoàn tất | `step_done_show` | — | — | — |

Điểm cần nhấn mạnh: **bấm vào một ghế trên sơ đồ KHÔNG gửi gì lên server.** Lựa chọn chỉ nằm
trong bộ nhớ app (`g_booking.pax[i].seat[chặng]`). Server chỉ giữ ghế khi bấm **Giữ ghế & thanh
toán**, và giữ **tất cả ghế của đơn cùng một lúc** trong một transaction.

`flightId` đến từ đâu: server trả trong kết quả `FLIGHT_SEARCH` → app gắn vào nút giá
([flights_page.c](../app/src/pages/flights_page.c), `g_object_set_data_full(..., "flight-id", ...)`)
→ bấm nút thì chép vào `g_booking.leg[0].flight_id` → gửi lại trong `SEAT_MAP_GET` và `BOOKING_CREATE`.
App gửi dạng chuỗi `"979"`; Go đọc bằng kiểu `flexInt64` (nhận cả chuỗi lẫn số).

---

## 3. Giữ ghế: phần quan trọng nhất

### 3.0. Đi theo code từng bước (file : dòng)

Mở file ra và đọc theo đúng thứ tự dưới đây. Có 6 giai đoạn, từ A đến F.

> **Cần nhớ:** *chọn* ghế (bấm vào ô ghế) **chưa** gửi gì lên server. Ghế chỉ thật sự được
> *giữ* khi bấm "Giữ ghế & thanh toán" (giai đoạn C).

#### A. Mở bước 3, tải sơ đồ ghế (`SEAT_MAP_GET` 0x0301)

Đây cũng là **đường đi chung của mọi request**. Các giai đoạn sau chỉ ghi "đi như A3 → A9".

| # | File : dòng | Làm gì |
|---|---|---|
| A1 | [step_seats.c:604](../app/src/booking/step_seats.c#L604) `step_seats_enter` | Vào bước 3. Dòng 616 gọi `booking_reload_seat_map` để luôn lấy trạng thái ghế mới nhất |
| A2 | [booking_flow.c:279](../app/src/booking/booking_flow.c#L279) `booking_reload_seat_map` | Dựng JSON `{"flightId":"979"}`, gọi `net_request(MSG_SEAT_MAP, …, on_seat_map_reply)` |
| A3 | [request.c:132](../app/src/net/request.c#L132) `net_request` | Gói thành `Task`, bỏ vào hàng đợi rồi **trả về ngay**, nên giao diện không bị treo |
| A4 | [request.c:92](../app/src/net/request.c#L92) `worker_main` | Luồng mạng riêng lấy `Task` ra, gọi `net_client_request` |
| A5 | [net_client.c:463](../app/src/net/net_client.c#L463) | `send_frame` (dòng 249): header 32 byte, tính CRC-32 ở dòng 262-264, gửi qua socket. Dòng 467 gọi `wait_response` (dòng 319) để chờ đúng `req_id` |
| A6 | [bridge_gateway.c:189](../backend/netcore/src/transport/bridge_gateway.c#L189) | Gateway C: `echo_recv_frame` đọc đủ khung và kiểm CRC. Dòng 212 chặn nếu client đang có yêu cầu chờ. Dòng 225-236 đổi sang header 24 byte, gắn `conn_id`, gửi sang Go |
| A7 | [server.go:311](../backend/internal/infra/bridge/server.go#L311) | Go: `ReadFrame`. Dòng 330 `dispatch` mở một goroutine. Dòng 384 `handleRequest`: tra bảng route (dòng 397), kiểm quyền, rồi `callHandler` (dòng 424) với timeout 15 giây |
| A8 | [native_booking.go:15](../backend/internal/infra/bridge/handlers/native_booking.go#L15) → [booking_store.go:146](../backend/internal/infra/bridge/handlers/booking_store.go#L146) `SeatMap` | Đọc ghế từ DB. Câu SQL ở dòng 180-184 dùng `CASE`, coi ghế `held` **đã hết hạn** là `available` |
| A9 | [server.go:440](../backend/internal/infra/bridge/server.go#L440) → [bridge_gateway.c:257](../backend/netcore/src/transport/bridge_gateway.c#L257) → [request.c:38](../app/src/net/request.c#L38) → [booking_flow.c:208](../app/src/booking/booking_flow.c#L208) → [step_seats.c:538](../app/src/booking/step_seats.c#L538) | Đường về: Go gửi RESPONSE. Gateway đổi lại header 32 byte và trả `seq` cũ. App `deliver_result` chạy trên luồng giao diện, gọi `on_seat_map_reply`, rồi `step_seats_set_map` tô màu ghế |

#### B. Bấm vào một ghế (không có mạng)

| # | File : dòng | Làm gì |
|---|---|---|
| B1 | [step_seats.c:263](../app/src/booking/step_seats.c#L263) `on_seat_clicked` | Chỉ ghi mã ghế vào `g_booking.pax[i].seat[chặng]` trong RAM của app. **Không gửi request.** Server chưa biết, người khác vẫn chọn được ghế này |

#### C. Bấm "Giữ ghế & thanh toán" (`BOOKING_CREATE` 0x0302): bước giữ ghế thật

| # | File : dòng | Làm gì |
|---|---|---|
| C1 | [step_seats.c:424](../app/src/booking/step_seats.c#L424) `on_continue` | Dòng 429-452: chặng nào còn khách thiếu ghế thì báo lỗi, không gửi. Dòng 454: khóa nút (chống bấm hai lần). Dòng 455: `net_request(MSG_BOOKING_CREATE, draft_create_payload(), on_create_reply)` |
| C2 | [booking_draft.c:184](../app/src/booking/booking_draft.c#L184) `draft_create_payload` | Dựng JSON gồm `flightId`, `returnFlightId` (nếu khứ hồi), `class`, `contact`, và `passengers[]`; mỗi khách có `seatCode` / `returnSeatCode` |
| C3 | đi như A3 → A7 | Qua socket → gateway → Go, với type 0x0302 |
| C4 | [native_booking.go:27](../backend/internal/infra/bridge/handlers/native_booking.go#L27) | Handler: giải mã JSON và lấy `user_id` từ phiên (khách vãng lai thì bằng 0), gọi `CreateBooking` |
| C5 | [booking_store.go:210](../backend/internal/infra/bridge/handlers/booking_store.go#L210) `CreateBooking` | Xem bảng con ngay dưới |
| C6 | [booking_legs.go:71](../backend/internal/infra/bridge/handlers/booking_legs.go#L71) `holdLegSeats` | **Chính là câu giữ ghế.** Dòng 73-76: `UPDATE Seats SET status='held' … WHERE … AND (status='available' OR held đã hết hạn) RETURNING seat_code`. Dòng 95-102: số dòng trả về **ít hơn** số ghế xin, tức có ghế đã bị người khác lấy, trả `409 SEAT_TAKEN:12A` |

Bên trong `CreateBooking`. Các số 1-6 trùng với comment trong code:

| Dòng | Làm gì |
|---|---|
| 217, 221 | `Begin` transaction, `defer tx.Rollback`. Từ đây lỗi ở đâu cũng hoàn tác **tất cả** |
| 224 | (1) `expireHolds`: dọn đơn quá hạn trước để ghế của đơn đó trống lại |
| 236-248 | (2) Chuyến có tồn tại, có bán hạng này, chưa bị hủy, chưa cất cánh (`FLIGHT_CLOSED`) |
| 249-269 | Khứ hồi: chiều về phải đi ngược tuyến và cất cánh sau khi chiều đi hạ cánh |
| 270 | `validateBookingRequest`: tuổi, CCCD, ghế trùng, số người lớn / em bé |
| 279-283 | (3) `validateLegSeats`: ghế có thật trên máy bay và đúng hạng vé |
| 286-292 | Server **tự tính tiền**, không tin số tiền app gửi |
| 306-325 | (4) `INSERT Bookings` trạng thái `pending`, `hold_expires_at = now() + 10 phút`. PNR trùng thì sinh lại |
| **329-335** | **(5) Gọi `holdLegSeats` cho từng chặng (bước C6), ghế chuyển sang `held`** |
| 338-384 | (6) Tạo vé tạm và bản chụp thông tin hành khách. Dòng 366-367: nếu đụng unique index (mã lỗi 23505) thì cũng trả `SEAT_TAKEN` (lớp chặn thứ hai) |
| 386 | `Commit`: từ lúc này người khác mới thấy ghế là `held` |
| 389-393 | `seatMapChanged`: báo các máy khác (giai đoạn E) |
| 394-398 | Trả `{pnr, status:"pending", holdExpiresAt, holdMinutes, totalAmount, tickets}` |

#### D. App nhận kết quả giữ ghế

| # | File : dòng | Làm gì |
|---|---|---|
| D1 | đi như A9 → [step_seats.c:367](../app/src/booking/step_seats.c#L367) `on_create_reply` | Dòng 368: mở khóa nút |
| | dòng 372-390 | **Thua tranh ghế** (`SEAT_TAKEN:` hoặc `RETURN_SEAT_TAKEN:`): bỏ chọn đúng các ghế đó, tải lại sơ đồ, hiện dải lỗi đỏ |
| | dòng 391-393 | Lỗi thông tin khách: quay về bước 2 |
| | dòng 403-415 | **Thành công**: lưu `pnr` và `holdExpiresAt`, đặt `holding = TRUE`, sang bước thanh toán |
| D2 | [step_payment.c:89](../app/src/booking/step_payment.c#L89) `on_tick` | Mỗi giây tính lại thời gian còn lại từ `holdExpiresAt` để đếm ngược 10:00. Hết giờ thì báo hết hạn |

#### E. Máy khác thấy ghế đổi màu (PUSH `SEAT_MAP_CHANGED`)

| # | File : dòng | Làm gì |
|---|---|---|
| E1 | [booking_store.go:42](../backend/internal/infra/bridge/handlers/booking_store.go#L42) `seatMapChanged` | Xóa cache tìm chuyến. Mở goroutine gọi `Broadcast` với `{"flightId": …}` cho từng chuyến bị đổi |
| E2 | [main.go:124](../backend/cmd/server/main.go#L124) | Chỗ nối: `deps.Native.Broadcast = srv.Broadcast` |
| E3 | [server.go:247](../backend/internal/infra/bridge/server.go#L247) `Broadcast` | Gửi khung PUSH (`conn_id = 0`) lên **mọi** kết nối gateway |
| E4 | [bridge_gateway.c:272](../backend/netcore/src/transport/bridge_gateway.c#L272) | Gateway thấy kind PUSH thì đổi sang khung 32 byte loại PUSH, gửi cho client của nó |
| E5 | [net_client.c:334](../app/src/net/net_client.c#L334) hoặc [request.c:98](../app/src/net/request.c#L98) | App nhận PUSH, có hai đường: đang chờ một phản hồi khác (`wait_response`), hoặc lúc rảnh (`net_client_poll` chạy mỗi 100 ms) |
| E6 | [request.c:78](../app/src/net/request.c#L78) `on_push` → [app.c:172](../app/src/core/app.c#L172) `app_handle_push` | Chuyển sang luồng giao diện. Dòng 176-179 nhận ra `PUSH_SEAT_MAP_CHANGED` |
| E7 | [booking_flow.c:292](../app/src/booking/booking_flow.c#L292) `booking_on_seat_map_changed` | Chỉ tải lại khi đủ 4 điều kiện: đang ở trang đặt vé, đang ở bước 3, chuyến thuộc đơn này, đang xem đúng chặng đó. Đủ thì dòng 297 tải lại, **quay về giai đoạn A**, và ghế hiện màu "đang giữ" |

#### F. Nhả ghế

| # | File : dòng | Làm gì |
|---|---|---|
| F1 | [booking_flow.c:317](../app/src/booking/booking_flow.c#L317) `booking_release_hold` → [booking_store.go:418](../backend/internal/infra/bridge/handlers/booking_store.go#L418) `ReleaseBooking` | Khách bấm "Đổi ghế" hoặc đặt đơn mới: gửi `BOOKING_RELEASE`, ghế về `available`, rồi push như giai đoạn E |
| F2 | [main.go:127](../backend/cmd/server/main.go#L127) → [booking_store.go:85](../backend/internal/infra/bridge/handlers/booking_store.go#L85) `ExpireHolds` → dòng 61 `expireHolds` | Hết 10 phút mà chưa trả tiền: bộ hẹn giờ 30 giây chuyển đơn sang `expired` và nhả ghế, rồi push |
| F3 | [booking_store.go:180](../backend/internal/infra/bridge/handlers/booking_store.go#L180) và [booking_legs.go:75](../backend/internal/infra/bridge/handlers/booking_legs.go#L75) | Kể cả khi bộ hẹn giờ chưa chạy tới, `SeatMap` và `holdLegSeats` vẫn coi ghế `held` đã quá giờ là trống |

**Tóm tắt một câu để nói:** bấm ghế chỉ là chọn tạm trên app. Bấm "Giữ ghế" thì app gửi
`BOOKING_CREATE` qua gateway C sang Go. Go mở một transaction, tạo đơn `pending`, rồi giữ ghế
bằng **một câu `UPDATE` có điều kiện "còn trống"** ở `booking_legs.go:73`. Thiếu ghế nào thì
rollback và trả `SEAT_TAKEN`. Đủ thì commit và push `SEAT_MAP_CHANGED` để mọi máy khác tô lại màu.

### 3.1. Ba trạng thái của một ghế (cột `Seats.status`)

```text
            BOOKING_CREATE                 PAYMENT_PAY
available ─────────────────> held ──────────────────────> booked
    ^       held_until = +10 phút │
    │       held_by_booking = đơn │
    └─────────────────────────────┘
      BOOKING_RELEASE (khách bấm "Đổi ghế"), hoặc hết 10 phút (ExpireHolds)
```

Đơn (`Bookings.status`) đi song song: `pending` (đang giữ) → `confirmed` (đã trả tiền), hoặc
`pending` → `cancelled` (khách nhả) / `expired` (hết giờ).

### 3.2. `CreateBooking` làm gì, theo đúng thứ tự trong code

Tất cả nằm trong **một transaction** (`tx := n.Pool.Begin`, `defer tx.Rollback`). Bước nào lỗi thì
`return` và `Rollback` xóa sạch mọi thứ đã làm, kể cả đơn vừa tạo.

1. **Dọn đơn quá hạn** (`expireHolds`, dòng 224) để ghế của đơn hết giờ trở lại trống trước khi xét.
2. **Kiểm tra chuyến** (dòng 236-269): có chuyến, có bán hạng đã chọn, chưa hủy, chưa cất cánh
   (`FLIGHT_CLOSED`). Khứ hồi: chiều về phải bay ngược tuyến và cất cánh sau khi chiều đi hạ cánh.
3. **Kiểm tra dữ liệu** (`validateBookingRequest`, [booking_validate.go:115](../backend/internal/infra/bridge/handlers/booking_validate.go#L115)):
   tuổi đúng loại khách tính theo ngày bay, ghế đúng dạng `12A`, không trùng ghế, em bé không có ghế,
   ≥ 1 người lớn, tối đa 9 người có ghế, em bé ≤ người lớn.
4. **Ghế có thật và đúng hạng** (`validateLegSeats`, [booking_legs.go:31](../backend/internal/infra/bridge/handlers/booking_legs.go#L31)).
5. **Tính tiền ở server** từ `FlightFares` (người lớn 100%, trẻ em 75%, em bé 10% — `ticketPrice`).
   Không tin số tiền app gửi lên; app chỉ tự tính để hiển thị trước.
6. **Tạo đơn `pending`** với PNR 6 ký tự ngẫu nhiên (bảng chữ bỏ 0/O, 1/I cho khỏi đọc nhầm),
   `hold_expires_at = now() + 10 phút`. Trùng PNR (`ON CONFLICT DO NOTHING`) thì sinh lại.
7. **Giữ ghế** (`holdLegSeats`, [booking_legs.go:71](../backend/internal/infra/bridge/handlers/booking_legs.go#L71)):

   ```sql
   UPDATE Seats SET status='held', held_until=$4, held_by_booking=$3
   WHERE flight_id=$1 AND seat_code=ANY($2)
     AND (status='available' OR (status='held' AND (held_until IS NULL OR held_until<=now())))
   RETURNING seat_code, seat_id
   ```

   Đếm số dòng trả về. **Ít hơn số ghế yêu cầu** = có ghế không còn trống → trả
   `409 SEAT_TAKEN:<các ghế>` (chiều về: `RETURN_SEAT_TAKEN:`), cả transaction rollback.
8. **Tạo vé tạm** (`Tickets`, trạng thái `Active`) cho từng khách ở từng chặng, mã vé 13 số
   (3 số tiền tố hãng + 10 số từ sequence), kèm bản chụp thông tin hành khách.
9. **COMMIT**, rồi `seatMapChanged` báo cho mọi app (mục 5).

App nhận `{pnr, status:"pending", holdExpiresAt, holdMinutes:10, totalAmount, tickets}` và chuyển
sang bước 4 với đồng hồ đếm ngược ([step_seats.c:367](../app/src/booking/step_seats.c#L367)).

### 3.3. Vì sao hai người không thể giữ cùng một ghế

Điểm mấu chốt: **điều kiện kiểm tra và việc ghi nằm trong CÙNG một câu `UPDATE`.**

```text
Thời gian   Transaction A (khách A)                   Transaction B (khách B)
────────────────────────────────────────────────────────────────────────────────────
  t1        UPDATE ghế 12A WHERE status='available'
            -> khóa dòng 12A, đổi thành 'held'
  t2                                                  UPDATE ghế 12A WHERE status='available'
                                                      -> dòng 12A đang bị A khóa: ĐỨNG CHỜ
  t3        COMMIT (nhả khóa)
  t4                                                  được chạy tiếp; PostgreSQL ĐỌC LẠI dòng 12A:
                                                      status = 'held' -> không khớp WHERE
                                                      -> 0 dòng -> 409 SEAT_TAKEN:12A -> ROLLBACK
```

- PostgreSQL ở mức mặc định READ COMMITTED: khi một `UPDATE` phải chờ khóa dòng, chạy tiếp thì nó
  **đánh giá lại điều kiện `WHERE` trên bản mới nhất** của dòng đó. Vì vậy B thấy ghế đã `held`.
- **Nếu viết sai** kiểu "`SELECT` xem ghế trống không, rồi mới `UPDATE`": A và B cùng `SELECT`
  thấy trống trước khi ai kịp ghi, rồi cả hai cùng `UPDATE` → bán trùng. Đây là lỗi
  *check-then-act*, code hiện tại tránh được vì không tách hai bước.
- **Lớp bảo vệ thứ hai:** unique index trong DB ([full_setup.sql](../backend/db/full_setup.sql)):

  ```sql
  CREATE UNIQUE INDEX uq_tickets_active_seat ON Tickets (seat_id)
    WHERE seat_id IS NOT NULL AND status IN ('Active', 'CheckedIn');
  ```

  Một ghế chỉ có tối đa một vé đang hiệu lực. Nếu có đường nào lọt qua bước 7, bước 8 chèn vé sẽ
  lỗi `23505` và server cũng trả `SEAT_TAKEN` ([booking_store.go:366](../backend/internal/infra/bridge/handlers/booking_store.go#L366)).
- **Bằng chứng:** test `TestBookingConcurrentSameSeat`
  ([booking_store_test.go:74](../backend/internal/infra/bridge/handlers/booking_store_test.go#L74))
  cho 8 goroutine cùng đặt một ghế và kiểm tra **đúng 1** thành công, 7 cái còn lại nhận `SEAT_TAKEN`.
- **App xử lý `SEAT_TAKEN`** ([step_seats.c:367](../app/src/booking/step_seats.c#L367)): tách danh sách
  ghế sau dấu `:`, bỏ chọn đúng các ghế đó ở đúng chặng, tải lại sơ đồ, báo chọn ghế khác.

### 3.4. Hết hạn giữ ghế: ba lớp

| Lớp | Ở đâu | Khi nào |
|---|---|---|
| Bộ dọn định kỳ | `ExpireHolds` ([booking_store.go:85](../backend/internal/infra/bridge/handlers/booking_store.go#L85)), gọi từ goroutine trong `cmd/server/main.go` | mỗi 30 giây: đơn `pending` quá hạn → `expired`, vé → `Cancelled`, ghế → `available`, rồi push |
| Coi như trống ngay khi đọc | `SeatMap` (dòng 177-183) và điều kiện `held_until<=now()` trong `holdLegSeats` | trong khoảng chờ bộ dọn: người khác thấy và giữ được ngay, không đợi tới 30 giây |
| App | đồng hồ `on_tick` ([step_payment.c:89](../app/src/booking/step_payment.c#L89)) | hết giờ thì khóa nút Thanh toán, hiện "hết thời gian giữ ghế" |

Đồng hồ ở app tính lại từ `holdExpiresAt` (giờ server trả) mỗi giây, không trừ dần một biến đếm,
nên không bị lệch khi máy bận. Thanh toán sau khi hết hạn thì server trả `BOOKING_EXPIRED`
(test `TestBookingHoldExpires`, dòng 153).

Các câu nhả ghế đều có điều kiện `held_by_booking = <đơn này> AND status = 'held'`, nên không bao
giờ nhả nhầm ghế mà đơn khác đã giữ lại hoặc đã thanh toán.

---

## 4. Thanh toán mô phỏng: `Pay`

### 4.0. Đi theo code từng bước (file : dòng)

#### A. App gửi `PAYMENT_PAY` (0x0401)

| # | File : dòng | Làm gì |
|---|---|---|
| A1 | [step_payment.c:245](../app/src/booking/step_payment.c#L245) `step_payment_enter` | Vào bước 4: hiện PNR, bật đồng hồ đếm ngược (`on_tick`, dòng 89) |
| A2 | [step_payment.c:192](../app/src/booking/step_payment.c#L192) `on_pay` | Dòng 196: chưa tick "đồng ý điều kiện" thì dừng. Dòng 202-214: dựng JSON `{pnr, email, method:"card", testCard}` hoặc `{…, method:"ewallet", wallet}` |
| A3 | dòng 215-216 | `set_paying(TRUE)` khóa nút Thanh toán và nút Đổi ghế (chống bấm hai lần), rồi `net_request(MSG_PAYMENT_PAY, …, on_pay_reply)` |
| A4 | đi như mục 3.0, A3 → A7 | Socket → gateway C → Go |

#### B. Go xử lý: [booking_store.go:465](../backend/internal/infra/bridge/handlers/booking_store.go#L465) `Pay`

| Dòng | Làm gì |
|---|---|
| [native_booking.go:46](../backend/internal/infra/bridge/handlers/native_booking.go#L46) | Handler: giải mã JSON, gọi `Pay` |
| 466 | `validatePayment` ([booking_validate.go:247](../backend/internal/infra/bridge/handlers/booking_validate.go#L247)): PNR 6 ký tự, email hợp lệ, số thẻ đúng **Luhn**, ví thuộc danh sách MoMo/ZaloPay/VNPay. Thẻ test bị từ chối thì ghi nhận lý do để xử lý ở dòng 510 |
| 470, 474 | `Begin` transaction, `defer Rollback` |
| 476 | `lockBooking` ([dòng 406](../backend/internal/infra/bridge/handlers/booking_store.go#L406)): khóa dòng đơn `FOR UPDATE` theo PNR + email, đồng thời tính luôn `hold_expires_at <= now()` |
| **481-487** | **Chống thu tiền hai lần:** đơn đã `confirmed` thì trả lại kết quả cũ, không ghi thêm giao dịch |
| 488-501 | Đơn không còn `pending`, hoặc đã quá 10 phút: trả `409 BOOKING_EXPIRED`. Trường hợp quá giờ thì nhả ghế luôn (`expireHolds`) và push |
| 506 | Lấy số tiền từ DB (không tin số tiền app gửi) |
| 510-520 | Thẻ bị từ chối: ghi `Payments` trạng thái `failed`, commit, trả `402 PAYMENT_DECLINED:…`. Đơn vẫn `pending`, **ghế vẫn được giữ** |
| 522-524 | Ghi `Payments` trạng thái `succeeded` |
| 526-528 | Đơn chuyển sang `confirmed`, xóa `hold_expires_at` |
| **529-532** | **Ghế `held` → `booked`**: chốt ghế vĩnh viễn |
| 533-546 | Khách có tài khoản: thêm thông báo "Thanh toán thành công" vào bảng `Notifications` (chưa push) |
| 547 | `enqueueTicketNotices` ([ticket_outbox.go:23](../backend/internal/infra/bridge/handlers/ticket_outbox.go#L23)): xếp việc xuất vé PDF và gửi email vào hàng đợi. **Không gửi ngay** (xem mục C) |
| 550 | Dựng tóm tắt đơn để trả cho app |
| 554 | `Commit`: tất cả các bước trên xảy ra cùng nhau, hoặc không bước nào xảy ra |
| 557-562 | `seatMapChanged`: push để các máy khác thấy ghế đổi từ • sang ×. `pushNotices`: push "Thanh toán thành công" tới chủ đơn (mục 12) |

#### C. Gửi email vé (chạy nền, sau khi đã trả kết quả cho app)

| # | File : dòng | Làm gì |
|---|---|---|
| C1 | [ticket_outbox.go:300](../backend/internal/infra/bridge/handlers/ticket_outbox.go#L300) `RunOutboxWorker` | Cứ 2 giây xuất vé HTML + PDF có mã QR |
| C2 | [email_outbox.go:225](../backend/internal/infra/bridge/handlers/email_outbox.go#L225) | Mở kết nối TCP tới `mail_server` C (127.0.0.1:9200) |
| C3 | [email_outbox.go:194](../backend/internal/infra/bridge/handlers/email_outbox.go#L194) | Gửi khung `MAIL_SEND`. `mail_server` gửi SMTP tới Gmail. Lỗi thì thử lại sau 1, 4, 9, 16 phút |

Email gửi chậm hay lỗi cũng **không làm hỏng thanh toán**, vì thanh toán đã commit xong trước đó.

#### D. App nhận kết quả: [step_payment.c:146](../app/src/booking/step_payment.c#L146) `on_pay_reply`

| Dòng | Làm gì |
|---|---|
| 147 | Mở khóa nút |
| 148-152 | **Mất mạng**: không biết server đã trừ tiền chưa, nên nhắc khách bấm lại. Bấm lại an toàn nhờ bước B dòng 485-491 |
| 153-164 | Server báo lỗi: hiện lỗi. Nếu là `BOOKING_EXPIRED` thì dừng đồng hồ và hiện màn "hết hạn" |
| 170-171 | Thành công: `paid = TRUE`, `holding = FALSE` (từ giờ không bao giờ nhả ghế của đơn này) |
| 174-177 | Dừng đồng hồ, dựng bước 5 ([step_done.c:46](../app/src/booking/step_done.c#L46) `step_done_show`), chuyển sang màn hoàn tất |

**Tóm tắt một câu:** app gửi PNR, email và thẻ test. Go khóa đơn, kiểm tra còn hạn, rồi trong
**một transaction** ghi giao dịch, chuyển đơn sang `confirmed` và ghế sang `booked`. Đơn đã trả
rồi thì trả lại kết quả cũ, nên không bao giờ thu tiền hai lần. Email vé gửi sau, chạy nền.

### 4.1. Ý chính

1. **Kiểm tra phương thức** (`validatePayment`, [booking_validate.go:247](../backend/internal/infra/bridge/handlers/booking_validate.go#L247)):
   số thẻ 13-19 chữ số và đúng **Luhn**. Theo ghi chú GV, app không có ô nhập thẻ thật/CVV, chỉ chọn
   thẻ thử nghiệm: `4242…` và `5555…4444` thành công, `4000…0002` bị từ chối, `4000…9995` không đủ tiền.
   Ví MoMo/ZaloPay/VNPay mô phỏng luôn thành công.
2. **Khóa dòng đơn** (`lockBooking`, `FOR UPDATE`) theo PNR + email: hai lần bấm "Thanh toán" cùng lúc
   sẽ chạy lần lượt, không chồng lên nhau.
3. **Idempotent (gửi lại không thu tiền hai lần):** đơn đã `confirmed` → trả lại kết quả cũ, không ghi
   thêm `Payments`. Khi mất mạng giữa chừng, app không biết server đã trừ tiền chưa, nên nhắc người dùng
   bấm lại ([step_payment.c:146](../app/src/booking/step_payment.c#L146)); bấm lại là an toàn.
4. Hết hạn → `BOOKING_EXPIRED`.
5. Thẻ bị từ chối → ghi `Payments` trạng thái `failed`, trả `402`. Đơn vẫn `pending`, ghế vẫn giữ,
   khách chọn cách khác.
6. Thành công, trong cùng transaction: ghi `Payments` `succeeded`, đơn → `confirmed`,
   **ghế `held` → `booked`**, tạo thông báo "Thanh toán thành công" cho tài khoản, xếp việc xuất vé
   PDF/email/SMS (`enqueueTicketNotices`), COMMIT, rồi push `SEAT_MAP_CHANGED` và push thông báo.

Test `TestBookingPayFlow` (dòng 109) kiểm tra thanh toán và gửi lại.

---

## 5. Cập nhật sơ đồ ghế theo thời gian thực (push)

```text
Go: seatMapChanged(flightID)                         booking_store.go:42
    xóa cache tìm chuyến; goroutine gọi Broadcast(SEAT_MAP_CHANGED, {flightId})
Go: Server.Broadcast                                  server.go
    gửi khung PUSH (conn_id = 0) lên MỌI kết nối gateway
Gateway: nhánh BRIDGE_PUSH                            bridge_gateway.c:272
    đổi thành khung 32 byte ECHO_TYPE_PUSH, gửi ngay cho client (không cần chờ yêu cầu)
App: worker nhận PUSH -> main thread -> app_handle_push -> booking_on_seat_map_changed
    booking_flow.c:292: chỉ tải lại nếu đang ở bước chọn ghế, đúng chuyến, đúng chặng
App: step_seats_set_map                               step_seats.c:538
    tô lại màu; ghế mình đang chọn mà vừa bị người khác giữ -> bỏ chọn + báo
```

Push được phát sau mỗi lần ghế đổi trạng thái: giữ (`CreateBooking`), nhả (`ReleaseBooking`),
chốt (`Pay`), hết hạn (`ExpireHolds`).

Vì sao `Broadcast` tới được mọi client: gateway mở **một kết nối Go riêng cho mỗi client**, nên gửi
lên mọi kết nối là đủ, gateway không cần xét `conn_id` của PUSH.

---

## 6. Phần mạng liên quan tới đặt vé (C)

- **Một yêu cầu đang chờ mỗi client** (`pending_id` trong `serve_client`): phản hồi luôn ghép đúng
  yêu cầu; app gửi yêu cầu thứ hai khi chưa có phản hồi là sai giao thức, gateway đóng kết nối.
  App vì thế chỉ có một worker thread gửi tuần tự.
- **Không tự gửi lại** khi lỗi mạng (nhãn `network_error` trong `net_client_request`): gửi lại
  thanh toán tự động có thể làm người dùng tưởng bị thu hai lần; thay vào đó server idempotent và
  người dùng chủ động bấm lại.
- **CRC-32** ở khung 32 byte: byte hỏng trên đường truyền bị gateway phát hiện và đóng kết nối, không
  bao giờ tới được Go thành một đơn sai.
- **Log** cả hai phía, ghép theo `conn_id` + `req_id`. Gateway không ghi payload; Go ghi payload nhưng
  che `idNumber`, `testCard`, `sessionId`, mật khẩu (`MaskJSON` trong `logger.go`).

---

## 7. Kịch bản demo (khoảng 5 phút)

Chuẩn bị: chạy Go, gateway, app theo [CHAY-HE-THONG.md](CHAY-HE-THONG.md); mở sẵn **hai cửa sổ app**
và một terminal `tail -f backend/logs/bridge.log`.

1. **Đặt vé bình thường:** app A tìm HAN → SGN ngày mai → Chọn chuyến → nhập khách → chọn ghế → **Giữ
   ghế & thanh toán**. Chỉ vào log: `BOOKING_CREATE ... status=0`, đồng hồ 10:00 bắt đầu đếm.
2. **Thời gian thực:** app B mở cùng chuyến, đang ở bước chọn ghế → ghế A vừa giữ tự đổi màu "đang giữ"
   mà B không bấm gì (push `SEAT_MAP_CHANGED`).
3. **Tranh ghế:** A và B cùng chọn một ghế trống, bấm **Giữ ghế** gần như cùng lúc. Một bên vào bước 4,
   bên kia nhận "ghế vừa có người giữ", ghế bị bỏ chọn. Log: `status=409 note="SEAT_TAKEN:..."`.
4. **Thẻ bị từ chối:** chọn thẻ `4000 0000 0000 0002` → báo từ chối, đơn vẫn giữ, đổi sang `4242…` → thành công.
5. **Nhả ghế:** ở bước 4 bấm **Đổi ghế** → ghế trên app kia trở lại trống ngay.
6. **Bằng chứng chống trùng:** nếu có DB thử nghiệm, chạy `TestBookingConcurrentSameSeat` (mục 9).

---

## 8. Câu hỏi hay gặp và cách trả lời

**Hỏi: Hai người bấm cùng một ghế cùng lúc thì sao?**
Đáp: Chỉ một người giữ được. Câu `UPDATE ... WHERE status='available'` vừa kiểm tra vừa ghi trong một
lệnh; PostgreSQL khóa dòng ghế, transaction đến sau phải chờ rồi đọc lại điều kiện, thấy ghế đã `held`
nên không cập nhật được và nhận 409. Có thêm unique index trên vé làm lớp thứ hai, và test 8 goroutine
chứng minh đúng 1 người thắng (mục 3.3).

**Hỏi: Sao không khóa ghế ngay khi người dùng bấm vào ghế?**
Đáp: Người dùng bấm thử nhiều ghế, đổi ý, bỏ đi giữa chừng; khóa từng cú bấm sẽ giữ ghế vô ích và tốn
request. Giữ một lần cho cả đơn, đúng lúc khách cam kết, cùng với tạo đơn trong một transaction: hoặc
giữ được hết, hoặc không giữ ghế nào. Trong lúc chọn, push vẫn cho khách thấy ghế nào vừa bị người khác lấy.

**Hỏi: Khách giữ ghế rồi tắt máy thì ghế bị kẹt mãi à?**
Đáp: Không. Mỗi đơn chỉ giữ 10 phút; bộ dọn chạy mỗi 30 giây, và ngay cả trước khi bộ dọn chạy,
ghế quá hạn đã được coi là trống khi đọc sơ đồ và khi giữ ghế (mục 3.4).

**Hỏi: Mạng rớt đúng lúc thanh toán, bấm lại có bị trừ tiền hai lần không?**
Đáp: Không. `Pay` khóa dòng đơn bằng `FOR UPDATE`, nên hai lần bấm chạy lần lượt; đơn đã `confirmed`
thì trả lại kết quả cũ, không ghi giao dịch mới. App cố ý không tự gửi lại mà để người dùng bấm.

**Hỏi: Giá tiền tính ở đâu, client sửa được không?**
Đáp: Server tính từ bảng `FlightFares` trong `CreateBooking`. App có tự tính để hiển thị trước, nhưng
số tiền lưu vào đơn và số tiền thanh toán là số của server.

**Hỏi: Khách chưa đăng nhập có đặt được không? Lấy gì để nhận ra đơn?**
Đáp: Được. Đơn nhận ra bằng cặp PNR + email liên hệ (giữ ghế, nhả, thanh toán, gửi lại vé đều dùng cặp này).
Nếu đã đăng nhập thì đơn gắn thêm `user_id` để hiện trong "Vé của tôi" và nhận thông báo. Khách vãng lai
không xem lại được trong app, chỉ nhận vé qua email.

**Hỏi: Server biết push cho ai thế nào?**
Đáp: `SEAT_MAP_CHANGED` gửi cho tất cả (ai cũng có thể đang xem sơ đồ ghế). App tự lọc: chỉ tải lại nếu
đang ở bước chọn ghế của đúng chuyến đó. Thông báo chuyến bay (`FLIGHT_NOTICE`) thì gửi riêng
theo người dùng bằng `PushToUser`.

**Hỏi: Vì sao không viết logic đặt vé bằng C cho "đúng môn lập trình mạng"?**
Đáp: Phần mạng (socket, nhiều client, đóng khung, CRC, push, log) viết bằng C ở gateway. Quy tắc nghiệp
vụ cần transaction và khóa dòng của DB nên đặt ở Go, cạnh DB; gateway không cần sửa khi thêm message mới.

**Hỏi: Có deadlock không khi hai đơn giữ nhiều ghế chéo nhau?**
Đáp (trả lời trung thực): Có thể về lý thuyết, nếu hai transaction khóa các dòng ghế theo thứ tự khác
nhau. Khi đó PostgreSQL tự phát hiện và hủy một transaction; bên bị hủy nhận lỗi 500, đặt lại là được,
không có ghế nào bị bán trùng. Chưa có test riêng cho trường hợp này.

**Hỏi: Thanh toán có thật không?**
Đáp: Mô phỏng theo yêu cầu GV: không nhập thẻ thật/CVV. Server vẫn kiểm Luhn, có thẻ cố tình bị từ chối
để thử luồng lỗi, và ghi mọi lần thử (thành công/thất bại) vào bảng `Payments` để đối soát.

---

## 9. Lệnh kiểm thử

```sh
cd backend
go test ./internal/infra/bridge/...      # unit test, không cần DB

# Test tích hợp (tạo đơn thật) - CHỈ chạy trên DB thử nghiệm đã nạp full_setup.sql:
LTM_TEST_DB_SOURCE="postgresql://user:pass@localhost:5432/ltm_test?sslmode=disable" \
  go test ./internal/infra/bridge/handlers -run Booking -v
#   TestBookingConcurrentSameSeat  8 goroutine tranh 1 ghế -> đúng 1 thắng
#   TestBookingPayFlow             thanh toán, gửi lại không thu lần hai
#   TestBookingHoldExpires         hết 10 phút -> BOOKING_EXPIRED, ghế đặt lại được ngay
```

---

## 10. Chưa làm (bị hỏi thì nói thẳng)

- Cố ý bỏ cho gọn: tra cứu đơn bằng PNR, hủy vé/hoàn tiền, đổi vé, admin báo trễ/hủy/đổi giờ chuyến.
- Làm thủ tục trực tuyến (check-in).
- Chống xử lý trùng theo `req_id` ngay ở gateway (mẫu có ở `echo_server.c`, chưa đưa vào gateway;
  thanh toán chống trùng ở Go bằng PNR).
- Push có xác nhận/phát lại: khách offline không nhận push, nhưng thông báo vẫn lưu trong DB và được
  tải lại khi app kết nối lại.
- Không có chức năng admin (quản lý chuyến, thống kê doanh thu).

---

## 11. Vé của tôi: đi theo code (file : dòng)

Trang "Vé của tôi": [tickets_page.c](../app/src/pages/tickets_page.c). Chỉ xem được **đơn của chính
tài khoản đang đăng nhập**; không có tra cứu PNR, không có hủy đơn. Mọi request đi như mục 3.0, A3 → A9.
Phía Go, handler nằm ở [native_booking.go:55-65](../backend/internal/infra/bridge/handlers/native_booking.go#L55-L65).

#### A. Xem lịch sử vé (`BOOKING_HISTORY` 0x0502, **phải đăng nhập**)

| # | File : dòng | Làm gì |
|---|---|---|
| A1 | [tickets_page.c:139](../app/src/pages/tickets_page.c#L139) `tickets_page_open` | Chưa đăng nhập thì hiện nút "Đăng nhập" và không gửi gì. Đã đăng nhập thì dòng 154 gửi `{}` |
| A2 | [server.go:412](../backend/internal/infra/bridge/server.go#L412) | Route đăng ký `AuthUser`: phiên chưa đăng nhập bị chặn `401` **trước khi** vào handler |
| A3 | [booking_store.go:669](../backend/internal/infra/bridge/handlers/booking_store.go#L669) `History` | Lấy `user_id` **từ phiên trên server**, không lấy từ app, nên không xem được vé của người khác |
| A4 | [tickets_page.c:113](../app/src/pages/tickets_page.c#L113) `on_history_reply` → dòng 92 `append_booking` | Mỗi đơn một thẻ (`ticket_view_booking`); đơn đã thanh toán có nút Gửi lại vé, Tải PDF |

#### B. Gửi lại vé qua email (`TICKET_RESEND` 0x0503)

| # | File : dòng | Làm gì |
|---|---|---|
| B1 | [tickets_page.c:73](../app/src/pages/tickets_page.c#L73) `on_resend_clicked` | Gửi `{pnr, email}` |
| B2 | [ticket_outbox.go:60](../backend/internal/infra/bridge/handlers/ticket_outbox.go#L60) `ResendTicket` | Khóa đơn, chỉ đơn `confirmed` mới gửi lại được. **Chỉ xếp hàng** việc gửi; worker chạy nền sẽ gửi qua `mail_server` C (mục 4.0 C) |
| B3 | [tickets_page.c:61](../app/src/pages/tickets_page.c#L61) `on_resend_reply` | Báo "đã xếp gửi lại" |

Tải PDF ([ticket_export.c:125](../app/src/booking/ticket_export.c#L125)) **không dùng mạng**: app tự vẽ thẻ vé đang hiện ra file PDF.

---

## 12. Thông báo: đi theo code (file : dòng)

Thông báo **chỉ do server tự tạo**, có 2 nguồn, nhưng **cùng một đường đi**: ghi bảng `Notifications`
trong transaction, commit, rồi `pushNotices` đẩy tới người đang online. Không có admin nhập tay.

#### A. Hai nguồn tạo thông báo

| Nguồn | File : dòng | Nội dung |
|---|---|---|
| **Thanh toán thành công** | [booking_store.go:533-546](../backend/internal/infra/bridge/handlers/booking_store.go#L533-L546) trong `Pay`, push ở dòng 562 | "Thanh toán thành công ABC123" (`type = BOOKING_CONFIRMED`), chỉ khách có tài khoản |
| **Chuyến sắp khởi hành** | [flight_notice.go:107](../backend/internal/infra/bridge/handlers/flight_notice.go#L107) `AdvanceFlightStatuses`, chạy mỗi phút từ [main.go:152](../backend/cmd/server/main.go#L152) | Trước giờ bay 40 phút, chuyến sang `Boarding`: báo "sắp khởi hành" (`type = STATUS_CHANGED`). Cất cánh/hạ cánh chỉ đổi trạng thái, **không báo**. Nội dung ở `statusNotice` ([dòng 98](../backend/internal/infra/bridge/handlers/flight_notice.go#L98)) |

`AdvanceFlightStatuses` đổi trạng thái chuyến bằng một câu SQL rồi gọi `notifyFlight`
([dòng 65](../backend/internal/infra/bridge/handlers/flight_notice.go#L65)): **một câu `INSERT … SELECT`**
tạo thông báo cho mọi đơn `confirmed` có chuyến đó. Chạy lại lần hai không tạo trùng vì trạng thái
đã đổi rồi thì không còn dòng nào "thay đổi".

#### B. Đẩy tới đúng người (`FLIGHT_NOTICE` 0x0602)

| # | File : dòng | Làm gì |
|---|---|---|
| B1 | [flight_notice.go:51](../backend/internal/infra/bridge/handlers/flight_notice.go#L51) `pushNotices` | Chạy goroutine nền, với mỗi thông báo gọi `PushUser(user_id, …)` |
| B2 | [main.go:125](../backend/cmd/server/main.go#L125) | Chỗ nối: `deps.Native.PushUser = srv.PushToUser` |
| B3 | [server.go:207](../backend/internal/infra/bridge/server.go#L207) `PushToUser` | Duyệt mọi phiên, tìm phiên của đúng `user_id`. **Kiểm lại phiên trong DB** (dòng 220): đã đăng xuất thì không gửi. Gửi PUSH kèm `conn_id` của phiên đó |
| B4 | gateway → app như mục 3.0 E4 → E6 | [app.c:176](../app/src/core/app.c#L176) nhận ra `PUSH_FLIGHT_NOTICE` |
| B5 | [notify_page.c:174](../app/src/pages/notify_page.c#L174) `notify_on_push` | Hiện toast góc phải, rồi gọi `notify_refresh` để tải lại danh sách và số chưa đọc |

**Khác với `SEAT_MAP_CHANGED`:** sơ đồ ghế thì `Broadcast` cho **mọi** app. Thông báo là tin
riêng tư nên chỉ `PushToUser` cho **chủ đơn**.

#### C. Xem danh sách, đánh dấu đã đọc

| # | File : dòng | Làm gì |
|---|---|---|
| C1 | [notify_page.c:109](../app/src/pages/notify_page.c#L109) `notify_refresh` | Gửi `NOTIFY_LIST` (0x0603). Được gọi khi đăng nhập ([app.c:100](../app/src/core/app.c#L100)), khi có push, và khi mở trang |
| C2 | [flight_notice.go:172](../backend/internal/infra/bridge/handlers/flight_notice.go#L172) `ListNotifications` | Lấy thông báo `WHERE user_id = <từ phiên>`, mới nhất trước, kèm số chưa đọc |
| C3 | [notify_page.c:85](../app/src/pages/notify_page.c#L85) `on_list_reply` | Dựng danh sách, cập nhật số đỏ trên menu |
| C4 | [notify_page.c:136](../app/src/pages/notify_page.c#L136) → [flight_notice.go:197](../backend/internal/infra/bridge/handlers/flight_notice.go#L197) | "Đánh dấu đã đọc" (`NOTIFY_MARK_READ` 0x0604). Câu `UPDATE` có `user_id`, nên không sửa được thông báo của người khác |

**Khách đang offline thì sao?** Push không tới (`PushToUser` trả 0), nhưng thông báo **đã nằm
trong DB**. Lần đăng nhập sau, `notify_refresh` tải về đầy đủ.

**Tóm tắt một câu:** mọi thông báo đều được ghi DB trong cùng transaction với sự kiện gây ra nó.
Sau commit, server mới push riêng tới chủ đơn đang online. Ai offline thì lần đăng nhập sau tự tải.
