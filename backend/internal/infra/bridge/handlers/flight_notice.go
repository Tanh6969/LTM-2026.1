package handlers

// flight_notice.go: thong bao cho khach (Tuan Anh). Chi co hai loai, deu do server tu tao:
//
//   - BOOKING_CONFIRMED: thanh toan thanh cong (tao trong Pay, booking_store.go)
//   - STATUS_CHANGED   : chuyen sap khoi hanh, truoc gio bay 40 phut (AdvanceFlightStatuses)
//
//   AdvanceFlightStatuses -> chay moi phut: On Time -> Boarding -> Takeoff -> Landed theo gio
//   ListNotifications     -> NOTIFY_LIST           hop thong bao cua thanh vien
//   MarkNotificationsRead -> NOTIFY_MARK_READ
//
// Khong mat tin khi khach offline: thong bao duoc GHI VAO DB trong cung transaction voi thay doi,
// commit xong moi PUSH. PUSH chi de khach dang mo app thay ngay; ai offline thi lan noi lai sau
// se doc du bang NOTIFY_LIST.

import (
	"context"
	"fmt"
	"time"

	"github.com/jackc/pgx/v5"
	"ltm-flight/internal/infra/bridge"
)

const noticeListLimit = 50

// notice la mot dong Notifications, du du lieu de PUSH hoac tra ve NOTIFY_LIST.
// Thu tu truong khop voi cau SELECT trong ListNotifications.
type notice struct {
	ID        int64
	UserID    *int64 // nil = khach vang lai, khong co hop thong bao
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
func notifyFlight(ctx context.Context, tx pgx.Tx, flightID int64, kind, title, message string) ([]notice, error) {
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
	return out, rows.Err()
}

// ---------------------------------------------------------------------------
// Bo lap lich trang thai chuyen bay
// ---------------------------------------------------------------------------

// statusNotice: chi bao mot lan khi chuyen chuyen sang Boarding (truoc gio bay 40 phut).
// Cat canh / ha canh chi cap nhat trang thai, khong gui thong bao.
func statusNotice(number, status string, dep time.Time) (title, message string, ok bool) {
	if status != "Boarding" {
		return "", "", false
	}
	return "Chuyến " + number + " sắp khởi hành",
		fmt.Sprintf("Mời bạn ra cửa khởi hành. Chuyến %s cất cánh lúc %s.", number, dep.In(ictZone).Format("15:04")), true
}

// AdvanceFlightStatuses duoc goi moi phut tu main. Chuyen da Landed khong bi dung toi.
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
	for _, c := range changes {
		title, message, ok := statusNotice(c.Number, c.Status, c.Dep)
		if !ok {
			continue
		}
		list, err := notifyFlight(ctx, tx, c.ID, "STATUS_CHANGED", title, message)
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
