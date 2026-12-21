# Luồng chọn ghế, đặt vé và thanh toán mô phỏng

> Phụ trách: Nguyễn Tuấn Anh. Cập nhật 17/12/2026 (thêm khứ hồi).
> Luồng chạy thật qua app GTK4 → C gateway `:9000` → Go `:9100` → PostgreSQL; không có dữ liệu giả ở client.

## 1. Người dùng thấy gì

Từ trang kết quả tìm kiếm, bấm **Chọn chuyến** để vào luồng 5 bước (giống QAirline):

| Bước | Màn hình | Gửi lên server |
|---|---|---|
| 1. Chuyến bay | Giờ đi/đến, thời lượng, máy bay, hạng vé, hành lý ký gửi, phí đổi/hủy, số khách | `SEAT_MAP_GET` |
| 2. Hành khách | Thông tin liên hệ + form từng hành khách (họ, tên, giới tính, ngày sinh, CCCD/hộ chiếu). Thành viên được tự điền từ hồ sơ | `AUTH_PROFILE` (nếu đã đăng nhập) |
| 3. Chọn ghế | Chọn hành khách bên trái, bấm ghế bên phải; có "Chọn tự động". Bấm **Giữ ghế & thanh toán** | `SEAT_MAP_GET`, `BOOKING_CREATE` |
| 4. Thanh toán | Mã đặt chỗ, đồng hồ đếm ngược 10 phút, chọn thẻ thử nghiệm hoặc ví điện tử | `PAYMENT_PAY`, `BOOKING_RELEASE` (khi bấm "Đổi ghế") |
| 5. Hoàn tất | Mã đặt chỗ (PNR), thẻ lên máy bay từng khách (mã vé, ghế), mã giao dịch; nút **Tải vé (PDF)** | — (PDF dựng ở client từ dữ liệu đã nhận) |

Khung **Tóm tắt đặt chỗ** bên phải luôn hiện chuyến bay, giá theo loại khách, ghế đã chọn và tổng tiền. Hàng nút của mỗi bước ("Quay lại", "Tiếp tục"…) được ghim ở đáy cột trái nên luôn nhìn thấy mà không phải cuộn. Trang **Vé của tôi** liệt kê đơn của tài khoản (`BOOKING_HISTORY`); đơn đã thanh toán có nút **Tải vé (PDF)**.

**Tải vé (PDF):** app chụp chính widget vé đang hiển thị (`GtkWidgetPaintable` → render node) và vẽ lên trang PDF bằng cairo, nên file giống hệt vé trên màn hình. Khách chọn nơi lưu (tên mặc định `Ve-<PNR>.pdf`), app mở file sau khi lưu. Code: `app/src/booking/ticket_export.c`.

### Khứ hồi

Ở trang chủ bấm **Khứ hồi** để hiện ô **Ngày về** (tự gợi ý ngày đi + 3 ngày). Sau khi tìm:

1. Trang kết quả hiện dải *"Khứ hồi · Bước 1/2: chọn chuyến ĐI"*. Bấm giá của một chuyến để chọn chuyến đi.
2. App tự tìm chiều ngược lại vào ngày về (`FLIGHT_SEARCH` lần hai, đảo điểm đi/đến). Dải đổi thành *"Bước 2/2: chọn chuyến VỀ"*, có mô tả chuyến đi đã chọn và nút **Đổi chuyến đi**. Chuyến cất cánh trước khi chuyến đi hạ cánh bị khóa.
3. Chọn chuyến về để vào luồng 5 bước như trên, với các khác biệt sau:
   - Bước 1 hiện hai thẻ hành trình, kèm điều kiện vé của từng chặng.
   - Bước 3 có hai tab **Chiều đi / Chiều về** (kèm số ghế đã chọn, vd `2/3 ghế`). Mỗi hành khách có một ghế cho mỗi chặng. Bấm **Giữ ghế & thanh toán** khi chiều về còn thiếu ghế thì app tự chuyển sang tab chiều về.
   - Một `BOOKING_CREATE` giữ ghế của cả hai chặng trong một transaction.
   - Một mã đặt chỗ, một lần thanh toán.
   - Bước 5 chia thẻ lên máy bay thành hai nhóm, chiều đi và chiều về.
   - Tổng tiền = giá chiều đi + giá chiều về, tính theo loại khách ở từng chặng (giống `ticketPrice` của server).

Không cần message mới: FLIGHT_SEARCH vẫn là tìm một chiều, server đã nhận `returnFlightId` / `returnSeatCode` trong `BOOKING_CREATE` từ trước.

Quy tắc khách: người lớn ≥ 12 tuổi (bắt buộc CCCD/hộ chiếu), trẻ em 2–11 tuổi (75% giá), em bé < 2 tuổi (10% giá, ngồi cùng người lớn, không có ghế). Tuổi tính theo **ngày bay**. Khách vãng lai đặt được; nếu đăng nhập thì đơn gắn với tài khoản.

## 2. Mã nguồn

### Client GTK4 (`app/src/booking/`)

| File | Nội dung |
|---|---|
| `booking_flow.h` | API công khai: `booking_page_new`, `booking_start`, `booking_on_seat_map_changed` |
| `booking_steps.h` | Khai báo nội bộ giữa các bước, enum `BookingStep` |
| `booking_draft.h/.c` | `BookingDraft g_booking`: dữ liệu đơn đang đặt (1–2 chặng `leg[]`, ghế `pax[i].seat[chặng]`), tạo payload `BOOKING_CREATE` |
| `booking_flow.c` | Thanh 5 bước, `GtkStack`, khung tóm tắt, nạp `SEAT_MAP_GET`, nhả ghế |
| `step_flight.c` | Bước 1 |
| `step_passengers.c` | Bước 2 + kiểm tra dữ liệu ở client |
| `step_seats.c` | Bước 3: sơ đồ ghế, tab chiều đi/về, chọn tự động, xử lý `SEAT_TAKEN` / `RETURN_SEAT_TAKEN` |
| `step_payment.c` | Bước 4: đồng hồ giữ ghế, thanh toán mô phỏng |
| `step_done.c` | Bước 5 |
| `ticket_view.h/.c` | Vẽ thẻ lên máy bay (dùng chung với `pages/tickets_page.c`) |
| `../pages/flights_page.c` | Kết quả tìm kiếm; khứ hồi chọn hai lượt (chuyến đi rồi chuyến về) rồi gọi `booking_start(đi, về)` |

### Server Go (`backend/internal/infra/bridge/handlers/`)

| File | Nội dung |
|---|---|
| `native_booking.go` | Đăng ký 5 handler, mỗi handler chỉ giải mã JSON rồi gọi store |
| `booking_validate.go` | Kiểu request, kiểm tra dữ liệu thuần (không DB), Luhn, sinh PNR/mã vé |
| `booking_store.go` | Truy vấn DB: giữ ghế, tạo đơn, thanh toán, nhả ghế hết hạn, lịch sử |
| `booking_validate_test.go` | Unit test kiểm tra dữ liệu |
| `booking_store_test.go` | Test tích hợp với PostgreSQL thật (tranh ghế, thanh toán, hết hạn) |

`cmd/server/main.go` gắn `Server.Broadcast` cho store và chạy bộ nhả ghế hết hạn mỗi 30 giây.

## 3. Message

Mã nằm ở `backend/internal/infra/bridge/types.go` và `app/src/net/protocol.h`. Lỗi luôn là `{"message":"MÃ_LỖI[:chi tiết]"}`; app dịch sang tiếng Việt trong `util/format.c`.

| Mã | Tên | Đăng nhập | Request | Response thành công |
|---:|---|---|---|---|
| `0x0301` | `SEAT_MAP_GET` | không | `{flightId}` | `{flight:{…}, rows, columns, fares:[{class,price,checkedBaggageKg,changeFee,cancelFee}], seats:[{code,class,status}], holdMinutes}`; `status` = `available`/`held`/`booked` |
| `0x0302` | `BOOKING_CREATE` | không | `{flightId, returnFlightId?, class, contact:{name,email,phone}, passengers:[{type,lastName,firstName,gender,dateOfBirth,idNumber,seatCode,returnSeatCode?}]}` (hai trường `?` chỉ có khi khứ hồi) | `{bookingId, pnr, status:"pending", holdExpiresAt, holdMinutes, totalAmount, tickets:[…]}` |
| `0x0303` | `BOOKING_RELEASE` | không | `{pnr, email}` | `{pnr, status}` |
| `0x0401` | `PAYMENT_PAY` | không | `{pnr, email, method:"card", testCard}` hoặc `{pnr, email, method:"ewallet", wallet:"momo"\|"zalopay"\|"vnpay"}` | Tóm tắt đơn: `{pnr, status:"confirmed", totalAmount, contact, flight, returnFlight?, tickets:[{ticketCode,passengerName,type,seatCode,class,price,status,flightId}], payment:{method,provider,reference,paidAt}}` |
| `0x0502` | `BOOKING_HISTORY` | có | `{}` | `{data:[tóm tắt đơn]}` |
| `0x0601` | `SEAT_MAP_CHANGED` (push) | — | — | `{event, flightId}` gửi tới mọi client |

| Mã lỗi | Status | Ý nghĩa |
|---|---:|---|
| `SEAT_TAKEN:12A,12B` | 409 | Ghế vừa bị khách khác giữ/đặt |
| `RETURN_SEAT_TAKEN:20C` | 409 | Như trên nhưng ở chặng về (tách mã vì cùng mã ghế có ở cả hai chuyến) |
| `RETURN_SEAT_REQUIRED:n`, `RETURN_SEAT_DUPLICATE:x` | 400 | Thiếu/trùng ghế chiều về |
| `RETURN_FLIGHT_NOT_FOUND` / `INVALID_RETURN_FLIGHT` | 404 / 409 | Không có chuyến về (hoặc không bán hạng đã chọn) / chuyến về không bay ngược hành trình hoặc cất cánh trước khi chuyến đi hạ cánh |
| `SEAT_REQUIRED:n`, `SEAT_DUPLICATE:x`, `SEAT_NOT_FOUND:x`, `SEAT_CLASS_MISMATCH:x` | 400 | Ghế thiếu/trùng/không tồn tại/khác hạng |
| `INVALID_PASSENGER:n:field`, `INVALID_PASSENGERS`, `INVALID_CONTACT`, `INVALID_CLASS` | 400 | Dữ liệu hành khách/liên hệ sai |
| `FLIGHT_NOT_FOUND` / `FLIGHT_CLOSED` | 404 / 409 | Không có chuyến / đã khởi hành hoặc bị hủy |
| `BOOKING_NOT_FOUND` / `BOOKING_EXPIRED` / `BOOKING_CONFIRMED` | 404 / 409 / 409 | PNR + email sai / hết 10 phút giữ ghế / đơn đã thanh toán (không nhả được) |
| `INVALID_CARD`, `INVALID_WALLET`, `INVALID_PAYMENT_METHOD` | 400 | Phương thức thanh toán sai |
| `PAYMENT_DECLINED:CARD_DECLINED` / `PAYMENT_DECLINED:INSUFFICIENT_FUNDS` | 402 | Cổng mô phỏng từ chối; đơn vẫn `pending`, khách chọn cách khác |

## 4. Chống bán trùng ghế và gửi lại

1. **Giữ ghế nguyên tử.** `BOOKING_CREATE` chạy trong một transaction: dọn đơn hết hạn → tạo `Bookings` (`pending`, `hold_expires_at = now() + 10 phút`) → `UPDATE Seats SET status='held' … WHERE status='available'` cho tất cả ghế. PostgreSQL khóa từng dòng ghế; transaction đến sau phải chờ, đọc lại điều kiện, thấy ghế đã `held` nên không cập nhật được → rollback, trả `409 SEAT_TAKEN`. Unique index `uq_tickets_active_seat` là lớp bảo vệ thứ hai. Test `TestBookingConcurrentSameSeat` cho 8 goroutine tranh một ghế và kiểm tra chỉ đúng 1 đơn thành công.
2. **Thời gian thực.** Mỗi lần giữ/nhả/chốt ghế, Go gửi push `SEAT_MAP_CHANGED`. App đang mở bước chọn ghế của chuyến đó tải lại sơ đồ; ghế mình đang chọn mà bị người khác giữ sẽ tự bỏ chọn kèm thông báo.
3. **Hết hạn giữ ghế.** Bộ lập lịch trong `main.go` chạy `ExpireHolds` mỗi 30 giây: đơn `pending` quá hạn → `expired`, vé → `Cancelled`, ghế → `available`. `SEAT_MAP_GET` cũng coi ghế `held` quá hạn là còn trống ngay cả khi bộ lập lịch chưa chạy. App đếm ngược và khóa nút thanh toán khi hết giờ.
4. **Thanh toán idempotent.** `PAYMENT_PAY` khóa dòng `Bookings` (`FOR UPDATE`). Nếu đơn đã `confirmed`, server trả lại kết quả cũ và không ghi thêm `Payments`. Khi mất phản hồi, app nhắc người dùng bấm lại để biết kết quả; tiền không bị thu hai lần (`TestBookingPayFlow`).
5. **Thanh toán mô phỏng.** Theo ghi chú của GV, app không có ô nhập số thẻ/CVV. Người dùng chọn thẻ thử nghiệm; server vẫn kiểm tra Luhn:

| Thẻ thử | Kết quả |
|---|---|
| `4242 4242 4242 4242`, `5555 5555 5555 4444` | Thành công |
| `4000 0000 0000 0002` | `CARD_DECLINED` |
| `4000 0000 0000 9995` | `INSUFFICIENT_FUNDS` |

Ví MoMo/ZaloPay/VNPay mô phỏng luôn thành công. Mỗi lần thử được ghi vào `Payments` (`succeeded`/`failed`) để làm thống kê doanh thu sau này. Log bridge che `idNumber`, `testCard`, `sessionId`.

## 5. Chạy và kiểm thử

```sh
cd backend
./db/apply_migrations.sh                       # áp migration còn thiếu (cần tới 000007)
go test ./internal/infra/bridge/...            # unit test, không cần DB

# Test tích hợp trên DB THỬ NGHIỆM đã nạp full_setup.sql (test tạo/hủy đơn thật):
LTM_TEST_DB_SOURCE="postgresql://user:pass@localhost:5432/ltm_test?sslmode=disable" \
  go test ./internal/infra/bridge/handlers -run Booking -v
```

Chuẩn bị DB và chạy ba tiến trình theo [CHAY-HE-THONG.md](CHAY-HE-THONG.md).

Kịch bản demo tranh ghế: mở hai app, cùng chọn một chuyến và cùng một ghế. App A bấm **Giữ ghế & thanh toán** trước; ghế trên app B đổi sang màu vàng "khách khác đang giữ" và bị bỏ chọn. Nếu B bấm cùng lúc, B nhận thông báo `SEAT_TAKEN` và sơ đồ tải lại.

`full_setup.sql` trước đây thiếu bảng `Sessions` và `LoginAttempts` nên đăng nhập native lỗi trên DB tạo bằng file này; đã bổ sung.

## 6. Tiến độ phần mở rộng

- [x] Tải vé điện tử về máy dạng PDF, ở bước Hoàn tất và trang Vé của tôi (01/12/2026).
- [x] Ghim hàng nút "Tiếp tục" ở đáy mỗi bước đặt vé, nút bị khóa vẫn nhìn thấy (01/12/2026).
- [x] Đặt vé khứ hồi; chọn ghế cho từng chặng (17/12/2026).
- [x] Gửi vé (HTML + PDF có QR) tới email liên hệ sau khi thanh toán, qua SMTP client viết bằng C; cách bật: [CHAY-HE-THONG.md](CHAY-HE-THONG.md) mục 2.1 (19/12/2026).
- [x] Tra cứu đơn bằng PNR + email khi chưa đăng nhập; tab "Quản lý đặt vé" ở trang chủ mở trang này (19/12/2026).
- [ ] Làm thủ tục trực tuyến (check-in). Tab "Làm thủ tục" ở trang chủ đang tắt chờ phần này.
- [x] Hủy đơn đã thanh toán, hoàn tiền mô phỏng (19/12/2026).
- [x] Thông báo thay đổi chuyến bay, trạng thái chuyến tự đổi theo giờ (19/12/2026).
- [ ] Đổi vé; hủy riêng từng hành khách hoặc từng chặng (hiện hủy cả đơn).

## 7. Quản lý đơn và thông báo chuyến bay

Mã nguồn Go: `handlers/booking_manage.go` (tra cứu, hủy), `handlers/flight_notice.go` (thông báo, sự cố, trạng thái). App: `pages/tickets_page.c`, `pages/notify_page.c`. Payload ở [BRIDGE-PROTOCOL.md](BRIDGE-PROTOCOL.md) mục 4.1.

**Hủy đơn.** App gửi `BOOKING_CANCEL` với `preview:true` để lấy số tiền, hiện hộp xác nhận, người dùng đồng ý mới gửi lần hai. Quy tắc:

- Phí mỗi vé là `FlightFares.cancel_fee` (con số khách thấy ở bước 1), không vượt quá giá vé. Chuyến do hãng hủy thì phí bằng 0.
- Có chặng đã khởi hành → 409 `FLIGHT_DEPARTED`. Đơn chưa thanh toán → 409 `BOOKING_NOT_CONFIRMED`.
- Ghế được bán lại ngay. Bảng `Payments` thêm một dòng `refunded`; dòng `succeeded` cũ giữ nguyên để đối soát. Gửi lại yêu cầu hủy không hoàn tiền lần hai.

**Báo sự cố.** Đăng nhập tài khoản admin, mở trang **Thông báo**, dùng form "báo sự cố chuyến bay". Server đổi giờ/trạng thái chuyến, ghi `FlightStatusHistory`, tạo `Notifications` cho mọi đơn đã thanh toán và xếp SMS mô phỏng (gồm cả khách vãng lai), tất cả trong một transaction, rồi mới push. Chuyến bị hủy trong lúc khách đang giữ ghế thì `PAYMENT_PAY` trả `FLIGHT_CLOSED`, không thu tiền.

**Trạng thái tự động.** Mỗi phút server chuyển chuyến sang `Boarding` (trước giờ bay 40 phút), `Takeoff`, `Landed`. Sự kiện cất/hạ cánh đã qua hơn 10 phút (server vừa bật lại) chỉ cập nhật trạng thái, không gửi thông báo.

**Kịch bản demo:** mở hai app, một app đăng nhập khách có vé (số hiệu chuyến nằm trên thẻ vé), một app đăng nhập admin.

1. Admin báo trễ 60 phút: app của khách hiện thẻ nổi ngay, menu đổi thành "Thông báo (1)".
2. Tắt C gateway (Ctrl+C). App của khách mất kết nối. Bật lại gateway, admin báo sự cố tiếp: khách tự nối lại trong khoảng 5 giây và thấy đủ tin.
3. Muốn thấy rõ tin bị lỡ vẫn về: chạy gateway thứ hai (`./bin/bridge_gateway 9001 127.0.0.1 9100`) cho app admin (`LTM_SERVER_PORT=9001`), tắt gateway 9000, admin báo sự cố, rồi bật lại gateway 9000.

Test tích hợp: `flight_notice_test.go`, chạy cùng lệnh `LTM_TEST_DB_SOURCE=…` ở mục 5 nhưng bỏ `-run Booking`.
