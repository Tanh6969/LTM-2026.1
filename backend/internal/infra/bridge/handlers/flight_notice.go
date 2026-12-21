package handlers

// flight_notice.go: thong bao ve chuyen bay (Tuan Anh).
//
//   DisruptFlight         -> ADMIN_FLIGHT_DISRUPT  admin bao tre / huy / doi gio bay
//   AdvanceFlightStatuses -> chay moi phut: On Time -> Boarding -> Takeoff -> Landed theo gio
//   ListNotifications     -> NOTIFY_LIST           hop thong bao cua thanh vien
//   MarkNotificationsRead -> NOTIFY_MARK_READ
//
// Khong mat tin khi khach offline: thong bao duoc GHI VAO DB trong cung transaction voi thay doi
// chuyen bay, commit xong moi PUSH. PUSH chi de khach dang mo app thay ngay; ai offline thi lan
// noi lai sau se doc du bang NOTIFY_LIST.
//
// Thu tu khoa: luon khoa dong Flights TRUOC, Bookings sau (giong Pay va CancelBooking) de hai
// transaction khong cho nhau thanh vong (deadlock).

import (
	"context"
	"errors"
	"fmt"
	"strings"
	"time"

	"github.com/jackc/pgx/v5"
	"ltm-flight/internal/infra/bridge"
)

const (
	maxDelayMinutes = 24 * 60
	noticeListLimit = 50
)

// notice la mot dong Notifications, du du lieu de PUSH hoac tra ve NOTIFY_LIST.
// Thu tu truong khop voi cau SELECT trong ListNotifications.
type notice struct {
	ID        int64
	UserID    *int64 // nil = khach vang lai, khong PUSH duoc (da co SMS mo phong)
	PNR       string
	FlightID  int64
	Type      string
	Title     string
	Message   string
	IsRead    bool
	CreatedAt time.Time
}

func (x notice) toJSON() map[string]any {
	return map[string]any{
		"notificationId": fmt.Sprint(x.ID), "pnr": x.PNR, "flightId": fmt.Sprint(x.FlightID),
		"type": x.Type, "title": x.Title, "message": x.Message, "isRead": x.IsRead,
		"createdAt": x.CreatedAt.Format(time.RFC3339),
	}
}

// pushNotices gui PUSH cho cac thanh vien dang online. Chi goi SAU khi commit.
// Chay nen vi PushToUser kiem tra lai phien trong DB cho tung ket noi.
func (n *NativeStore) pushNotices(list []notice) {
	if n.PushUser == nil || len(list) == 0 {
		return
	}
	go func() {
		for _, x := range list {
			if x.UserID != nil {
				n.PushUser(*x.UserID, bridge.MsgFlightNotice, x.toJSON())
			}
		}
	}()
}

// notifyFlight tao thong bao cho moi don da thanh toan co chuyen nay (chieu di hoac chieu ve).
// sms khac rong thi xep them SMS mo phong toi so lien he, ke ca khach vang lai.
func notifyFlight(ctx context.Context, tx pgx.Tx, flightID int64, kind, title, message, sms string) ([]notice, error) {
	rows, err := tx.Query(ctx, `
		WITH created AS (
		  INSERT INTO Notifications (user_id, booking_id, flight_id, type, title, message)
		  SELECT user_id, booking_id, $1::bigint, $2::text::notification_type, $3::text, $4::text
		  FROM Bookings
		  WHERE status = 'confirmed' AND (departure_flight_id = $1 OR return_flight_id = $1)
		  RETURNING notification_id, user_id, booking_id, created_at
		)
		SELECT c.notification_id, c.user_id, b.pnr, c.created_at
		FROM created c JOIN Bookings b ON b.booking_id = c.booking_id`,
		flightID, kind, title, message)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	var out []notice
	for rows.Next() {
		x := notice{FlightID: flightID, Type: kind, Title: title, Message: message}
		if err := rows.Scan(&x.ID, &x.UserID, &x.PNR, &x.CreatedAt); err != nil {
			return nil, err
		}
		out = append(out, x)
	}
	if err := rows.Err(); err != nil {
		return nil, err
	}
	rows.Close() // phai doc xong truoc khi chay lenh tiep theo tren cung transaction
	if sms == "" {
		return out, nil
	}
	_, err = tx.Exec(ctx, `
		INSERT INTO SmsOutbox (booking_id, phone, message)
		SELECT booking_id, contact_phone, 'PNR ' || pnr || ': ' || $2::text
		FROM Bookings
		WHERE status = 'confirmed' AND (departure_flight_id = $1 OR return_flight_id = $1)`, flightID, sms)
	return out, err
}

// ---------------------------------------------------------------------------
// ADMIN_FLIGHT_DISRUPT
// ---------------------------------------------------------------------------

type disruptRequest struct {
	FlightNumber string `json:"flightNumber"`
	Action       string `json:"action"`       // delay | cancel | reschedule
	DelayMinutes int    `json:"delayMinutes"` // voi delay: cong them vao gio bay hien tai
	NewDeparture string `json:"newDeparture"` // voi reschedule: "YYYY-MM-DD HH:MM" gio Viet Nam
	Reason       string `json:"reason"`
}

// disruption la ket qua tinh toan thuan (khong cham DB) cua mot su co.
type disruption struct {
	Status             string
	Departure, Arrival time.Time
	Kind               string // gia tri notification_type
	Title, Message     string // tieng Viet co dau, hien trong app
	SMS                string // khong dau
}

func planDisruption(q disruptRequest, number string, dep, arr, now time.Time) (disruption, error) {
	const layout = "15:04 02/01/2006"
	d := disruption{Departure: dep, Arrival: arr}
	old := dep.In(ictZone).Format(layout)
	switch q.Action {
	case "delay":
		if q.DelayMinutes < 1 || q.DelayMinutes > maxDelayMinutes {
			return d, badRequest("INVALID_DELAY")
		}
		shift := time.Duration(q.DelayMinutes) * time.Minute
		d.Departure, d.Arrival = dep.Add(shift), arr.Add(shift)
		next := d.Departure.In(ictZone).Format(layout)
		d.Status, d.Kind = "Delayed", "DELAYED"
		d.Title = "Chuyến " + number + " bị trễ"
		d.Message = fmt.Sprintf("Chuyến %s trễ %d phút. Giờ khởi hành mới: %s (trước đó: %s).", number, q.DelayMinutes, next, old)
		d.SMS = fmt.Sprintf("Chuyen %s tre %d phut, gio bay moi %s", number, q.DelayMinutes, next)
	case "reschedule":
		newDep, err := time.ParseInLocation("2006-01-02 15:04", strings.TrimSpace(q.NewDeparture), ictZone)
		if err != nil || !newDep.After(now) || newDep.After(now.AddDate(1, 0, 0)) || newDep.Equal(dep) {
			return d, badRequest("INVALID_NEW_DEPARTURE")
		}
		d.Departure, d.Arrival = newDep, newDep.Add(arr.Sub(dep))
		next := newDep.Format(layout)
		d.Status, d.Kind = "On Time", "RESCHEDULED"
		d.Title = "Chuyến " + number + " đổi giờ bay"
		d.Message = fmt.Sprintf("Chuyến %s đổi giờ khởi hành từ %s sang %s.", number, old, next)
		d.SMS = fmt.Sprintf("Chuyen %s doi gio bay tu %s sang %s", number, old, next)
	case "cancel":
		d.Status, d.Kind = "Cancelled", "CANCELLED"
		d.Title = "Chuyến " + number + " bị hủy"
		d.Message = fmt.Sprintf("Chuyến %s lúc %s đã bị hủy. Bạn có thể hủy vé của chuyến này mà không mất phí.", number, old)
		d.SMS = fmt.Sprintf("Chuyen %s luc %s da bi huy, huy ve khong mat phi", number, old)
	default:
		return d, badRequest("INVALID_ACTION")
	}
	if q.Reason != "" {
		d.Message += " Lý do: " + q.Reason
	}
	return d, nil
}

func (n *NativeStore) DisruptFlight(ctx context.Context, adminID int64, q disruptRequest) (map[string]any, error) {
	q.FlightNumber = strings.ToUpper(strings.TrimSpace(q.FlightNumber))
	q.Reason = strings.TrimSpace(q.Reason)
	if q.FlightNumber == "" {
		return nil, badRequest("FLIGHT_NOT_FOUND")
	}
	if len([]rune(q.Reason)) > 300 {
		return nil, badRequest("INVALID_REASON")
	}
	tx, err := n.Pool.Begin(ctx)
	if err != nil {
		return nil, err
	}
	defer tx.Rollback(ctx)

	var id int64
	var status, number string
	var dep, arr time.Time
	err = tx.QueryRow(ctx, `SELECT flight_id, flight_number, status::text, departure_time, arrival_time
		FROM Flights WHERE upper(flight_number) = $1 FOR NO KEY UPDATE`, q.FlightNumber).
		Scan(&id, &number, &status, &dep, &arr)
	if errors.Is(err, pgx.ErrNoRows) {
		return nil, notFound("FLIGHT_NOT_FOUND")
	}
	if err != nil {
		return nil, err
	}
	now := time.Now()
	if status == "Cancelled" {
		return nil, conflict("FLIGHT_ALREADY_CANCELLED")
	}
	if !dep.After(now) {
		return nil, conflict("FLIGHT_DEPARTED")
	}
	d, err := planDisruption(q, number, dep, arr, now)
	if err != nil {
		return nil, err
	}
	if _, err := tx.Exec(ctx, `UPDATE Flights SET status = $2::text::flight_status, departure_time = $3, arrival_time = $4
		WHERE flight_id = $1`, id, d.Status, d.Departure, d.Arrival); err != nil {
		return nil, err
	}
	if _, err := tx.Exec(ctx, `
		INSERT INTO FlightStatusHistory (flight_id, old_status, new_status, old_departure_time, new_departure_time, reason, changed_by)
		VALUES ($1, $2::text::flight_status, $3::text::flight_status, $4, $5, NULLIF($6::text, ''), $7)`,
		id, status, d.Status, dep, d.Departure, q.Reason, adminID); err != nil {
		return nil, err
	}
	notices, err := notifyFlight(ctx, tx, id, d.Kind, d.Title, d.Message, d.SMS)
	if err != nil {
		return nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return nil, err
	}
	n.seatMapChanged(id) // gio bay/trang thai doi: xoa cache tim kiem
	n.pushNotices(notices)
	return map[string]any{
		"flightId": fmt.Sprint(id), "flightNumber": number, "status": d.Status,
		"departureTime": d.Departure.Format(time.RFC3339), "arrivalTime": d.Arrival.Format(time.RFC3339),
		"notified": len(notices),
	}, nil
}

// ---------------------------------------------------------------------------
// Bo lap lich trang thai chuyen bay
// ---------------------------------------------------------------------------

// statusNotice tra ve noi dung thong bao cho trang thai tu dong; ok=false neu khong can bao.
// Server tat lau roi bat lai se cap nhat hang loat chuyen cu: su kien da qua hon 10 phut thi
// chi cap nhat trang thai, khong lam phien khach.
func statusNotice(number, status string, dep, arr, now time.Time) (title, message string, ok bool) {
	const fresh = 10 * time.Minute
	switch status {
	case "Boarding":
		return "Chuyến " + number + " bắt đầu lên máy bay",
			fmt.Sprintf("Mời bạn ra cửa khởi hành. Chuyến %s cất cánh lúc %s.", number, dep.In(ictZone).Format("15:04")), true
	case "Takeoff":
		return "Chuyến " + number + " đã cất cánh",
			fmt.Sprintf("Dự kiến hạ cánh lúc %s.", arr.In(ictZone).Format("15:04")), now.Sub(dep) <= fresh
	case "Landed":
		return "Chuyến " + number + " đã hạ cánh", "Cảm ơn bạn đã bay cùng chúng tôi.", now.Sub(arr) <= fresh
	}
	return "", "", false
}

// AdvanceFlightStatuses duoc goi moi phut tu main. Chuyen Cancelled/Landed khong bi dung toi.
func (n *NativeStore) AdvanceFlightStatuses(ctx context.Context) error {
	tx, err := n.Pool.Begin(ctx)
	if err != nil {
		return err
	}
	defer tx.Rollback(ctx)
	rows, err := tx.Query(ctx, `
		WITH target AS (
		  SELECT flight_id, status AS old_status,
		         CASE WHEN now() >= arrival_time THEN 'Landed'::flight_status
		              WHEN now() >= departure_time THEN 'Takeoff'::flight_status
		              ELSE 'Boarding'::flight_status END AS new_status
		  FROM Flights
		  WHERE status NOT IN ('Cancelled', 'Landed') AND departure_time <= now() + interval '40 minutes'
		  ORDER BY flight_id
		  FOR NO KEY UPDATE
		), changed AS (
		  UPDATE Flights f SET status = t.new_status FROM target t
		  WHERE f.flight_id = t.flight_id AND t.new_status <> t.old_status
		  RETURNING f.flight_id, f.flight_number, t.old_status, f.status, f.departure_time, f.arrival_time
		), history AS (
		  INSERT INTO FlightStatusHistory (flight_id, old_status, new_status, reason)
		  SELECT flight_id, old_status, status, 'auto' FROM changed
		)
		SELECT flight_id, flight_number, status::text, departure_time, arrival_time FROM changed`)
	if err != nil {
		return err
	}
	type change struct {
		ID             int64
		Number, Status string
		Dep, Arr       time.Time
	}
	changes, err := pgx.CollectRows(rows, pgx.RowToStructByPos[change])
	if err != nil || len(changes) == 0 {
		return err
	}
	var all []notice
	now := time.Now()
	for _, c := range changes {
		title, message, ok := statusNotice(c.Number, c.Status, c.Dep, c.Arr, now)
		if !ok {
			continue
		}
		list, err := notifyFlight(ctx, tx, c.ID, "STATUS_CHANGED", title, message, "")
		if err != nil {
			return err
		}
		all = append(all, list...)
	}
	if err := tx.Commit(ctx); err != nil {
		return err
	}
	n.pushNotices(all)
	return nil
}

// ---------------------------------------------------------------------------
// NOTIFY_LIST / NOTIFY_MARK_READ
// ---------------------------------------------------------------------------

func (n *NativeStore) unreadCount(ctx context.Context, userID int64) (count int, err error) {
	err = n.Pool.QueryRow(ctx, `SELECT count(*) FROM Notifications WHERE user_id = $1 AND NOT is_read`, userID).Scan(&count)
	return
}

func (n *NativeStore) ListNotifications(ctx context.Context, userID int64) (map[string]any, error) {
	rows, err := n.Pool.Query(ctx, `
		SELECT n.notification_id, n.user_id, coalesce(b.pnr, ''), coalesce(n.flight_id, 0), n.type::text,
		       n.title, coalesce(n.message, ''), n.is_read, n.created_at
		FROM Notifications n LEFT JOIN Bookings b ON b.booking_id = n.booking_id
		WHERE n.user_id = $1 ORDER BY n.created_at DESC, n.notification_id DESC LIMIT $2`, userID, noticeListLimit)
	if err != nil {
		return nil, err
	}
	list, err := pgx.CollectRows(rows, pgx.RowToStructByPos[notice])
	if err != nil {
		return nil, err
	}
	items := make([]map[string]any, 0, len(list))
	for _, x := range list {
		items = append(items, x.toJSON())
	}
	unread, err := n.unreadCount(ctx, userID)
	if err != nil {
		return nil, err
	}
	return map[string]any{"data": items, "unread": unread}, nil
}

// MarkNotificationsRead: id = 0 la danh dau tat ca. Dieu kien user_id chan viec sua thong bao nguoi khac.
func (n *NativeStore) MarkNotificationsRead(ctx context.Context, userID, id int64) (map[string]any, error) {
	if _, err := n.Pool.Exec(ctx, `UPDATE Notifications SET is_read = TRUE
		WHERE user_id = $1 AND NOT is_read AND ($2::bigint = 0 OR notification_id = $2)`, userID, id); err != nil {
		return nil, err
	}
	unread, err := n.unreadCount(ctx, userID)
	if err != nil {
		return nil, err
	}
	return map[string]any{"unread": unread}, nil
}
