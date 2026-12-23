package handlers

// booking_store.go: cac thao tac DB cua luong dat ve (Tuan Anh).
//
//   SeatMap        -> SEAT_MAP_GET     doc so do ghe + gia theo hang
//   CreateBooking  -> BOOKING_CREATE   tao don pending + GIU GHE nguyen tu trong 1 transaction
//   ReleaseBooking -> BOOKING_RELEASE  nha ghe khi khach quay lai / huy
//   Pay            -> PAYMENT_PAY      thanh toan mo phong, chot ghe (idempotent)
//   History        -> BOOKING_HISTORY  danh sach don cua thanh vien
//   ExpireHolds    -> chay dinh ky: don pending qua han -> expired, nha ghe
//
// Chong ban trung ghe: cau UPDATE Seats ... WHERE status='available' khoa tung dong ghe.
// Hai transaction tranh cung ghe thi transaction sau phai cho, doc lai dieu kien va thay ghe
// da 'held' nen khong cap nhat duoc -> tra 409 SEAT_TAKEN. Unique index uq_tickets_active_seat
// la lop bao ve thu hai.

import (
	"context"
	"errors"
	"fmt"
	"strings"
	"time"

	"github.com/jackc/pgx/v5"
	"github.com/jackc/pgx/v5/pgconn"
	"ltm-flight/internal/infra/bridge"
)

// dbq la phan chung cua *pgxpool.Pool va pgx.Tx de mot ham dung duoc ca hai.
type dbq interface {
	Exec(ctx context.Context, sql string, args ...any) (pgconn.CommandTag, error)
	Query(ctx context.Context, sql string, args ...any) (pgx.Rows, error)
	QueryRow(ctx context.Context, sql string, args ...any) pgx.Row
}

// ---------------------------------------------------------------------------
// Thong bao thay doi so do ghe
// ---------------------------------------------------------------------------

// seatMapChanged xoa cache tim kiem (so ghe con lai da doi) va PUSH SEAT_MAP_CHANGED
// toi moi client de man chon ghe dang mo tu tai lai.
func (n *NativeStore) seatMapChanged(flightIDs ...int64) {
	n.mu.Lock()
	n.cache = nil
	n.mu.Unlock()
	if n.Broadcast == nil || len(flightIDs) == 0 {
		return
	}
	go func() {
		for _, id := range flightIDs {
			_ = n.Broadcast(bridge.MsgSeatMapChanged, map[string]any{
				"event": "SEAT_MAP_CHANGED", "flightId": fmt.Sprint(id),
			})
		}
	}()
}

// expireHolds chuyen don pending qua han thanh expired, huy ve tam va nha ghe.
// Tra ve cac chuyen bay bi anh huong. Trong mot transaction, now() co dinh nen ket qua
// nhat quan voi cac cau lenh sau cung transaction.
func expireHolds(ctx context.Context, q dbq) ([]int64, error) {
	rows, err := q.Query(ctx, `
		WITH expired AS (
		  UPDATE Bookings SET status = 'expired'
		  WHERE status = 'pending' AND hold_expires_at <= now()
		  RETURNING booking_id, departure_flight_id, return_flight_id
		), tickets AS (
		  UPDATE Tickets SET status = 'Cancelled'
		  WHERE booking_id IN (SELECT booking_id FROM expired) AND status = 'Active'
		  RETURNING 1
		), seats AS (
		  UPDATE Seats SET status = 'available', held_until = NULL, held_by_booking = NULL
		  WHERE held_by_booking IN (SELECT booking_id FROM expired) AND status = 'held'
		  RETURNING 1
		)
		SELECT departure_flight_id FROM expired
		UNION SELECT return_flight_id FROM expired WHERE return_flight_id IS NOT NULL`)
	if err != nil {
		return nil, err
	}
	return pgx.CollectRows(rows, pgx.RowTo[int64])
}

// ExpireHolds duoc goi dinh ky tu main (bo lap lich nha ghe het han).
func (n *NativeStore) ExpireHolds(ctx context.Context) error {
	flights, err := expireHolds(ctx, n.Pool)
	if err != nil {
		return err
	}
	if len(flights) > 0 {
		n.seatMapChanged(flights...)
	}
	return nil
}

// ---------------------------------------------------------------------------
// SEAT_MAP_GET
// ---------------------------------------------------------------------------

type flightInfo struct {
	ID            int64
	Number        string
	Airline       string
	Aircraft      string
	FromCode      string
	FromCity      string
	ToCode        string
	ToCity        string
	Departure     time.Time
	Arrival       time.Time
	Status        string
	Rows, Columns int
}

func (f flightInfo) toJSON() map[string]any {
	return map[string]any{
		"flightId": fmt.Sprint(f.ID), "flightNumber": f.Number, "airline": f.Airline,
		"aircraft": f.Aircraft, "departureCity": f.FromCode, "departureCityName": f.FromCity,
		"arrivalCity": f.ToCode, "arrivalCityName": f.ToCity,
		"departureTime": f.Departure.Format(time.RFC3339), "arrivalTime": f.Arrival.Format(time.RFC3339),
		"durationMinutes": int(f.Arrival.Sub(f.Departure).Minutes()), "status": f.Status,
	}
}

func loadFlight(ctx context.Context, q dbq, id int64) (flightInfo, error) {
	f := flightInfo{ID: id}
	err := q.QueryRow(ctx, `
		SELECT f.flight_number, a.name, coalesce(f.aircraft_type, ''),
		       coalesce(da.code, ''), coalesce(da.city, f.departure_city, ''),
		       coalesce(aa.code, ''), coalesce(aa.city, f.arrival_city, ''),
		       f.departure_time, f.arrival_time, f.status::text,
		       f.total_seats_row, f.total_seats_column
		FROM Flights f
		JOIN Airlines a ON a.airline_id = f.airline_id
		LEFT JOIN Airports da ON da.name = f.departure_airport
		LEFT JOIN Airports aa ON aa.name = f.arrival_airport
		WHERE f.flight_id = $1`, id).
		Scan(&f.Number, &f.Airline, &f.Aircraft, &f.FromCode, &f.FromCity, &f.ToCode, &f.ToCity,
			&f.Departure, &f.Arrival, &f.Status, &f.Rows, &f.Columns)
	if errors.Is(err, pgx.ErrNoRows) {
		return f, notFound("FLIGHT_NOT_FOUND")
	}
	return f, err
}

func (n *NativeStore) SeatMap(ctx context.Context, flightID int64) (map[string]any, error) {
	if flightID <= 0 {
		return nil, badRequest("FLIGHT_NOT_FOUND")
	}
	f, err := loadFlight(ctx, n.Pool, flightID)
	if err != nil {
		return nil, err
	}

	fares := make([]map[string]any, 0, 3)
	rows, err := n.Pool.Query(ctx, `
		SELECT class::text, price, checked_baggage_kg, change_fee, cancel_fee
		FROM FlightFares WHERE flight_id = $1 ORDER BY class`, flightID)
	if err != nil {
		return nil, err
	}
	for rows.Next() {
		var class string
		var price, baggage, change, cancel int64
		if err := rows.Scan(&class, &price, &baggage, &change, &cancel); err != nil {
			rows.Close()
			return nil, err
		}
		fares = append(fares, map[string]any{"class": class, "price": price,
			"checkedBaggageKg": baggage, "changeFee": change, "cancelFee": cancel})
	}
	rows.Close()
	if err := rows.Err(); err != nil {
		return nil, err
	}

	// Ghe 'held' da qua han duoc coi nhu con trong ngay ca khi bo lap lich chua kip chay.
	seats := make([]map[string]string, 0, f.Rows*f.Columns)
	rows, err = n.Pool.Query(ctx, `
		SELECT seat_code, class::text,
		       CASE WHEN status = 'booked' THEN 'booked'
		            WHEN status = 'held' AND held_until > now() THEN 'held'
		            ELSE 'available' END
		FROM Seats WHERE flight_id = $1 ORDER BY seat_id`, flightID)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	for rows.Next() {
		var code, class, status string
		if err := rows.Scan(&code, &class, &status); err != nil {
			return nil, err
		}
		seats = append(seats, map[string]string{"code": code, "class": class, "status": status})
	}
	if err := rows.Err(); err != nil {
		return nil, err
	}

	return map[string]any{
		"flight": f.toJSON(), "rows": f.Rows, "columns": f.Columns,
		"fares": fares, "seats": seats, "holdMinutes": holdMinutes,
	}, nil
}

// ---------------------------------------------------------------------------
// BOOKING_CREATE
// ---------------------------------------------------------------------------

func (n *NativeStore) CreateBooking(ctx context.Context, userID int64, q bookingCreateRequest) (map[string]any, error) {
	if q.Class == "" {
		q.Class = "economy"
	}
	if !validClass(q.Class) {
		return nil, badRequest("INVALID_CLASS")
	}
	tx, err := n.Pool.Begin(ctx)
	if err != nil {
		return nil, err
	}
	defer tx.Rollback(ctx)

	// 1. Don dep don qua han truoc de ghe cua ho tro lai trang thai trong.
	expiredFlights, err := expireHolds(ctx, tx)
	if err != nil {
		return nil, err
	}

	// 2. Chuyen bay phai con mo ban va co hang ghe da chon.
	flightID := int64(q.FlightID)
	var departure time.Time
	var arrival time.Time
	var status string
	var fromCity, toCity string
	var fare int64
	err = tx.QueryRow(ctx, `
		SELECT f.departure_time, f.arrival_time, f.status::text, coalesce(f.departure_city,''), coalesce(f.arrival_city,''), fa.price
		FROM Flights f JOIN FlightFares fa ON fa.flight_id = f.flight_id AND fa.class::text = $2
		WHERE f.flight_id = $1`, flightID, q.Class).Scan(&departure, &arrival, &status, &fromCity, &toCity, &fare)
	if errors.Is(err, pgx.ErrNoRows) {
		return nil, notFound("FLIGHT_NOT_FOUND")
	}
	if err != nil {
		return nil, err
	}
	if status == "Cancelled" || !departure.After(time.Now()) {
		return nil, conflict("FLIGHT_CLOSED")
	}
	returnID := int64(q.ReturnFlightID)
	var returnFare int64
	if returnID > 0 {
		if returnID == flightID {
			return nil, badRequest("INVALID_RETURN_FLIGHT")
		}
		var backDeparture time.Time
		var backStatus, backFrom, backTo string
		err = tx.QueryRow(ctx, `SELECT f.departure_time,f.status::text,coalesce(f.departure_city,''),coalesce(f.arrival_city,''),fa.price
			FROM Flights f JOIN FlightFares fa ON fa.flight_id=f.flight_id AND fa.class::text=$2
			WHERE f.flight_id=$1`, returnID, q.Class).Scan(&backDeparture, &backStatus, &backFrom, &backTo, &returnFare)
		if errors.Is(err, pgx.ErrNoRows) {
			return nil, notFound("RETURN_FLIGHT_NOT_FOUND")
		}
		if err != nil {
			return nil, err
		}
		if backStatus == "Cancelled" || !backDeparture.After(arrival) || backFrom != toCity || backTo != fromCity {
			return nil, conflict("INVALID_RETURN_FLIGHT")
		}
	}
	if err := validateBookingRequest(&q, departure); err != nil {
		return nil, err
	}

	// 3. Kiem tra ghe ca hai chieu (neu co).
	legs := []bookingLeg{{flightID, fare, false}}
	if returnID > 0 {
		legs = append(legs, bookingLeg{returnID, returnFare, true})
	}
	for _, leg := range legs {
		if err := validateLegSeats(ctx, tx, leg.id, q.Class, legCodes(q.Passengers, leg.returnLeg)); err != nil {
			return nil, err
		}
	}

	// 4. Tao don pending. PNR ngau nhien, trung thi thu lai.
	var total int64
	for _, p := range q.Passengers {
		total += ticketPrice(fare, p.Type)
		if returnID > 0 {
			total += ticketPrice(returnFare, p.Type)
		}
	}
	var owner any
	if userID > 0 {
		owner = userID
	}
	var bookingID int64
	var pnr string
	var holdUntil time.Time
	tripType := "oneWay"
	var returnValue any
	if returnID > 0 {
		tripType = "roundTrip"
		returnValue = returnID
	}
	for attempt := 0; ; attempt++ {
		pnr, err = newPNR()
		if err != nil {
			return nil, err
		}
		err = tx.QueryRow(ctx, `
			INSERT INTO Bookings (pnr, user_id, contact_name, contact_email, contact_phone, trip_type,
			                      departure_flight_id, return_flight_id, status, total_amount, hold_expires_at)
			VALUES ($1, $2, $3, $4, $5, $6::trip_type, $7, $8, 'pending', $9, now() + make_interval(mins => $10))
			ON CONFLICT (pnr) DO NOTHING
			RETURNING booking_id, hold_expires_at`,
			pnr, owner, q.Contact.Name, q.Contact.Email, q.Contact.Phone, tripType, flightID, returnValue, total, holdMinutes).
			Scan(&bookingID, &holdUntil)
		if err == nil {
			break
		}
		if !errors.Is(err, pgx.ErrNoRows) || attempt >= 5 {
			return nil, err
		}
	}

	// 5. Giu ghe tung chieu trong cung transaction.
	seatIDs := make(map[int64]map[string]int64, len(legs))
	for _, leg := range legs {
		ids, err := holdLegSeats(ctx, tx, leg, legCodes(q.Passengers, leg.returnLeg), bookingID, holdUntil)
		if err != nil {
			return nil, err
		}
		seatIDs[leg.id] = ids
	}

	// 6. Tao ve + thong tin hanh khach (snapshot tai thoi diem dat).
	tickets := make([]map[string]any, 0, len(q.Passengers)*len(legs))
	for _, leg := range legs {
		var prefix string
		if err := tx.QueryRow(ctx, `SELECT a.ticket_prefix FROM Flights f JOIN Airlines a ON a.airline_id=f.airline_id WHERE f.flight_id=$1`, leg.id).Scan(&prefix); err != nil {
			return nil, err
		}
		for _, p := range q.Passengers {
			var serial int64
			if err := tx.QueryRow(ctx, `SELECT nextval('ticket_number_seq')`).Scan(&serial); err != nil {
				return nil, err
			}
			code, err := formatTicketCode(prefix, serial)
			if err != nil {
				return nil, err
			}
			price := ticketPrice(leg.fare, p.Type)
			seatCode := p.SeatCode
			if leg.returnLeg {
				seatCode = p.ReturnSeatCode
			}
			var seat any
			if seatCode != "" {
				seat = seatIDs[leg.id][seatCode]
			}
			var ticketID int64
			err = tx.QueryRow(ctx, `INSERT INTO Tickets(ticket_code,seat_id,flight_class,price,status,booking_id,flight_id)
				VALUES($1,$2,$3,$4,'Active',$5,$6) RETURNING ticket_id`, code, seat, q.Class, price, bookingID, leg.id).Scan(&ticketID)
			var pgErr *pgconn.PgError
			if errors.As(err, &pgErr) && pgErr.Code == "23505" {
				return nil, conflict(seatTakenPrefix(leg.returnLeg) + seatCode)
			}
			if err != nil {
				return nil, err
			}
			dob, _ := time.Parse("2006-01-02", p.BirthDate)
			var idNumber any
			if p.IDNumber != "" {
				idNumber = p.IDNumber
			}
			if _, err := tx.Exec(ctx, `INSERT INTO TicketOwnerSnapshots(ticket_id,first_name,last_name,gender,date_of_birth,identification_number)
				VALUES($1,$2,$3,$4,$5,$6)`, ticketID, p.FirstName, p.LastName, p.Gender, dob, idNumber); err != nil {
				return nil, err
			}
			tickets = append(tickets, map[string]any{"ticketCode": code, "passengerName": p.LastName + " " + p.FirstName,
				"type": p.Type, "seatCode": seatCode, "class": q.Class, "price": price, "flightId": fmt.Sprint(leg.id)})
		}
	}

	if err := tx.Commit(ctx); err != nil {
		return nil, err
	}
	changedFlights := append(expiredFlights, flightID)
	if returnID > 0 {
		changedFlights = append(changedFlights, returnID)
	}
	n.seatMapChanged(changedFlights...)
	return map[string]any{
		"bookingId": fmt.Sprint(bookingID), "pnr": pnr, "status": "pending",
		"holdExpiresAt": holdUntil.Format(time.RFC3339), "holdMinutes": holdMinutes,
		"totalAmount": total, "currency": "VND", "tickets": tickets,
	}, nil
}

// ---------------------------------------------------------------------------
// BOOKING_RELEASE
// ---------------------------------------------------------------------------

// lockBooking khoa dong don theo PNR + email lien he (khach vang lai cung tra cuu duoc).
func lockBooking(ctx context.Context, tx pgx.Tx, pnr, email string) (id, flightID int64, status string, expired bool, err error) {
	err = tx.QueryRow(ctx, `
		SELECT booking_id, departure_flight_id, status::text,
		       coalesce(hold_expires_at <= now(), false)
		FROM Bookings WHERE pnr = $1 AND lower(contact_email) = $2
		FOR UPDATE`, pnr, email).Scan(&id, &flightID, &status, &expired)
	if errors.Is(err, pgx.ErrNoRows) {
		err = notFound("BOOKING_NOT_FOUND")
	}
	return
}

func (n *NativeStore) ReleaseBooking(ctx context.Context, q bookingRefRequest) (map[string]any, error) {
	q.PNR = strings.ToUpper(strings.TrimSpace(q.PNR))
	q.Email = strings.ToLower(strings.TrimSpace(q.Email))
	tx, err := n.Pool.Begin(ctx)
	if err != nil {
		return nil, err
	}
	defer tx.Rollback(ctx)
	id, flightID, status, _, err := lockBooking(ctx, tx, q.PNR, q.Email)
	if err != nil {
		return nil, err
	}
	var returnFlightID *int64
	if err := tx.QueryRow(ctx, `SELECT return_flight_id FROM Bookings WHERE booking_id=$1`, id).Scan(&returnFlightID); err != nil {
		return nil, err
	}
	if status == "confirmed" {
		return nil, conflict("BOOKING_CONFIRMED")
	}
	if status == "pending" {
		if _, err := tx.Exec(ctx, `UPDATE Bookings SET status = 'cancelled', hold_expires_at = NULL WHERE booking_id = $1`, id); err != nil {
			return nil, err
		}
		if _, err := tx.Exec(ctx, `UPDATE Tickets SET status = 'Cancelled' WHERE booking_id = $1 AND status = 'Active'`, id); err != nil {
			return nil, err
		}
		if _, err := tx.Exec(ctx, `UPDATE Seats SET status = 'available', held_until = NULL, held_by_booking = NULL
			WHERE held_by_booking = $1 AND status = 'held'`, id); err != nil {
			return nil, err
		}
		status = "cancelled"
	}
	if err := tx.Commit(ctx); err != nil {
		return nil, err
	}
	if returnFlightID != nil {
		n.seatMapChanged(flightID, *returnFlightID)
	} else {
		n.seatMapChanged(flightID)
	}
	return map[string]any{"pnr": q.PNR, "status": status}, nil
}

// ---------------------------------------------------------------------------
// PAYMENT_PAY
// ---------------------------------------------------------------------------

func (n *NativeStore) Pay(ctx context.Context, q paymentRequest) (map[string]any, error) {
	provider, declined, err := validatePayment(&q)
	if err != nil {
		return nil, err
	}
	tx, err := n.Pool.Begin(ctx)
	if err != nil {
		return nil, err
	}
	defer tx.Rollback(ctx)

	id, flightID, status, expired, err := lockBooking(ctx, tx, q.PNR, q.Email)
	if err != nil {
		return nil, err
	}
	// Gui lai sau khi mat phan hoi: don da thanh toan thi tra lai ket qua cu, KHONG thu tien lan hai.
	if status == "confirmed" {
		summary, err := loadBookingSummary(ctx, tx, id)
		if err != nil {
			return nil, err
		}
		return summary, tx.Commit(ctx)
	}
	if status != "pending" {
		return nil, conflict("BOOKING_EXPIRED")
	}
	if expired {
		flights, err := expireHolds(ctx, tx)
		if err != nil {
			return nil, err
		}
		if err := tx.Commit(ctx); err != nil {
			return nil, err
		}
		n.seatMapChanged(flights...)
		return nil, conflict("BOOKING_EXPIRED")
	}

	var amount int64
	var userID *int64
	var returnFlightID *int64
	if err := tx.QueryRow(ctx, `SELECT total_amount, user_id, return_flight_id FROM Bookings WHERE booking_id = $1`, id).Scan(&amount, &userID, &returnFlightID); err != nil {
		return nil, err
	}

	if declined != "" {
		// Ghi lai giao dich that bai de doi soat; don van pending, khach chon cach khac.
		if _, err := tx.Exec(ctx, `INSERT INTO Payments (booking_id, method, provider, provider_ref, amount, status)
			VALUES ($1, $2, $3, $4, $5, 'failed')`, id, q.Method, provider, newPaymentRef(), amount); err != nil {
			return nil, err
		}
		if err := tx.Commit(ctx); err != nil {
			return nil, err
		}
		return nil, bridge.NewError(bridge.StatusPaymentFailed, "PAYMENT_DECLINED:"+declined)
	}

	if _, err := tx.Exec(ctx, `INSERT INTO Payments (booking_id, method, provider, provider_ref, amount, status)
		VALUES ($1, $2, $3, $4, $5, 'succeeded')`, id, q.Method, provider, newPaymentRef(), amount); err != nil {
		return nil, err
	}
	if _, err := tx.Exec(ctx, `UPDATE Bookings SET status = 'confirmed', hold_expires_at = NULL WHERE booking_id = $1`, id); err != nil {
		return nil, err
	}
	if _, err := tx.Exec(ctx, `UPDATE Seats SET status = 'booked', held_until = NULL, held_by_booking = NULL
		WHERE held_by_booking = $1 AND status = 'held'`, id); err != nil {
		return nil, err
	}
	// Thong bao "thanh toan thanh cong": ghi DB trong transaction, commit xong moi PUSH.
	// Khach vang lai (userID nil) khong co hop thong bao, chi nhan email/SMS ve.
	var notices []notice
	if userID != nil {
		x := notice{UserID: userID, PNR: q.PNR, FlightID: flightID, Type: "BOOKING_CONFIRMED",
			Title:   "Thanh toán thành công " + q.PNR,
			Message: "Đơn " + q.PNR + " đã được thanh toán. Chúc bạn có chuyến bay vui vẻ!"}
		if err := tx.QueryRow(ctx, `INSERT INTO Notifications (user_id, booking_id, flight_id, type, title, message)
			VALUES ($1, $2, $3, 'BOOKING_CONFIRMED', $4, $5) RETURNING notification_id, created_at`,
			*userID, id, flightID, x.Title, x.Message).Scan(&x.ID, &x.CreatedAt); err != nil {
			return nil, err
		}
		notices = append(notices, x)
	}
	if err := enqueueTicketNotices(ctx, tx, id, false); err != nil {
		return nil, err
	}
	summary, err := loadBookingSummary(ctx, tx, id)
	if err != nil {
		return nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return nil, err
	}
	if returnFlightID != nil {
		n.seatMapChanged(flightID, *returnFlightID)
	} else {
		n.seatMapChanged(flightID)
	}
	n.pushNotices(notices)
	return summary, nil
}

// ---------------------------------------------------------------------------
// Tom tat don (dung cho PAYMENT_PAY va BOOKING_HISTORY)
// ---------------------------------------------------------------------------

func loadBookingSummary(ctx context.Context, q dbq, bookingID int64) (map[string]any, error) {
	var pnr, status, name, email, phone string
	var total, flightID int64
	var returnFlightID *int64
	var created time.Time
	var holdUntil *time.Time
	err := q.QueryRow(ctx, `
		SELECT pnr, status::text, total_amount, contact_name, contact_email, contact_phone,
		       hold_expires_at, created_at, departure_flight_id, return_flight_id
		FROM Bookings WHERE booking_id = $1`, bookingID).
		Scan(&pnr, &status, &total, &name, &email, &phone, &holdUntil, &created, &flightID, &returnFlightID)
	if err != nil {
		return nil, err
	}
	f, err := loadFlight(ctx, q, flightID)
	if err != nil {
		return nil, err
	}

	rows, err := q.Query(ctx, `
		SELECT t.ticket_code, t.flight_class::text, t.price, t.status::text, coalesce(s.seat_code, ''),
		       coalesce(o.first_name, ''), coalesce(o.last_name, ''), coalesce(o.gender::text, 'Other'),
		       coalesce(o.date_of_birth::text, ''),t.flight_id,f.departure_time
		FROM Tickets t
		JOIN Flights f ON f.flight_id=t.flight_id
		LEFT JOIN Seats s ON s.seat_id = t.seat_id
		LEFT JOIN TicketOwnerSnapshots o ON o.ticket_id = t.ticket_id
		WHERE t.booking_id = $1 ORDER BY t.ticket_id`, bookingID)
	if err != nil {
		return nil, err
	}
	tickets := make([]map[string]any, 0)
	for rows.Next() {
		var code, class, tstatus, seat, first, last, gender, birth string
		var price, ticketFlightID int64
		var ticketDeparture time.Time
		if err := rows.Scan(&code, &class, &price, &tstatus, &seat, &first, &last, &gender, &birth, &ticketFlightID, &ticketDeparture); err != nil {
			rows.Close()
			return nil, err
		}
		tickets = append(tickets, map[string]any{
			"ticketCode": code, "class": class, "price": price, "status": tstatus, "seatCode": seat,
			"passengerName": strings.TrimSpace(last + " " + first), "gender": gender,
			"type": passengerTypeFromBirth(birth, ticketDeparture.In(ictZone)), "flightId": fmt.Sprint(ticketFlightID),
		})
	}
	rows.Close()
	if err := rows.Err(); err != nil {
		return nil, err
	}

	out := map[string]any{
		"bookingId": fmt.Sprint(bookingID), "pnr": pnr, "status": status, "totalAmount": total,
		"currency": "VND", "createdAt": created.Format(time.RFC3339),
		"contact": map[string]string{"name": name, "email": email, "phone": phone},
		"flight":  f.toJSON(), "tickets": tickets,
	}
	if returnFlightID != nil {
		back, err := loadFlight(ctx, q, *returnFlightID)
		if err != nil {
			return nil, err
		}
		out["returnFlight"] = back.toJSON()
	}
	if holdUntil != nil {
		out["holdExpiresAt"] = holdUntil.Format(time.RFC3339)
	}

	var method, provider, ref string
	var paidAt time.Time
	err = q.QueryRow(ctx, `
		SELECT method::text, coalesce(provider, ''), coalesce(provider_ref, ''), created_at
		FROM Payments WHERE booking_id = $1 AND status = 'succeeded'
		ORDER BY payment_id DESC LIMIT 1`, bookingID).Scan(&method, &provider, &ref, &paidAt)
	if err == nil {
		out["payment"] = map[string]string{"method": method, "provider": provider,
			"reference": ref, "paidAt": paidAt.Format(time.RFC3339)}
	} else if !errors.Is(err, pgx.ErrNoRows) {
		return nil, err
	}

	var refunded int64
	err = q.QueryRow(ctx, `
		SELECT amount, coalesce(provider_ref, ''), created_at FROM Payments
		WHERE booking_id = $1 AND status = 'refunded' ORDER BY payment_id DESC LIMIT 1`, bookingID).
		Scan(&refunded, &ref, &paidAt)
	if err == nil {
		out["refund"] = map[string]any{"amount": refunded, "fee": total - refunded,
			"reference": ref, "refundedAt": paidAt.Format(time.RFC3339)}
	} else if !errors.Is(err, pgx.ErrNoRows) {
		return nil, err
	}
	return out, nil
}

// ---------------------------------------------------------------------------
// BOOKING_HISTORY
// ---------------------------------------------------------------------------

func (n *NativeStore) History(ctx context.Context, userID int64) (map[string]any, error) {
	if err := n.ExpireHolds(ctx); err != nil {
		return nil, err
	}
	rows, err := n.Pool.Query(ctx, `
		SELECT booking_id FROM Bookings WHERE user_id = $1
		ORDER BY created_at DESC LIMIT 30`, userID)
	if err != nil {
		return nil, err
	}
	ids, err := pgx.CollectRows(rows, pgx.RowTo[int64])
	if err != nil {
		return nil, err
	}
	items := make([]map[string]any, 0, len(ids))
	for _, id := range ids {
		s, err := loadBookingSummary(ctx, n.Pool, id)
		if err != nil {
			return nil, err
		}
		items = append(items, s)
	}
	return map[string]any{"data": items}, nil
}
