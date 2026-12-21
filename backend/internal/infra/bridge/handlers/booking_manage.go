package handlers

// booking_manage.go: quan ly don da dat (Tuan Anh). Xac thuc bang cap PNR + email lien he nen
// khach vang lai cung dung duoc.
//
//   LookupBooking -> BOOKING_LOOKUP  xem mot don
//   CancelBooking -> BOOKING_CANCEL  huy ca don da thanh toan, hoan tien mo phong
//
// Phi huy lay tu FlightFares.cancel_fee (dung con so da hien cho khach o buoc 1), tinh tren tung
// ve va khong vuot qua gia ve. Chuyen bi hang huy thi phi = 0.

import (
	"context"
	"errors"
	"fmt"
	"strings"

	"github.com/jackc/pgx/v5"
)

type bookingCancelRequest struct {
	bookingRefRequest
	Preview bool `json:"preview"` // true = chi tinh tien hoan, khong huy
}

func normalizeRef(q *bookingRefRequest) error {
	q.PNR = strings.ToUpper(strings.TrimSpace(q.PNR))
	q.Email = strings.ToLower(strings.TrimSpace(q.Email))
	if len(q.PNR) != 6 || !emailPattern.MatchString(q.Email) {
		return badRequest("INVALID_BOOKING_REF")
	}
	return nil
}

// lockBookingFlights khoa chia se cac chuyen cua don, de admin khong huy/doi gio chuyen giua chung.
// Phai goi TRUOC lockBooking (xem thu tu khoa o flight_notice.go). Tra ve true neu co chuyen bi huy.
func lockBookingFlights(ctx context.Context, tx pgx.Tx, pnr string) (cancelled bool, err error) {
	rows, err := tx.Query(ctx, `
		SELECT f.status::text FROM Flights f
		WHERE f.flight_id IN (
		  SELECT departure_flight_id FROM Bookings WHERE pnr = $1
		  UNION SELECT return_flight_id FROM Bookings WHERE pnr = $1)
		ORDER BY f.flight_id FOR SHARE OF f`, pnr)
	if err != nil {
		return false, err
	}
	statuses, err := pgx.CollectRows(rows, pgx.RowTo[string])
	for _, s := range statuses {
		cancelled = cancelled || s == "Cancelled"
	}
	return cancelled, err
}

// formatVND: 2100000 -> "2.100.000" (giong fmt_money cua app). amount khong am.
func formatVND(amount int64) string {
	s := fmt.Sprint(amount)
	for i := len(s) - 3; i > 0; i -= 3 {
		s = s[:i] + "." + s[i:]
	}
	return s
}

func (n *NativeStore) LookupBooking(ctx context.Context, q bookingRefRequest) (map[string]any, error) {
	if err := normalizeRef(&q); err != nil {
		return nil, err
	}
	if err := n.ExpireHolds(ctx); err != nil {
		return nil, err
	}
	var id int64
	err := n.Pool.QueryRow(ctx, `SELECT booking_id FROM Bookings WHERE pnr = $1 AND lower(contact_email) = $2`,
		q.PNR, q.Email).Scan(&id)
	if errors.Is(err, pgx.ErrNoRows) {
		return nil, notFound("BOOKING_NOT_FOUND")
	}
	if err != nil {
		return nil, err
	}
	return loadBookingSummary(ctx, n.Pool, id)
}

func (n *NativeStore) CancelBooking(ctx context.Context, q bookingCancelRequest) (map[string]any, error) {
	if err := normalizeRef(&q.bookingRefRequest); err != nil {
		return nil, err
	}
	tx, err := n.Pool.Begin(ctx)
	if err != nil {
		return nil, err
	}
	defer tx.Rollback(ctx)
	if _, err := lockBookingFlights(ctx, tx, q.PNR); err != nil {
		return nil, err
	}
	id, _, status, _, err := lockBooking(ctx, tx, q.PNR, q.Email)
	if err != nil {
		return nil, err
	}
	if status == "cancelled" && !q.Preview {
		// Gui lai sau khi mat phan hoi: tra ket qua cu, khong hoan tien lan hai.
		return loadBookingSummary(ctx, tx, id)
	}
	if status != "confirmed" {
		return nil, conflict("BOOKING_NOT_CONFIRMED")
	}

	// Khong huy duoc neu co chang da bay (tru chang bi hang huy).
	var departed bool
	var total, refund int64
	err = tx.QueryRow(ctx, `
		SELECT coalesce(bool_or(f.status <> 'Cancelled' AND (f.departure_time <= now() OR f.status IN ('Takeoff', 'Landing', 'Landed'))), false),
		       coalesce(sum(t.price), 0),
		       coalesce(sum(CASE WHEN f.status = 'Cancelled' THEN t.price
		                         ELSE greatest(t.price - coalesce(fa.cancel_fee, 0), 0) END), 0)
		FROM Tickets t
		JOIN Flights f ON f.flight_id = t.flight_id
		LEFT JOIN FlightFares fa ON fa.flight_id = t.flight_id AND fa.class = t.flight_class
		WHERE t.booking_id = $1 AND t.status IN ('Active', 'CheckedIn')`, id).Scan(&departed, &total, &refund)
	if err != nil {
		return nil, err
	}
	if departed {
		return nil, conflict("FLIGHT_DEPARTED")
	}
	if q.Preview {
		return map[string]any{"pnr": q.PNR, "email": q.Email, "totalAmount": total,
			"cancelFee": total - refund, "refundAmount": refund, "currency": "VND"}, nil
	}

	// Tra ghe truoc khi doi trang thai ve (dieu kien loc dua tren ve con hieu luc).
	rows, err := tx.Query(ctx, `
		WITH freed AS (
		  UPDATE Seats SET status = 'available', held_until = NULL, held_by_booking = NULL
		  WHERE seat_id IN (SELECT seat_id FROM Tickets WHERE booking_id = $1 AND status IN ('Active', 'CheckedIn'))
		  RETURNING flight_id
		) SELECT DISTINCT flight_id FROM freed`, id)
	if err != nil {
		return nil, err
	}
	flights, err := pgx.CollectRows(rows, pgx.RowTo[int64])
	if err != nil {
		return nil, err
	}
	if _, err := tx.Exec(ctx, `UPDATE Tickets SET status = 'Cancelled'
		WHERE booking_id = $1 AND status IN ('Active', 'CheckedIn')`, id); err != nil {
		return nil, err
	}
	var userID *int64
	var flightID int64
	if err := tx.QueryRow(ctx, `UPDATE Bookings SET status = 'cancelled' WHERE booking_id = $1
		RETURNING user_id, departure_flight_id`, id).Scan(&userID, &flightID); err != nil {
		return nil, err
	}
	// Dong hoan tien dung lai phuong thuc da tra. Giao dich 'succeeded' cu giu nguyen de doi soat.
	if _, err := tx.Exec(ctx, `
		INSERT INTO Payments (booking_id, method, provider, provider_ref, amount, status)
		SELECT booking_id, method, provider, $2, $3, 'refunded' FROM Payments
		WHERE booking_id = $1 AND status = 'succeeded' ORDER BY payment_id DESC LIMIT 1`,
		id, newPaymentRef(), refund); err != nil {
		return nil, err
	}
	// Ve chua kip xuat PDF thi khong xuat nua.
	if _, err := tx.Exec(ctx, `UPDATE TicketOutbox SET status = 'failed', last_error = 'booking cancelled'
		WHERE booking_id = $1 AND status = 'pending'`, id); err != nil {
		return nil, err
	}
	if _, err := tx.Exec(ctx, `UPDATE EmailOutbox SET status = 'failed', last_error = 'booking cancelled'
		WHERE booking_id = $1 AND status = 'pending'`, id); err != nil {
		return nil, err
	}
	if _, err := tx.Exec(ctx, `INSERT INTO SmsOutbox (booking_id, phone, message)
		SELECT booking_id, contact_phone, $2 FROM Bookings WHERE booking_id = $1`,
		id, fmt.Sprintf("Da huy don %s, hoan %d VND", q.PNR, refund)); err != nil {
		return nil, err
	}
	var notices []notice
	if userID != nil {
		x := notice{UserID: userID, PNR: q.PNR, FlightID: flightID, Type: "TICKET_CANCELLED",
			Title:   "Đã hủy đơn " + q.PNR,
			Message: fmt.Sprintf("Số tiền hoàn (mô phỏng): %s đ, phí hủy: %s đ.", formatVND(refund), formatVND(total-refund))}
		if err := tx.QueryRow(ctx, `INSERT INTO Notifications (user_id, booking_id, flight_id, type, title, message)
			VALUES ($1, $2, $3, 'TICKET_CANCELLED', $4, $5) RETURNING notification_id, created_at`,
			*userID, id, flightID, x.Title, x.Message).Scan(&x.ID, &x.CreatedAt); err != nil {
			return nil, err
		}
		notices = append(notices, x)
	}
	summary, err := loadBookingSummary(ctx, tx, id)
	if err != nil {
		return nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return nil, err
	}
	n.seatMapChanged(flights...)
	n.pushNotices(notices)
	return summary, nil
}
