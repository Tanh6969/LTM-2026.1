package handlers

// native_booking.go: noi cac message dat ve/thanh toan voi NativeStore.
// Moi handler chi: giai ma JSON -> goi mot ham store -> tra ket qua.

import (
	"context"
	"encoding/json"

	"ltm-flight/internal/infra/bridge"
)

func registerNativeBooking(r *bridge.Router, n *NativeStore) {
	// SEAT_MAP_GET {flightId} -> {flight, rows, columns, fares[], seats[], holdMinutes}
	r.Handle(bridge.MsgSeatMap, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q struct {
			FlightID flexInt64 `json:"flightId"`
		}
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		return n.SeatMap(ctx, int64(q.FlightID))
	})

	// BOOKING_CREATE {flightId, class, contact, passengers[]} -> don pending + ghe da giu.
	// Khach vang lai dat duoc; neu dang nhap thi don gan voi user_id.
	r.Handle(bridge.MsgBookingCreate, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q bookingCreateRequest
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		uid, _ := s.Identity()
		return n.CreateBooking(ctx, uid, q)
	})

	// BOOKING_RELEASE {pnr, email} -> nha ghe cua don chua thanh toan.
	r.Handle(bridge.MsgBookingRelease, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q bookingRefRequest
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		return n.ReleaseBooking(ctx, q)
	})

	// PAYMENT_PAY {pnr, email, method, testCard|wallet} -> tom tat don da xac nhan.
	r.Handle(bridge.MsgPaymentPay, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q paymentRequest
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		return n.Pay(ctx, q)
	})

	// BOOKING_HISTORY {} -> {data:[tom tat don]} cua nguoi dang nhap.
	r.Handle(bridge.MsgBookingHistory, bridge.AuthUser, func(ctx context.Context, s *bridge.Session, _ json.RawMessage) (any, error) {
		uid, _ := s.Identity()
		return n.History(ctx, uid)
	})
	r.Handle(bridge.MsgTicketResend, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q bookingRefRequest
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		return n.ResendTicket(ctx, q)
	})

	// BOOKING_LOOKUP {pnr, email} -> tom tat don; khong can dang nhap.
	r.Handle(bridge.MsgBookingLookup, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q bookingRefRequest
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		return n.LookupBooking(ctx, q)
	})

	// BOOKING_CANCEL {pnr, email, preview?} -> preview: so tien hoan; that: tom tat don da huy.
	r.Handle(bridge.MsgBookingCancel, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q bookingCancelRequest
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		return n.CancelBooking(ctx, q)
	})

	// NOTIFY_LIST {} -> {data:[thong bao], unread}
	r.Handle(bridge.MsgNotifyList, bridge.AuthUser, func(ctx context.Context, s *bridge.Session, _ json.RawMessage) (any, error) {
		uid, _ := s.Identity()
		return n.ListNotifications(ctx, uid)
	})

	// NOTIFY_MARK_READ {notificationId?} -> {unread}; khong co id = danh dau tat ca.
	r.Handle(bridge.MsgNotifyMarkRead, bridge.AuthUser, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q struct {
			ID flexInt64 `json:"notificationId"`
		}
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		uid, _ := s.Identity()
		return n.MarkNotificationsRead(ctx, uid, int64(q.ID))
	})

	// ADMIN_FLIGHT_DISRUPT {flightNumber, action, delayMinutes?, newDeparture?, reason?} -> {.., notified}
	r.Handle(bridge.MsgAdminFlightDisrupt, bridge.AuthAdmin, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q disruptRequest
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		uid, _ := s.Identity()
		return n.DisruptFlight(ctx, uid, q)
	})
}
