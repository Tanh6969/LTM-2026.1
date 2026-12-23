# Hệ thống đặt vé máy bay qua socket TCP — Nhóm 7

Đề tài 8 môn Lập trình mạng: ứng dụng desktop đặt vé máy bay, client và server TCP viết bằng C, nghiệp vụ bằng Go, dữ liệu trên PostgreSQL.

```text
Ứng dụng GTK4 (app/)  ──TCP :9000, frame 32 byte──►  C gateway (backend/netcore/)
                                                       │ bridge :9100, frame 24 byte
                                                       ▼
                                                   Go (backend/) ──► PostgreSQL
```

## Thư mục

| Thư mục | Nội dung | Còn dùng khi chạy? |
|---|---|---|
| [`app/`](app/) | **Ứng dụng desktop GTK4 + C** (sản phẩm chính): trang chủ, tìm kiếm/so sánh, đặt vé, vé của tôi, tài khoản | Có |
| [`backend/`](backend/) | Server Go (nghiệp vụ, DB) + `netcore/` (C gateway, giao thức) | Có |
| [`docs/`](docs/) | Tài liệu: chạy hệ thống, giao thức, cơ chế mạng, luồng đặt vé, ôn bảo vệ | — |
| [`web/`](web/) | Dự án web QAirline gốc (React/Vite, môn Phát triển ứng dụng web). **Chỉ để tham khảo** bố cục và luồng màn hình khi làm app | Không |

## Bắt đầu

1. Database và server Go + C gateway: [docs/CHAY-HE-THONG.md](docs/CHAY-HE-THONG.md)
2. Build và chạy app: [app/README.md](app/README.md) (hoặc `run-desktop.bat` sau khi đã build)
3. Giao thức: [docs/BRIDGE-PROTOCOL.md](docs/BRIDGE-PROTOCOL.md); luồng đặt vé: [docs/LUONG-DAT-VE.md](docs/LUONG-DAT-VE.md)

## Tài liệu

| File | Dùng khi |
|---|---|
| [CHAY-HE-THONG.md](docs/CHAY-HE-THONG.md) | Cài DB, chạy Go + gateway + app, bật gửi email |
| [BRIDGE-PROTOCOL.md](docs/BRIDGE-PROTOCOL.md) | Khung 24 byte gateway ⇄ Go, bảng mã thông điệp, mã lỗi |
| [CO-CHE-MANG.md](docs/CO-CHE-MANG.md) | Cơ chế mạng đang chạy (luồng, select/poll, khung 32 byte, log), đối chiếu bài giảng |
| [HOC-CODE-GIAO-VAN.md](docs/HOC-CODE-GIAO-VAN.md) | Mỗi người cần đọc file nào ở tầng giao vận |
| [LUONG-DAT-VE.md](docs/LUONG-DAT-VE.md) | Chọn ghế, đặt vé, thanh toán, vé của tôi, thông báo |
| [BAO-VE-DAT-VE.md](docs/BAO-VE-DAT-VE.md) | Ôn bảo vệ phần đặt vé, đi theo code từng dòng |

## Chức năng và phân công

| # | Chức năng | Trạng thái | Phụ trách |
|---:|---|---|---|
| 1 | Kết nối client–server bằng socket | Xong: app C ⇄ gateway C (khung 32 byte, CRC) ⇄ Go | Cả hai |
| 2–3 | Đăng nhập, đăng ký | Xong, có nối lại phiên | Đức Hiếu |
| 4–5 | Tìm kiếm, lọc chuyến bay | Xong | Đức Hiếu |
| 6 | So sánh giá và thời gian bay giữa các hãng | Xong | Đức Hiếu |
| 7–9 | Admin: quản lý, thống kê, giám sát | Không làm | — |
| 10 | Ghi log message gửi/nhận | Xong, ở cả gateway C và Go | Tuấn Anh |
| 11–12 | Chọn ghế, đặt vé, thanh toán mô phỏng | Xong: giữ ghế 10 phút, chống bán trùng, khứ hồi | Tuấn Anh |
| 13 | Mã vé điện tử, gửi qua mail | Xong: PDF có QR, SMTP viết bằng C | Đức Hiếu |
| 14 | Quản lý vé | Xem vé của tài khoản, tải PDF, gửi lại vé. Không có hủy/đổi vé | Tuấn Anh |
| 15 | Thông báo | Push "thanh toán thành công" và "chuyến sắp khởi hành" | Tuấn Anh |
| 16 | Giao diện | GTK4 + C | Cả hai |

Thành viên: Nguyễn Tuấn Anh (20235650), Nguyễn Đức Hiếu (20235712).
