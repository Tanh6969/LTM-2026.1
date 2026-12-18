package handlers

import (
	"context"
	"os"
	"regexp"
	"testing"
	"time"

	"github.com/jackc/pgx/v5/pgxpool"
)

// Run only against a disposable database initialized with db/full_setup.sql.
func TestTicketFlowIntegration(t *testing.T) {
	dsn := os.Getenv("TEST_DB_SOURCE")
	if dsn == "" {
		t.Skip("TEST_DB_SOURCE not set")
	}
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	pool, err := pgxpool.New(ctx, dsn)
	if err != nil {
		t.Fatal(err)
	}
	defer pool.Close()
	var outward, back int64
	err = pool.QueryRow(ctx, `SELECT f.flight_id,r.flight_id FROM Flights f JOIN Flights r
		ON f.departure_city=r.arrival_city AND f.arrival_city=r.departure_city
		AND r.departure_time>f.arrival_time
		WHERE f.departure_time>now() AND f.status='On Time' AND r.status='On Time'
		AND EXISTS(SELECT 1 FROM FlightFares WHERE flight_id=f.flight_id AND class='economy')
		AND EXISTS(SELECT 1 FROM FlightFares WHERE flight_id=r.flight_id AND class='economy')
		ORDER BY f.departure_time LIMIT 1`).Scan(&outward, &back)
	if err != nil {
		t.Fatal(err)
	}
	seat := func(flightID int64) string {
		var code string
		if err := pool.QueryRow(ctx, `SELECT seat_code FROM Seats WHERE flight_id=$1 AND class='economy' AND status='available' ORDER BY seat_id LIMIT 1`, flightID).Scan(&code); err != nil {
			t.Fatal(err)
		}
		return code
	}
	n := &NativeStore{Pool: pool}
	backSeat := seat(back)
	created, err := n.CreateBooking(ctx, 0, bookingCreateRequest{FlightID: flexInt64(outward), ReturnFlightID: flexInt64(back), Class: "economy",
		Contact:    contactInput{Name: "Nguyen Van An", Email: "an@example.com", Phone: "0912345678"},
		Passengers: []passengerInput{{Type: "adult", FirstName: "An", LastName: "Nguyen", Gender: "Male", BirthDate: "1990-01-01", IDNumber: "A12345678", SeatCode: seat(outward), ReturnSeatCode: backSeat}}})
	if err != nil {
		t.Fatal(err)
	}
	pnr := created["pnr"].(string)
	createdTickets := created["tickets"].([]map[string]any)
	if len(createdTickets) != 2 {
		t.Fatalf("want two tickets, got %d", len(createdTickets))
	}
	for _, ticket := range createdTickets {
		if !regexp.MustCompile(`^[0-9]{13}$`).MatchString(ticket["ticketCode"].(string)) {
			t.Fatalf("invalid ticket: %v", ticket)
		}
	}
	paid, err := n.Pay(ctx, paymentRequest{PNR: pnr, Email: "an@example.com", Method: "card", TestCard: "4242424242424242"})
	if err != nil {
		t.Fatal(err)
	}
	if paid["status"] != "confirmed" {
		t.Fatalf("not confirmed: %v", paid["status"])
	}
	if _, err := n.Pay(ctx, paymentRequest{PNR: pnr, Email: "an@example.com", Method: "card", TestCard: "4242424242424242"}); err != nil {
		t.Fatal(err)
	}
	// Ghe chieu ve da co nguoi dat: loi phai la RETURN_SEAT_TAKEN de client bo chon dung chieu.
	_, err = n.CreateBooking(ctx, 0, bookingCreateRequest{FlightID: flexInt64(outward), ReturnFlightID: flexInt64(back), Class: "economy",
		Contact:    contactInput{Name: "Tran Thi Binh", Email: "binh@example.com", Phone: "0912345679"},
		Passengers: []passengerInput{{Type: "adult", FirstName: "Binh", LastName: "Tran", Gender: "Female", BirthDate: "1992-02-02", IDNumber: "B12345678", SeatCode: seat(outward), ReturnSeatCode: backSeat}}})
	if err == nil || err.Error() != "RETURN_SEAT_TAKEN:"+backSeat {
		t.Fatalf("want RETURN_SEAT_TAKEN:%s, got %v", backSeat, err)
	}
	var bookingID int64
	if err := pool.QueryRow(ctx, `SELECT booking_id FROM Bookings WHERE pnr=$1`, pnr).Scan(&bookingID); err != nil {
		t.Fatal(err)
	}
	var jobs int
	if err := pool.QueryRow(ctx, `SELECT count(*) FROM TicketOutbox WHERE booking_id=$1`, bookingID).Scan(&jobs); err != nil || jobs != 1 {
		t.Fatalf("payment must enqueue once: %d %v", jobs, err)
	}
	t.Setenv("TICKET_OUTPUT_DIR", t.TempDir())
	if ok, err := n.ProcessTicketOutbox(ctx); err != nil || !ok {
		t.Fatalf("ticket worker: %v %v", ok, err)
	}
	if ok, err := n.ProcessSMSOutbox(ctx); err != nil || !ok {
		t.Fatalf("SMS worker: %v %v", ok, err)
	}
	var html, path, status string
	if err := pool.QueryRow(ctx, `SELECT html_content,pdf_path,status FROM TicketOutbox WHERE booking_id=$1`, bookingID).Scan(&html, &path, &status); err != nil {
		t.Fatal(err)
	}
	if status != "done" || path == "" || html == "" {
		t.Fatalf("artifact missing: %s %s", status, path)
	}
	if _, err := os.Stat(path); err != nil {
		t.Fatal(err)
	}
	if _, err := n.ResendTicket(ctx, bookingRefRequest{PNR: pnr, Email: "an@example.com"}); err != nil {
		t.Fatal(err)
	}
	if err := pool.QueryRow(ctx, `SELECT count(*) FROM TicketOutbox WHERE booking_id=$1`, bookingID).Scan(&jobs); err != nil || jobs != 2 {
		t.Fatalf("resend must enqueue: %d %v", jobs, err)
	}
	if err := pool.QueryRow(ctx, `SELECT count(*) FROM Tickets WHERE booking_id=$1`, bookingID).Scan(&jobs); err != nil || jobs != 2 {
		t.Fatalf("resend must not issue new tickets: %d %v", jobs, err)
	}
	if err := pool.QueryRow(ctx, `SELECT count(*) FROM Payments WHERE booking_id=$1 AND status='succeeded'`, bookingID).Scan(&jobs); err != nil || jobs != 1 {
		t.Fatalf("resend charged again: %d %v", jobs, err)
	}
	if ok, err := n.ProcessTicketOutbox(ctx); err != nil || !ok {
		t.Fatalf("resend PDF: %v %v", ok, err)
	}
	if err := pool.QueryRow(ctx, `SELECT pdf_path FROM TicketOutbox WHERE booking_id=$1 AND is_resend`, bookingID).Scan(&path); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(path); err != nil {
		t.Fatal(err)
	}
	if _, err := n.ResendTicket(ctx, bookingRefRequest{PNR: pnr, Email: "an@example.com"}); err == nil {
		t.Fatal("resend rate limit not enforced")
	}
	t.Setenv("SMS_DEMO_FAIL", "1")
	for attempt := 1; attempt <= 3; attempt++ {
		if _, err := pool.Exec(ctx, `UPDATE SmsOutbox SET next_attempt_at=now() WHERE booking_id=$1 AND status='pending'`, bookingID); err != nil {
			t.Fatal(err)
		}
		if ok, err := n.ProcessSMSOutbox(ctx); err != nil || !ok {
			t.Fatalf("SMS retry %d: %v %v", attempt, ok, err)
		}
	}
	var smsStatus string
	var attempts int
	if err := pool.QueryRow(ctx, `SELECT status,attempts FROM SmsOutbox WHERE booking_id=$1 ORDER BY sms_id DESC LIMIT 1`, bookingID).Scan(&smsStatus, &attempts); err != nil {
		t.Fatal(err)
	}
	if smsStatus != "failed" || attempts != 3 {
		t.Fatalf("SMS retry result: %s %d", smsStatus, attempts)
	}
	var failingJob int64
	if err := pool.QueryRow(ctx, `INSERT INTO TicketOutbox(booking_id,is_resend) VALUES($1,true) RETURNING outbox_id`, bookingID).Scan(&failingJob); err != nil {
		t.Fatal(err)
	}
	t.Setenv("TICKET_OUTPUT_DIR", path) // existing PDF file cannot be used as a directory
	for attempt := 1; attempt <= 3; attempt++ {
		if _, err := pool.Exec(ctx, `UPDATE TicketOutbox SET next_attempt_at=now() WHERE outbox_id=$1`, failingJob); err != nil {
			t.Fatal(err)
		}
		if ok, err := n.ProcessTicketOutbox(ctx); err != nil || !ok {
			t.Fatalf("PDF retry %d: %v %v", attempt, ok, err)
		}
	}
	if err := pool.QueryRow(ctx, `SELECT status,attempts FROM TicketOutbox WHERE outbox_id=$1`, failingJob).Scan(&status, &attempts); err != nil {
		t.Fatal(err)
	}
	if status != "failed" || attempts != 3 {
		t.Fatalf("PDF retry result: %s %d", status, attempts)
	}
}
