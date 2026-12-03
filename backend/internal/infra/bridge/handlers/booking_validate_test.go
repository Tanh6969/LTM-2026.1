package handlers

import (
	"strings"
	"testing"
	"time"
)

func validBooking() bookingCreateRequest {
	return bookingCreateRequest{
		FlightID: 1, Class: "economy",
		Contact: contactInput{Name: "Nguyen Van A", Email: "A@Example.com ", Phone: "0912345678"},
		Passengers: []passengerInput{
			{Type: "adult", FirstName: "An", LastName: "Nguyen", Gender: "Male", BirthDate: "1990-05-01", IDNumber: "001090000001", SeatCode: "12a"},
			{Type: "child", FirstName: "Binh", LastName: "Nguyen", Gender: "Female", BirthDate: "2020-01-01", SeatCode: "12B"},
			{Type: "infant", FirstName: "Chi", LastName: "Nguyen", Gender: "Other", BirthDate: "2026-01-01"},
		},
	}
}

func TestValidateBookingRequest(t *testing.T) {
	departure := time.Date(2026, 12, 5, 8, 0, 0, 0, ictZone)
	cases := []struct {
		name   string
		change func(*bookingCreateRequest)
		want   string // rong = hop le
	}{
		{"valid", func(*bookingCreateRequest) {}, ""},
		{"bad class", func(q *bookingCreateRequest) { q.Class = "vip" }, "INVALID_CLASS"},
		{"bad email", func(q *bookingCreateRequest) { q.Contact.Email = "abc" }, "INVALID_CONTACT"},
		{"bad phone", func(q *bookingCreateRequest) { q.Contact.Phone = "123" }, "INVALID_CONTACT"},
		{"missing seat", func(q *bookingCreateRequest) { q.Passengers[1].SeatCode = "" }, "SEAT_REQUIRED:2"},
		{"duplicate seat", func(q *bookingCreateRequest) { q.Passengers[1].SeatCode = "12A" }, "SEAT_DUPLICATE:12A"},
		{"infant with seat", func(q *bookingCreateRequest) { q.Passengers[2].SeatCode = "13A" }, "INVALID_PASSENGER:3:seatCode"},
		{"adult too young", func(q *bookingCreateRequest) { q.Passengers[0].BirthDate = "2020-01-01" }, "INVALID_PASSENGER:1:age"},
		{"child too old", func(q *bookingCreateRequest) { q.Passengers[1].BirthDate = "2000-01-01" }, "INVALID_PASSENGER:2:age"},
		{"born after flight", func(q *bookingCreateRequest) { q.Passengers[2].BirthDate = "2027-01-01" }, "INVALID_PASSENGER:3:dateOfBirth"},
		{"adult without id", func(q *bookingCreateRequest) { q.Passengers[0].IDNumber = "" }, "INVALID_PASSENGER:1:idNumber"},
		{"no adult", func(q *bookingCreateRequest) { q.Passengers = q.Passengers[1:2] }, "INVALID_PASSENGERS"},
		{"bad gender", func(q *bookingCreateRequest) { q.Passengers[0].Gender = "x" }, "INVALID_PASSENGER:1:gender"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			q := validBooking()
			tc.change(&q)
			err := validateBookingRequest(&q, departure)
			if tc.want == "" {
				if err != nil {
					t.Fatalf("unexpected error: %v", err)
				}
				if q.Contact.Email != "a@example.com" || q.Passengers[0].SeatCode != "12A" {
					t.Fatalf("input not normalised: %+v", q)
				}
				return
			}
			if err == nil || err.Error() != tc.want {
				t.Fatalf("want %s, got %v", tc.want, err)
			}
		})
	}
}

func TestValidatePayment(t *testing.T) {
	base := paymentRequest{PNR: "ab12cd", Email: "a@b.com", Method: "card"}
	cases := []struct {
		name, card, wallet, method string
		declined, err              string
	}{
		{name: "success card", card: "4242 4242 4242 4242", method: "card"},
		{name: "declined card", card: "4000000000000002", method: "card", declined: "CARD_DECLINED"},
		{name: "luhn fail", card: "4242424242424241", method: "card", err: "INVALID_CARD"},
		{name: "wallet", wallet: "momo", method: "ewallet"},
		{name: "bad wallet", wallet: "paypal", method: "ewallet", err: "INVALID_WALLET"},
		{name: "bad method", method: "cash", err: "INVALID_PAYMENT_METHOD"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			q := base
			q.Method, q.TestCard, q.Wallet = tc.method, tc.card, tc.wallet
			_, declined, err := validatePayment(&q)
			if tc.err != "" {
				if err == nil || err.Error() != tc.err {
					t.Fatalf("want %s, got %v", tc.err, err)
				}
				return
			}
			if err != nil || declined != tc.declined {
				t.Fatalf("got declined=%q err=%v", declined, err)
			}
			if q.PNR != "AB12CD" {
				t.Fatalf("pnr not normalised: %s", q.PNR)
			}
		})
	}
}

func TestCodesAndPrices(t *testing.T) {
	if p, err := newPNR(); err != nil || len(p) != 6 || strings.ContainsAny(p, "01IO") {
		t.Fatalf("bad pnr %q", p)
	}
	if c, err := formatTicketCode("738", 42); err != nil || c != "7380000000042" {
		t.Fatalf("bad ticket code %q", c)
	}
	if _, err := formatTicketCode("VN", 42); err == nil {
		t.Fatal("non-numeric airline prefix accepted")
	}
	if ticketPrice(1000000, "adult") != 1000000 || ticketPrice(1000000, "child") != 750000 || ticketPrice(1000000, "infant") != 100000 {
		t.Fatal("wrong ticket price")
	}
	dep := time.Date(2026, 12, 5, 0, 0, 0, 0, ictZone)
	if passengerTypeFromBirth("2025-12-06", dep) != "infant" || passengerTypeFromBirth("2014-12-05", dep) != "adult" || passengerTypeFromBirth("2015-12-06", dep) != "child" || passengerTypeFromBirth("", dep) != "adult" {
		t.Fatal("wrong passenger type")
	}
}
