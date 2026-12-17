-- =====================================================================
-- seed_flights_cuoi_nam.sql — lịch bay dày từ hôm nay đến hết 31/12/2026,
-- mỗi chuyến có sẵn một lượng ghế đã được đặt và thanh toán.
--
--   psql "$DB_SOURCE" -v ON_ERROR_STOP=1 -f db/seed_flights_cuoi_nam.sql
--
-- Chạy được trên DB đang dùng (KHÔNG xóa dữ liệu cũ) và chạy lại nhiều lần vẫn an toàn:
--   * Chuyến bay có số hiệu "<mã>-MMDD" đã tồn tại thì bỏ qua (ON CONFLICT DO NOTHING).
--   * Tỉ lệ lấp đầy mỗi chuyến tính từ hash số hiệu nên cố định giữa các lần chạy; lần
--     chạy sau chỉ đặt thêm phần còn thiếu so với mục tiêu, không đặt chồng.
--
-- Ý tưởng:
--   1. _routes: bảng lịch bay mẫu cho một ngày (20 chuyến, 6 sân bay, 4 hãng, cả hai chiều để thử khứ hồi).
--   2. Sinh Flights + FlightFares + Seats cho mỗi ngày trong khoảng [hôm nay, NGÀY CUỐI].
--   3. Với mọi chuyến chưa bay: chọn ngẫu nhiên ghế trống tới tỉ lệ mục tiêu, gom các ghế
--      cùng hàng, cùng phía lối đi (A-C hoặc D-F) thành một đơn (1-3 khách ngồi cạnh nhau),
--      rồi ghi Bookings 'confirmed' + Tickets + TicketOwnerSnapshots + Payments 'succeeded'
--      và đổi ghế sang 'booked'. Đơn seed là khách vãng lai (user_id NULL) nên không làm
--      đầy trang "Vé của tôi" của các tài khoản mẫu, và không có TicketOutbox nên worker
--      không gửi email vé cho chúng.
--
-- Đổi NGÀY CUỐI ở bảng _seed_range bên dưới nếu muốn sinh lịch xa hơn.
-- =====================================================================

BEGIN;

-- Khoảng ngày cần có lịch bay (giờ Việt Nam).
CREATE TEMP TABLE _seed_range ON COMMIT DROP AS
SELECT (now() AT TIME ZONE 'Asia/Ho_Chi_Minh')::date AS first_day,
       DATE '2026-12-31'                             AS last_day;

-- ---------- 1. Lịch bay mẫu của một ngày ----------
-- dhour/dmin: giờ cất cánh (giờ Việt Nam); dur_min: thời gian bay; price: giá phổ thông (VND).
-- 20 chuyến/ngày (khoảng 300 chuyến tới cuối năm), lấy từ 21 tuyến của full_setup.sql (cùng số hiệu,
-- cùng giờ) và bổ sung chiều về cho các tuyến chỉ có một chiều.
CREATE TEMP TABLE _routes (
  airline_code TEXT, num TEXT, aircraft TEXT,
  dep_code TEXT, arr_code TEXT,
  dhour INT, dmin INT, dur_min INT, price INT
) ON COMMIT DROP;

INSERT INTO _routes VALUES
  -- Hà Nội <-> TP.HCM: đủ 4 hãng mỗi chiều để demo so sánh giá/thời gian bay
  ('VN','VN201','Airbus A321','HAN','SGN',  6, 0,125,1850000),
  ('VJ','VJ301','Airbus A320','HAN','SGN',  7,15,130,1250000),
  ('QH','QH401','Boeing 787', 'HAN','SGN',  9, 0,125,1600000),
  ('BL','BL501','Airbus A320','HAN','SGN', 12,45,135,1150000),
  ('VN','VN202','Airbus A321','SGN','HAN',  8, 0,125,1900000),
  ('VJ','VJ302','Airbus A320','SGN','HAN', 10,30,130,1100000),
  ('QH','QH402','Boeing 787', 'SGN','HAN', 16, 0,125,1700000),
  ('BL','BL502','Airbus A320','SGN','HAN', 20,15,135,1050000),
  -- Hà Nội <-> Đà Nẵng
  ('VN','VN160','Airbus A321','HAN','DAD',  7, 0, 80,1250000),
  ('VJ','VJ320','Airbus A320','HAN','DAD', 11, 0, 85, 790000),
  ('VJ','VJ321','Airbus A320','DAD','HAN', 13, 0, 85, 820000),
  ('VN','VN161','Airbus A321','DAD','HAN', 18, 0, 80,1300000),
  -- TP.HCM <-> Đà Nẵng
  ('VN','VN130','Airbus A321','SGN','DAD',  9, 0, 85,1150000),
  ('VN','VN131','Airbus A321','DAD','SGN', 11, 0, 85,1150000),
  -- TP.HCM <-> Phú Quốc
  ('VJ','VJ350','Airbus A320','SGN','PQC',  8,30, 60, 690000),
  ('VJ','VJ351','Airbus A320','PQC','SGN', 10,30, 60, 680000),
  -- Hà Nội <-> Phú Quốc
  ('VN','VN170','Airbus A321','HAN','PQC',  8, 0,130,2300000),
  ('VN','VN171','Airbus A321','PQC','HAN', 12, 0,130,2350000),
  -- TP.HCM <-> Nha Trang
  ('VN','VN140','Airbus A321','SGN','CXR', 10, 0, 65, 950000),
  ('VJ','VJ340','Airbus A320','CXR','SGN', 12, 0, 65, 620000);

-- ---------- 2. Chuyến bay, giá vé, sơ đồ ghế ----------
-- Chuyến bay mới tạo trong lần chạy này (để chỉ thêm giá vé/ghế cho chúng).
CREATE TEMP TABLE _new_flights (flight_id BIGINT PRIMARY KEY, num TEXT) ON COMMIT DROP;

WITH ins AS (
  INSERT INTO Flights (flight_number, airline_id, aircraft_type, departure_city, arrival_city,
                       departure_airport, arrival_airport, departure_time, arrival_time, status)
  SELECT r.num || '-' || to_char(d.day, 'MMDD'),
         a.airline_id, r.aircraft, da.city, aa.city, da.name, aa.name,
         (d.day + make_interval(hours => r.dhour, mins => r.dmin)) AT TIME ZONE 'Asia/Ho_Chi_Minh',
         (d.day + make_interval(hours => r.dhour, mins => r.dmin + r.dur_min)) AT TIME ZONE 'Asia/Ho_Chi_Minh',
         'On Time'
  FROM _routes r
    JOIN Airlines a  ON a.code  = r.airline_code
    JOIN Airports da ON da.code = r.dep_code
    JOIN Airports aa ON aa.code = r.arr_code
    CROSS JOIN _seed_range sr
    CROSS JOIN LATERAL generate_series(sr.first_day::timestamp, sr.last_day::timestamp, interval '1 day') AS d(day)
  ON CONFLICT (flight_number) DO NOTHING
  RETURNING flight_id, flight_number
)
INSERT INTO _new_flights SELECT flight_id, split_part(flight_number, '-', 1) FROM ins;

-- Giá theo hạng giống full_setup.sql: thương gia = 2x phổ thông, hạng nhất = 3x.
-- Hàng 1 là hạng nhất (6 ghế), hàng 2-4 thương gia (18 ghế), còn lại phổ thông.
INSERT INTO FlightFares (flight_id, class, price, seats_total, checked_baggage_kg, change_fee, cancel_fee)
SELECT nf.flight_id, c.class, r.price * c.mult, (c.rows_count) * f.total_seats_column, c.bag, c.change_fee, c.cancel_fee
FROM _new_flights nf
  JOIN Flights f ON f.flight_id = nf.flight_id
  JOIN _routes r ON r.num = nf.num
  CROSS JOIN LATERAL (VALUES
    ('economy'::flight_class,    1, f.total_seats_row - 4, 20, 860000, 860000),
    ('business'::flight_class,   2, 3,                     30, 360000, 360000),
    ('firstClass'::flight_class, 3, 1,                     40,      0,      0)
  ) AS c(class, mult, rows_count, bag, change_fee, cancel_fee);

INSERT INTO Seats (flight_id, seat_code, class)
SELECT f.flight_id,
       row_no || chr(64 + col_no),
       CASE WHEN row_no = 1 THEN 'firstClass'::flight_class
            WHEN row_no <= 4 THEN 'business'::flight_class ELSE 'economy'::flight_class END
FROM _new_flights nf
  JOIN Flights f ON f.flight_id = nf.flight_id
  CROSS JOIN LATERAL generate_series(1, f.total_seats_row) AS row_no
  CROSS JOIN LATERAL generate_series(1, f.total_seats_column) AS col_no;

-- ---------- 3. Tỉ lệ lấp đầy mục tiêu của từng chuyến chưa bay ----------
-- h: số 0..999 cố định theo số hiệu chuyến (hashtext), để lần chạy sau ra cùng mục tiêu.
-- Gốc 30%-70%; +12% cuối tuần và dịp Giáng sinh/cuối năm; +8% giờ cao điểm sáng/chiều;
-- -10% chuyến đêm; khoảng 1/20 chuyến gần kín (96%) để thử trường hợp hết ghế.
CREATE TEMP TABLE _load ON COMMIT DROP AS
SELECT flight_id,
       CASE WHEN h % 20 = 0 THEN 0.96
            ELSE LEAST(0.93, GREATEST(0.25,
                   0.30 + 0.40 * h / 1000.0
                   + CASE WHEN extract(isodow FROM dep) IN (5, 6, 7)
                            OR to_char(dep, 'MMDD') IN ('1224', '1225', '1230', '1231') THEN 0.12 ELSE 0 END
                   + CASE WHEN extract(hour FROM dep) BETWEEN 6 AND 9
                            OR extract(hour FROM dep) BETWEEN 17 AND 20 THEN 0.08 ELSE 0 END
                   - CASE WHEN extract(hour FROM dep) >= 21 OR extract(hour FROM dep) < 6 THEN 0.10 ELSE 0 END))
       END AS load
FROM (
  SELECT flight_id,
         departure_time AT TIME ZONE 'Asia/Ho_Chi_Minh' AS dep,
         (hashtext(flight_number) & 2147483647) % 1000   AS h
  FROM Flights
  WHERE departure_time > now() AND status <> 'Cancelled'
) x;

-- Số ghế còn cần đặt thêm cho từng (chuyến, hạng): mục tiêu trừ số ghế đã giữ/đặt.
-- Hạng thương gia/hạng nhất thường vắng hơn nên lấy 70% tỉ lệ của chuyến.
CREATE TEMP TABLE _target ON COMMIT DROP AS
SELECT s.flight_id, s.class,
       ceil(count(*) * l.load * CASE WHEN s.class = 'economy' THEN 1 ELSE 0.7 END)::int
         - count(*) FILTER (WHERE s.status <> 'available') AS want
FROM Seats s JOIN _load l ON l.flight_id = s.flight_id
GROUP BY s.flight_id, s.class, l.load;

DELETE FROM _target WHERE want <= 0;

-- Chọn ngẫu nhiên đúng "want" ghế trống của mỗi (chuyến, hạng).
CREATE TEMP TABLE _picked ON COMMIT DROP AS
SELECT p.seat_id, p.flight_id, p.seat_code, p.class,
       substring(p.seat_code FROM '^[0-9]+')::int AS row_no,
       right(p.seat_code, 1) <= 'C'               AS left_side
FROM (
  SELECT s.seat_id, s.flight_id, s.seat_code, s.class,
         row_number() OVER (PARTITION BY s.flight_id, s.class ORDER BY random()) AS rn
  FROM Seats s JOIN _target t ON t.flight_id = s.flight_id AND t.class = s.class
  WHERE s.status = 'available'
) p
JOIN _target t ON t.flight_id = p.flight_id AND t.class = p.class
WHERE p.rn <= t.want;

ANALYZE _target;
ANALYZE _picked;

-- ---------- 4. Gom ghế thành đơn ----------
-- Ghế cùng chuyến, cùng hàng, cùng phía lối đi = một đơn (1-3 khách đi cùng nhau).
-- booking_id lấy trước từ sequence của cột identity để nối đơn với vé mà không cần RETURNING.
CREATE TEMP TABLE _groups ON COMMIT DROP AS
SELECT g.*,
       row_number() OVER (ORDER BY g.flight_id, g.row_no, g.left_side) AS gid,
       nextval(pg_get_serial_sequence('bookings', 'booking_id'))        AS booking_id,
       (random() * 1000000)::int                                        AS r_family,  -- họ chung của gia đình
       (random() * 1000000)::int                                        AS r_given,   -- tên gốc của đơn
       random()                                                         AS r_pay      -- chọn phương thức thanh toán
FROM (
  SELECT flight_id, row_no, left_side, count(*) AS n
  FROM _picked GROUP BY flight_id, row_no, left_side
) g;

ANALYZE _groups;

-- Mã đặt chỗ: cùng bảng chữ cái với Go (bỏ 0/O, 1/I). Nhân với số lẻ 3^18 theo modulo 2^30
-- là song ánh nên các mã sinh ra không trùng nhau; mã đã có trong DB thì bị loại.
CREATE FUNCTION pg_temp.pnr_of(x BIGINT) RETURNS TEXT AS $$
  SELECT string_agg(substr('ABCDEFGHJKLMNPQRSTUVWXYZ23456789', ((x >> (5 * k)) & 31)::int + 1, 1), '' ORDER BY k DESC)
  FROM generate_series(0, 5) AS k
$$ LANGUAGE sql IMMUTABLE;

CREATE TEMP TABLE _pnr ON COMMIT DROP AS
SELECT row_number() OVER (ORDER BY c.n) AS gid, c.code
FROM (
  SELECT n, pg_temp.pnr_of((n * 387420489 + o.off) % 1073741824) AS code
  FROM (SELECT (random() * 1073741823)::bigint AS off) o,
       generate_series(1::bigint, (SELECT count(*) FROM _groups) + 1000) AS n
) c
WHERE NOT EXISTS (SELECT 1 FROM Bookings b WHERE b.pnr = c.code);

-- ---------- 5. Hành khách ----------
-- Tên tiếng Việt; cột *_a là bản không dấu dùng để tạo email liên hệ.
CREATE TEMP TABLE _names ON COMMIT DROP AS
SELECT ARRAY['Nguyễn','Trần','Lê','Phạm','Hoàng','Huỳnh','Phan','Vũ','Võ','Đặng','Bùi','Đỗ','Hồ','Ngô','Dương','Lý'] AS ho,
       ARRAY['nguyen','tran','le','pham','hoang','huynh','phan','vu','vo','dang','bui','do','ho','ngo','duong','ly'] AS ho_a,
       ARRAY['Văn An','Minh Khoa','Đức Huy','Quốc Bảo','Thành Long','Hoàng Nam','Gia Huy','Tuấn Anh',
             'Minh Quân','Đức Thắng','Văn Hùng','Hữu Phước','Công Danh','Trọng Nghĩa','Anh Dũng','Quang Vinh'] AS nam,
       ARRAY['an','khoa','huy','bao','long','nam','huy','anh','quan','thang','hung','phuoc','danh','nghia','dung','vinh'] AS nam_a,
       ARRAY['Thị Lan','Ngọc Anh','Thu Hà','Minh Thư','Thanh Hương','Bảo Ngọc','Phương Linh','Thị Mai',
             'Khánh Vy','Hồng Nhung','Thùy Dung','Mỹ Duyên','Hải Yến','Kim Ngân','Thanh Trúc','Diệu Linh'] AS nu,
       ARRAY['lan','anh','ha','thu','huong','ngoc','linh','mai','vy','nhung','dung','duyen','yen','ngan','truc','linh'] AS nu_a;

-- Mỗi ghế đã chọn là một hành khách. idx = thứ tự trong đơn (khách 1 là người liên hệ, luôn là người lớn).
-- Khách thứ 2 trở đi: 60% cùng họ (gia đình), 25% là trẻ em 3-10 tuổi (giá 75%).
CREATE TEMP TABLE _pax ON COMMIT DROP AS
SELECT q.*,
       CASE WHEN q.is_child THEN q.dep_date - make_interval(years => 3 + (q.r_age % 8), days => q.r_age % 300)
            ELSE q.dep_date - make_interval(years => 22 + (q.r_age % 45), days => q.r_age % 360) END::date AS dob
FROM (
  SELECT p.seat_id, p.flight_id, p.seat_code, p.class, g.gid, g.booking_id,
         row_number() OVER (PARTITION BY g.gid ORDER BY p.seat_code) AS idx,
         CASE WHEN row_number() OVER (PARTITION BY g.gid ORDER BY p.seat_code) = 1 OR random() < 0.6
              THEN g.r_family ELSE (random() * 1000000)::int END     AS r_ho,
         -- Cách nhau 5 vị trí trong danh sách 16 tên nên 3 khách cùng đơn không trùng tên.
         (g.r_given + 5 * row_number() OVER (PARTITION BY g.gid ORDER BY p.seat_code))::int AS r_ten,
         random() < 0.5                                              AS male,
         row_number() OVER (PARTITION BY g.gid ORDER BY p.seat_code) > 1 AND random() < 0.25 AS is_child,
         (random() * 1000000)::int                                   AS r_age,
         (f.departure_time AT TIME ZONE 'Asia/Ho_Chi_Minh')::date    AS dep_date
  FROM _picked p
    JOIN _groups g ON g.flight_id = p.flight_id AND g.row_no = p.row_no AND g.left_side = p.left_side
    JOIN Flights f ON f.flight_id = p.flight_id
) q;

-- Họ tên đầy đủ và giá vé của từng khách; ticket_id lấy trước từ sequence như booking_id.
CREATE TEMP TABLE _pax_full ON COMMIT DROP AS
SELECT x.*,
       nextval(pg_get_serial_sequence('tickets', 'ticket_id')) AS ticket_id,
       (ff.price * CASE WHEN x.is_child THEN 75 ELSE 100 END / 100)::int AS price
FROM (
  SELECT p.*,
         n.ho[1 + p.r_ho % 16]                                            AS last_name,
         n.ho_a[1 + p.r_ho % 16]                                          AS last_a,
         CASE WHEN p.male THEN n.nam[1 + p.r_ten % 16]   ELSE n.nu[1 + p.r_ten % 16]   END AS first_name,
         CASE WHEN p.male THEN n.nam_a[1 + p.r_ten % 16] ELSE n.nu_a[1 + p.r_ten % 16] END AS first_a
  FROM _pax p CROSS JOIN _names n
) x
JOIN FlightFares ff ON ff.flight_id = x.flight_id AND ff.class = x.class;

-- Bảng tạm không được autovacuum thu thống kê; ANALYZE để các phép join dưới đây dùng hash join.
ANALYZE _groups;
ANALYZE _pnr;
ANALYZE _pax_full;

-- Tổng tiền mỗi đơn, tính một lần bằng GROUP BY (tránh truy vấn con lặp theo từng đơn).
CREATE TEMP TABLE _totals ON COMMIT DROP AS
SELECT gid, sum(price)::int AS total FROM _pax_full GROUP BY gid;

-- ---------- 6. Ghi đơn, vé, thanh toán ----------
-- Thời điểm đặt: rải trong 30 ngày qua (mọi chuyến được seed đều chưa bay nên luôn trước giờ bay).
INSERT INTO Bookings (booking_id, pnr, user_id, contact_name, contact_email, contact_phone, trip_type,
                      departure_flight_id, status, total_amount, created_at, updated_at)
SELECT g.booking_id, pn.code, NULL,
       c.last_name || ' ' || c.first_name,
       c.first_a || '.' || c.last_a || (g.gid % 997) || '@example.com',
       '09' || lpad(((g.gid * 7919) % 100000000)::text, 8, '0'),
       'oneWay', g.flight_id, 'confirmed',
       tt.total,
       ts.created_at, ts.created_at
FROM _groups g
  JOIN _pnr pn ON pn.gid = g.gid
  JOIN _totals tt ON tt.gid = g.gid
  JOIN _pax_full c ON c.gid = g.gid AND c.idx = 1
  CROSS JOIN LATERAL (
    SELECT now() - make_interval(days => (g.gid % 30)::int, mins => (5 + (g.gid * 37) % 1440)::int) AS created_at
  ) ts;

INSERT INTO Tickets (ticket_id, ticket_code, seat_id, flight_class, price, status, booking_id, flight_id, created_at, updated_at)
SELECT p.ticket_id,
       a.ticket_prefix || lpad(nextval('ticket_number_seq')::text, 10, '0'),
       p.seat_id, p.class, p.price, 'Active', p.booking_id, p.flight_id, b.created_at, b.created_at
FROM _pax_full p
  JOIN Bookings b ON b.booking_id = p.booking_id
  JOIN Flights f  ON f.flight_id = p.flight_id
  JOIN Airlines a ON a.airline_id = f.airline_id
ORDER BY p.ticket_id;

-- Người lớn có số CCCD 12 chữ số (giống luồng đặt vé thật); trẻ em không bắt buộc.
INSERT INTO TicketOwnerSnapshots (ticket_id, first_name, last_name, gender, date_of_birth, identification_number)
SELECT ticket_id, first_name, last_name,
       CASE WHEN male THEN 'Male'::gender_type ELSE 'Female'::gender_type END,
       dob,
       CASE WHEN is_child THEN NULL
            ELSE '0' || lpad(((ticket_id * 104729) % 100000000000)::text, 11, '0') END
FROM _pax_full;

UPDATE Seats s SET status = 'booked', held_until = NULL, held_by_booking = NULL
FROM _picked p WHERE p.seat_id = s.seat_id;

-- Định dạng provider/provider_ref giống Go (booking_validate.go): 60% thẻ thử, còn lại ví điện tử.
INSERT INTO Payments (booking_id, method, provider, provider_ref, amount, status, created_at)
SELECT b.booking_id,
       CASE WHEN g.r_pay < 0.6 THEN 'card'::payment_method ELSE 'ewallet'::payment_method END,
       CASE WHEN g.r_pay < 0.4  THEN 'mock-card *4242'
            WHEN g.r_pay < 0.6  THEN 'mock-card *4444'
            WHEN g.r_pay < 0.75 THEN 'mock-momo'
            WHEN g.r_pay < 0.88 THEN 'mock-zalopay'
            ELSE 'mock-vnpay' END,
       'MOCK-' || upper(substr(md5(b.pnr || b.booking_id), 1, 10)),
       b.total_amount, 'succeeded', b.created_at + interval '2 minutes'
FROM _groups g JOIN Bookings b ON b.booking_id = g.booking_id;

-- ---------- 7. Tóm tắt ----------
SELECT (SELECT count(*) FROM _new_flights)                         AS chuyen_moi,
       (SELECT count(*) FROM _load)                                AS chuyen_chua_bay,
       (SELECT count(*) FROM _groups)                              AS don_moi,
       (SELECT count(*) FROM _pax_full)                            AS ve_moi,
       (SELECT min(departure_time AT TIME ZONE 'Asia/Ho_Chi_Minh')::date FROM Flights f JOIN _load USING (flight_id)) AS tu_ngay,
       (SELECT max(departure_time AT TIME ZONE 'Asia/Ho_Chi_Minh')::date FROM Flights f JOIN _load USING (flight_id)) AS den_ngay;

COMMIT;

-- Cập nhật thống kê cho bộ lập kế hoạch truy vấn sau khi thêm nhiều dòng.
ANALYZE Flights;
ANALYZE Seats;
ANALYZE Tickets;
ANALYZE Bookings;
