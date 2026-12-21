package handlers

import (
	"context"
	"fmt"
	"strings"
	"sync"
	"testing"
	"time"

	"ltm-flight/internal/infra/bridge"
)

func TestPlanDisruption(t *testing.T) {
	now := time.Date(2026, 12, 19, 8, 0, 0, 0, ictZone)
	dep := now.Add(5 * time.Hour)
	arr := dep.Add(2 * time.Hour)

	d, err := planDisruption(disruptRequest{Action: "delay", DelayMinutes: 90, Reason: "thời tiết"}, "VN1", dep, arr, now)
	if err != nil || d.Status != "Delayed" || !d.Departure.Equal(dep.Add(90*time.Minute)) || d.Arrival.Sub(d.Departure) != 2*time.Hour {
		t.Fatalf("delay: %+v %v", d, err)
	}
	if !strings.Contains(d.Message, "14:30 19/12/2026") || !strings.Contains(d.Message, "thời tiết") {
		t.Fatalf("message: %s", d.Message)
	}
	d, err = planDisruption(disruptRequest{Action: "reschedule", NewDeparture: "2026-12-20 06:15"}, "VN1", dep, arr, now)
	if err != nil || d.Kind != "RESCHEDULED" || d.Arrival.In(ictZone).Format("15:04") != "08:15" {
		t.Fatalf("reschedule: %+v %v", d, err)
	}
	for _, q := range []disruptRequest{
		{Action: "delay"}, {Action: "delay", DelayMinutes: 1441}, {Action: "nope"},
		{Action: "reschedule", NewDeparture: "2026-12-18 06:15"}, {Action: "reschedule", NewDeparture: "mai"},
	} {
		if _, err := planDisruption(q, "VN1", dep, arr, now); err == nil {
			t.Errorf("phai tu choi %+v", q)
		}
	}
}

func TestFormatVND(t *testing.T) {
	for in, want := range map[int64]string{0: "0", 999: "999", 1000: "1.000", 860000: "860.000", 2100000: "2.100.000"} {
		if got := formatVND(in); got != want {
			t.Errorf("%d: %s, muon %s", in, got, want)
		}
	}
}

func TestStatusNoticeSkipsStaleEvents(t *testing.T) {
	now := time.Now()
	if _, _, ok := statusNotice("VN1", "Landed", now.Add(-5*time.Hour), now.Add(-3*time.Hour), now); ok {
		t.Error("chuyen ha canh tu lau khong duoc bao lai")
	}
	if _, _, ok := statusNotice("VN1", "Takeoff", now.Add(-time.Minute), now.Add(time.Hour), now); !ok {
		t.Error("chuyen vua cat canh phai bao")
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

func flightNumber(t *testing.T, n *NativeStore, id int64) (number string) {
	t.Helper()
	if err := n.Pool.QueryRow(context.Background(), `SELECT flight_number FROM Flights WHERE flight_id=$1`, id).Scan(&number); err != nil {
		t.Fatal(err)
	}
	return
}

func adminID(t *testing.T, n *NativeStore) (id int64) {
	t.Helper()
	if err := n.Pool.QueryRow(context.Background(), `SELECT user_id FROM Users WHERE role='admin' LIMIT 1`).Scan(&id); err != nil {
		t.Fatal(err)
	}
	return
}

func TestDisruptNotifiesPassengers(t *testing.T) {
	n := testStore(t)
	ctx := context.Background()
	pushed := make(chan map[string]any, 64)
	n.PushUser = func(_ int64, typ bridge.MsgType, payload any) int {
		if typ == bridge.MsgFlightNotice {
			pushed <- payload.(map[string]any)
		}
		return 1
	}
	uid, flightID, _, pnr := paidBooking(t, n, true)
	number := flightNumber(t, n, flightID)
	out, err := n.DisruptFlight(ctx, adminID(t, n), disruptRequest{FlightNumber: strings.ToLower(number), Action: "delay", DelayMinutes: 45})
	if err != nil {
		t.Fatal(err)
	}
	if out["notified"].(int) < 1 || out["status"] != "Delayed" {
		t.Fatalf("ket qua: %v", out)
	}
	deadline := time.After(5 * time.Second)
	for found := false; !found; {
		select {
		case p := <-pushed:
			found = p["pnr"] == pnr && p["type"] == "DELAYED"
		case <-deadline:
			t.Fatal("khong nhan duoc push")
		}
	}
	// Khach offline van doc lai duoc tu DB.
	list, err := n.ListNotifications(ctx, uid)
	if err != nil {
		t.Fatal(err)
	}
	found := false
	for _, x := range list["data"].([]map[string]any) {
		found = found || (x["pnr"] == pnr && x["type"] == "DELAYED" && x["isRead"] == false)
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
	var sms, history int
	if err := n.Pool.QueryRow(ctx, `SELECT (SELECT count(*) FROM SmsOutbox s JOIN Bookings b USING(booking_id) WHERE b.pnr=$1 AND s.message LIKE '%tre 45 phut%'),
		(SELECT count(*) FROM FlightStatusHistory WHERE flight_id=$2 AND new_status='Delayed')`, pnr, flightID).Scan(&sms, &history); err != nil || sms != 1 || history < 1 {
		t.Fatalf("sms=%d history=%d %v", sms, history, err)
	}
}

func TestLookupAndCancelRefund(t *testing.T) {
	n := testStore(t)
	ctx := context.Background()
	_, flightID, seat, pnr := paidBooking(t, n, false)
	if _, err := n.LookupBooking(ctx, bookingRefRequest{PNR: pnr, Email: "sai@example.com"}); statusOf(err) != bridge.StatusNotFound {
		t.Fatalf("sai email phai la 404: %v", err)
	}
	if b, err := n.LookupBooking(ctx, testRef(strings.ToLower(pnr))); err != nil || b["status"] != "confirmed" {
		t.Fatalf("lookup: %v %v", b, err)
	}
	quote, err := n.CancelBooking(ctx, bookingCancelRequest{testRef(pnr), true})
	if err != nil {
		t.Fatal(err)
	}
	var fee, price int64
	if err := n.Pool.QueryRow(ctx, `SELECT cancel_fee, price FROM FlightFares WHERE flight_id=$1 AND class='economy'`, flightID).Scan(&fee, &price); err != nil {
		t.Fatal(err)
	}
	want := max(price-fee, 0)
	if quote["refundAmount"] != want {
		t.Fatalf("hoan %v, muon %d", quote["refundAmount"], want)
	}
	// Nhieu yeu cau huy dong thoi: chi hoan tien mot lan.
	var wg sync.WaitGroup
	for i := 0; i < 6; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			if b, err := n.CancelBooking(ctx, bookingCancelRequest{testRef(pnr), false}); err != nil || b["status"] != "cancelled" {
				t.Errorf("huy: %v %v", b, err)
			}
		}()
	}
	wg.Wait()
	var refunds int
	var seatStatus string
	if err := n.Pool.QueryRow(ctx, `SELECT (SELECT count(*) FROM Payments p JOIN Bookings b USING(booking_id) WHERE b.pnr=$1 AND p.status='refunded' AND p.amount=$2),
		(SELECT status::text FROM Seats WHERE flight_id=$3 AND seat_code=$4)`, pnr, want, flightID, seat).Scan(&refunds, &seatStatus); err != nil || refunds != 1 || seatStatus != "available" {
		t.Fatalf("refunds=%d seat=%s %v", refunds, seatStatus, err)
	}
	// Ghe ban lai duoc.
	if _, err := n.CreateBooking(ctx, 0, oneAdult(flightID, seat)); err != nil {
		t.Fatalf("dat lai ghe vua huy: %v", err)
	}
}

func TestCancelledFlightBlocksPaymentAndWaivesFee(t *testing.T) {
	n := testStore(t)
	ctx := context.Background()
	_, flightID, _, pnr := paidBooking(t, n, false)
	var other string
	if err := n.Pool.QueryRow(ctx, `SELECT seat_code FROM Seats WHERE flight_id=$1 AND class='economy' AND status='available' LIMIT 1`, flightID).Scan(&other); err != nil {
		t.Fatal(err)
	}
	pending, err := n.CreateBooking(ctx, 0, oneAdult(flightID, other))
	if err != nil {
		t.Fatal(err)
	}
	number, admin := flightNumber(t, n, flightID), adminID(t, n)
	if _, err := n.DisruptFlight(ctx, admin, disruptRequest{FlightNumber: number, Action: "cancel"}); err != nil {
		t.Fatal(err)
	}
	if _, err := n.DisruptFlight(ctx, admin, disruptRequest{FlightNumber: number, Action: "delay", DelayMinutes: 10}); statusOf(err) != bridge.StatusConflict {
		t.Fatalf("chuyen da huy: %v", err)
	}
	if _, err := n.Pay(ctx, testPayment(pending["pnr"].(string))); err == nil || err.Error() != "FLIGHT_CLOSED" {
		t.Fatalf("khong duoc thu tien chuyen da huy: %v", err)
	}
	q, err := n.CancelBooking(ctx, bookingCancelRequest{testRef(pnr), true})
	if err != nil || fmt.Sprint(q["cancelFee"]) != "0" {
		t.Fatalf("hang huy chuyen thi mien phi: %v %v", q, err)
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
	if _, err := n.CancelBooking(ctx, bookingCancelRequest{testRef(pnr), true}); err == nil || err.Error() != "FLIGHT_DEPARTED" {
		t.Fatalf("da cat canh thi khong huy duoc: %v", err)
	}
}
