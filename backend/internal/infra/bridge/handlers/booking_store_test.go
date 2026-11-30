package handlers

// Test tich hop voi PostgreSQL THAT. Chi chay khi dat bien moi truong:
//
//	LTM_TEST_DB_SOURCE=postgresql://user:pass@localhost:5432/ltm_test?sslmode=disable
//
// DB phai duoc nap bang db/full_setup.sql (test se tao/huy don tren DB do, dung DB thu nghiem).

import (
	"context"
	"errors"
	"os"
	"strings"
	"sync"
	"testing"

	"github.com/jackc/pgx/v5/pgxpool"
	"ltm-flight/internal/infra/bridge"
)

func testStore(t *testing.T) *NativeStore {
	src := os.Getenv("LTM_TEST_DB_SOURCE")
	if src == "" {
		t.Skip("dat LTM_TEST_DB_SOURCE de chay test tich hop dat ve")
	}
	pool, err := pgxpool.New(context.Background(), src)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(pool.Close)
	return &NativeStore{Pool: pool}
}

// freeSeats lay mot chuyen con ban va n ghe pho thong dang trong.
func freeSeats(t *testing.T, n *NativeStore, count int) (int64, []string) {
	ctx := context.Background()
	var flightID int64
	if err := n.Pool.QueryRow(ctx, `SELECT flight_id FROM Flights WHERE departure_time > now() + interval '1 day'
		AND status <> 'Cancelled' ORDER BY random() LIMIT 1`).Scan(&flightID); err != nil {
		t.Fatal(err)
	}
	rows, err := n.Pool.Query(ctx, `SELECT seat_code FROM Seats WHERE flight_id = $1 AND class = 'economy'
		AND status = 'available' ORDER BY random() LIMIT $2`, flightID, count)
	if err != nil {
		t.Fatal(err)
	}
	defer rows.Close()
	var codes []string
	for rows.Next() {
		var c string
		_ = rows.Scan(&c)
		codes = append(codes, c)
	}
	return flightID, codes
}

func oneAdult(flightID int64, seat string) bookingCreateRequest {
	return bookingCreateRequest{
		FlightID: flexInt64(flightID), Class: "economy",
		Contact: contactInput{Name: "Test User", Email: "booking-test@example.com", Phone: "0900000001"},
		Passengers: []passengerInput{{Type: "adult", FirstName: "Test", LastName: "User", Gender: "Other",
			BirthDate: "1995-01-01", IDNumber: "TEST123456", SeatCode: seat}},
	}
}

func statusOf(err error) uint16 {
	var be *bridge.Error
	if errors.As(err, &be) {
		return be.Status
	}
	return 0
}

func TestBookingConcurrentSameSeat(t *testing.T) {
	n := testStore(t)
	flightID, seats := freeSeats(t, n, 1)
	const clients = 8
	var wg sync.WaitGroup
	results := make([]error, clients)
	pnrs := make([]string, clients)
	for i := 0; i < clients; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			out, err := n.CreateBooking(context.Background(), 0, oneAdult(flightID, seats[0]))
			results[i] = err
			if err == nil {
				pnrs[i] = out["pnr"].(string)
			}
		}(i)
	}
	wg.Wait()
	wins := 0
	for i, err := range results {
		switch {
		case err == nil:
			wins++
			defer n.ReleaseBooking(context.Background(), bookingRefRequest{PNR: pnrs[i], Email: "booking-test@example.com"})
		case statusOf(err) == bridge.StatusConflict && strings.HasPrefix(err.Error(), "SEAT_TAKEN:"):
		default:
			t.Fatalf("unexpected error: %v", err)
		}
	}
	if wins != 1 {
		t.Fatalf("want exactly 1 winner for seat %s, got %d", seats[0], wins)
	}
}

func TestBookingPayFlow(t *testing.T) {
	n := testStore(t)
	ctx := context.Background()
	flightID, seats := freeSeats(t, n, 1)
	out, err := n.CreateBooking(ctx, 0, oneAdult(flightID, seats[0]))
	if err != nil {
		t.Fatal(err)
	}
	pnr := out["pnr"].(string)
	pay := paymentRequest{PNR: pnr, Email: "booking-test@example.com", Method: "card", TestCard: "4000000000000002"}

	if _, err := n.Pay(ctx, pay); statusOf(err) != bridge.StatusPaymentFailed {
		t.Fatalf("declined card: want 402, got %v", err)
	}
	pay.TestCard = "4242424242424242"
	first, err := n.Pay(ctx, pay)
	if err != nil || first["status"] != "confirmed" {
		t.Fatalf("pay: %v %v", first["status"], err)
	}
	// Gui lai (mat phan hoi) khong tao them thanh toan.
	again, err := n.Pay(ctx, pay)
	if err != nil || again["pnr"] != pnr {
		t.Fatalf("idempotent pay: %v", err)
	}
	var payments int
	_ = n.Pool.QueryRow(ctx, `SELECT count(*) FROM Payments p JOIN Bookings b USING (booking_id)
		WHERE b.pnr = $1 AND p.status = 'succeeded'`, pnr).Scan(&payments)
	if payments != 1 {
		t.Fatalf("want 1 succeeded payment, got %d", payments)
	}
	if _, err := n.ReleaseBooking(ctx, bookingRefRequest{PNR: pnr, Email: "booking-test@example.com"}); statusOf(err) != bridge.StatusConflict {
		t.Fatalf("release confirmed booking: want 409, got %v", err)
	}
	m, err := n.SeatMap(ctx, flightID)
	if err != nil {
		t.Fatal(err)
	}
	for _, s := range m["seats"].([]map[string]string) {
		if s["code"] == seats[0] && s["status"] != "booked" {
			t.Fatalf("seat %s should be booked, got %s", seats[0], s["status"])
		}
	}
}

func TestBookingHoldExpires(t *testing.T) {
	n := testStore(t)
	ctx := context.Background()
	flightID, seats := freeSeats(t, n, 1)
	out, err := n.CreateBooking(ctx, 0, oneAdult(flightID, seats[0]))
	if err != nil {
		t.Fatal(err)
	}
	pnr := out["pnr"].(string)
	// Gia lap het 10 phut giu ghe.
	if _, err := n.Pool.Exec(ctx, `UPDATE Bookings SET hold_expires_at = now() - interval '1 second' WHERE pnr = $1`, pnr); err != nil {
		t.Fatal(err)
	}
	_, err = n.Pay(ctx, paymentRequest{PNR: pnr, Email: "booking-test@example.com", Method: "ewallet", Wallet: "momo"})
	if statusOf(err) != bridge.StatusConflict || err.Error() != "BOOKING_EXPIRED" {
		t.Fatalf("want BOOKING_EXPIRED, got %v", err)
	}
	// Ghe phai dat lai duoc ngay.
	out2, err := n.CreateBooking(ctx, 0, oneAdult(flightID, seats[0]))
	if err != nil {
		t.Fatalf("seat should be free after expiry: %v", err)
	}
	_, _ = n.ReleaseBooking(ctx, bookingRefRequest{PNR: out2["pnr"].(string), Email: "booking-test@example.com"})
}
