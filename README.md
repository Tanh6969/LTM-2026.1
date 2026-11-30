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
| [`docs/`](docs/) | Tài liệu kiến trúc, giao thức, phân công, hướng dẫn chạy | — |
| [`web/`](web/) | Dự án web QAirline cũ (React/Vite, môn Phát triển ứng dụng web). **Chỉ để tham khảo** bố cục và luồng màn hình khi làm app | Không |
| `TCP server demo/` | Ví dụ socket để học, không phải server chính | Không |

## Bắt đầu

1. Database và server Go + C gateway: [docs/CHAY-HE-THONG.md](docs/CHAY-HE-THONG.md)
2. Build và chạy app: [app/README.md](app/README.md) (hoặc `run-desktop.bat` sau khi đã build)
3. Giao thức: [docs/BRIDGE-PROTOCOL.md](docs/BRIDGE-PROTOCOL.md); luồng đặt vé: [docs/LUONG-DAT-VE.md](docs/LUONG-DAT-VE.md)
