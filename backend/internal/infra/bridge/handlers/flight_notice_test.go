package handlers

import (
	"context"
	"testing"
	"time"

	"ltm-flight/internal/infra/bridge"
)

func TestStatusNoticeOnlyBoarding(t *testing.T) {
	dep := time.Now().Add(30 * time.Minute)
	if title, _, ok := statusNotice("VN1", "Boarding", dep); !ok || title != "Chuyến VN1 sắp khởi hành" {
		t.Errorf("Boarding phai bao sap khoi hanh: %q %v", title, ok)
	}
	for _, st := range []string{"Takeoff", "Landed", "On Time"} {
		if _, _, ok := statusNotice("VN1", st, dep); ok {
			t.Errorf("%s khong duoc bao", st)
		}
	}
}

// ---- Test tich hop (can LTM_TEST_DB_SOURCE, xem booking_store_test.go) ----

// paidBooking dat va thanh toan mot ve cho thanh vien john.doe (hoac khach vang lai neu member=false).
func paidBooking(t *testing.T, n *NativeStore, member bool) (userID, flightID int64, seat, pnr string) {
	t.Helper()
	ctx := context.Background()
	if member {
		if err := n.Pool.QueryRow(ctx, `SELECT user_id FROM Users WHERE email='john.doe@example.com'`).Scan(&userID); err != nil {
			t.Fatal(err)
		}
	}
	flightID, seats := freeSeats(t, n, 1)
	out, err := n.CreateBooking(ctx, userID, oneAdult(flightID, seats[0]))
	if err != nil {
		t.Fatal(err)
	}
	pnr = out["pnr"].(string)
	if _, err := n.Pay(ctx, testPayment(pnr)); err != nil {
		t.Fatal(err)
	}
	return userID, flightID, seats[0], pnr
}

func testPayment(pnr string) paymentRequest {
	return paymentRequest{PNR: pnr, Email: "booking-test@example.com", Method: "card", TestCard: "4242424242424242"}
}

func testRef(pnr string) bookingRefRequest {
	return bookingRefRequest{PNR: pnr, Email: "booking-test@example.com"}
}

// Thanh toan xong: thanh vien nhan PUSH ngay va doc lai duoc tu hop thong bao.
func TestPaymentNotifiesMember(t *testing.T) {
	n := testStore(t)
	ctx := context.Background()
	pushed := make(chan map[string]any, 64)
	n.PushUser = func(_ int64, typ bridge.MsgType, payload any) int {
		if typ == bridge.MsgFlightNotice {
			pushed <- payload.(map[string]any)
		}
		return 1
	}
	uid, _, _, pnr := paidBooking(t, n, true)
	deadline := time.After(5 * time.Second)
	for found := false; !found; {
		select {
		case p := <-pushed:
			found = p["pnr"] == pnr && p["type"] == "BOOKING_CONFIRMED"
		case <-deadline:
			t.Fatal("khong nhan duoc push thanh toan")
		}
	}
	// Khach offline van doc lai duoc tu DB.
	list, err := n.ListNotifications(ctx, uid)
	if err != nil {
		t.Fatal(err)
	}
	found := false
	for _, x := range list["data"].([]map[string]any) {
		found = found || (x["pnr"] == pnr && x["type"] == "BOOKING_CONFIRMED" && x["isRead"] == false)
	}
	if !found {
		t.Fatalf("hop thong bao thieu tin: %v", list)
	}
	// Nguoi khac khong danh dau ho duoc.
	if _, err := n.MarkNotificationsRead(ctx, uid+1000, 0); err != nil {
		t.Fatal(err)
	}
	if c, _ := n.unreadCount(ctx, uid); c != list["unread"].(int) {
		t.Fatal("nguoi khac da sua duoc thong bao")
	}
	if r, err := n.MarkNotificationsRead(ctx, uid, 0); err != nil || r["unread"].(int) != 0 {
		t.Fatalf("mark read: %v %v", r, err)
	}
}

func TestAdvanceFlightStatuses(t *testing.T) {
	n := testStore(t)
	ctx := context.Background()
	uid, flightID, _, pnr := paidBooking(t, n, true)
	if _, err := n.Pool.Exec(ctx, `UPDATE Flights SET departure_time=now()+interval '30 minutes', arrival_time=now()+interval '2 hours' WHERE flight_id=$1`, flightID); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 2; i++ { // lan hai khong duoc tao them thong bao
		if err := n.AdvanceFlightStatuses(ctx); err != nil {
			t.Fatal(err)
		}
	}
	var status string
	var count int
	if err := n.Pool.QueryRow(ctx, `SELECT status::text, (SELECT count(*) FROM Notifications x JOIN Bookings b USING(booking_id)
		WHERE b.pnr=$2 AND x.user_id=$3 AND x.type='STATUS_CHANGED') FROM Flights WHERE flight_id=$1`, flightID, pnr, uid).Scan(&status, &count); err != nil || status != "Boarding" || count != 1 {
		t.Fatalf("status=%s count=%d %v", status, count, err)
	}
	if _, err := n.Pool.Exec(ctx, `UPDATE Flights SET departure_time=now()-interval '1 minute' WHERE flight_id=$1`, flightID); err != nil {
		t.Fatal(err)
	}
	if err := n.AdvanceFlightStatuses(ctx); err != nil {
		t.Fatal(err)
	}
	// Cat canh: doi trang thai nhung khong tao them thong bao.
	if err := n.Pool.QueryRow(ctx, `SELECT status::text, (SELECT count(*) FROM Notifications x JOIN Bookings b USING(booking_id)
		WHERE b.pnr=$2 AND x.user_id=$3 AND x.type='STATUS_CHANGED') FROM Flights WHERE flight_id=$1`, flightID, pnr, uid).Scan(&status, &count); err != nil || status != "Takeoff" || count != 1 {
		t.Fatalf("status=%s count=%d %v", status, count, err)
	}
}
