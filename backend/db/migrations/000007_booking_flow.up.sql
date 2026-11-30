-- 000007: chỉ mục cho luồng giữ ghế / đặt vé (bộ nhả ghế hết hạn chạy mỗi 30 giây)
CREATE INDEX IF NOT EXISTS idx_bookings_pending_hold ON Bookings (hold_expires_at) WHERE status = 'pending';
CREATE INDEX IF NOT EXISTS idx_seats_held_by_booking ON Seats (held_by_booking) WHERE held_by_booking IS NOT NULL;
