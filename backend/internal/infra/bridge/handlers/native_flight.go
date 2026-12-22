package handlers

// native_flight.go - Handler tìm kiếm và so sánh chuyến bay, truy vấn thẳng PostgreSQL.
//
//   FLIGHT_SEARCH  {departureCity, arrivalCity, flightDate, class, adults, children, infants}
//                  -> {data: [{flightId, flightNumber, airline, ..., totalPrice, seatsLeft}]}
//   AIRPORT_LIST   {} -> {data: [{code, city, airport}]}   (ô chọn sân bay của app)
//   FLIGHT_COMPARE {flightIds: [2..4 id], class} -> {data: [giá 3 hạng, hành lý, phí đổi/hủy]}
//
// flightId trả về là CHUỖI (fmt.Sprint): app giữ nguyên chuỗi này rồi gửi lại trong
// SEAT_MAP_GET / BOOKING_CREATE (xem flexInt64 trong handlers.go).

import (
	"context"       // context.Context truyền hạn chót của request vào truy vấn DB.
	"encoding/json" // json.RawMessage: payload chưa giải mã.
	"fmt"           // fmt.Sprintf tạo khóa cache; fmt.Sprint đổi flight_id thành chuỗi.
	"strings"       // strings.ToUpper/TrimSpace chuẩn hóa mã sân bay ("han " -> "HAN").
	"time"          // time.Parse kiểm ngày; time.Now/Before cho hạn cache; RFC3339 khi trả giờ bay.

	"ltm-flight/internal/infra/bridge" // bridge.Router, Session, Msg*, AuthNone.
)

// flightSearchRequest là payload của FLIGHT_SEARCH (tên trường JSON giữ như app gửi).
type flightSearchRequest struct {
	From       string `json:"departureCity"` // mã sân bay đi, vd "HAN"
	To         string `json:"arrivalCity"`   // mã sân bay đến, vd "SGN"
	Date       string `json:"flightDate"`    // "YYYY-MM-DD"
	ReturnDate string `json:"returnDate"`    // "" = một chiều; chỉ kiểm hợp lệ, chiều về app tìm bằng request riêng
	Class      string `json:"class"`         // economy | business | firstClass; trống = economy
	Adults     int    `json:"adults"`
	Children   int    `json:"children"`
	Infants    int    `json:"infants"`
}

// validateFlightSearch kiểm và chuẩn hóa yêu cầu tìm chuyến.
//
// Tham số:
//
//	q     : [IN/OUT] yêu cầu; mã sân bay được viết hoa, Class trống được đặt "economy".
//	today : ngày hiện tại theo giờ Việt Nam (truyền vào để test cố định được).
//
// Trả về: nil nếu hợp lệ; lỗi 400 với message là tên trường sai (vd "flightDate").
func validateFlightSearch(q *flightSearchRequest, today time.Time) error {
	q.From = strings.ToUpper(strings.TrimSpace(q.From))
	q.To = strings.ToUpper(strings.TrimSpace(q.To))
	if q.From == "" {
		return badRequest("departureCity")
	}
	if q.To == "" || q.To == q.From {
		return badRequest("arrivalCity")
	}
	date, err := time.Parse("2006-01-02", q.Date)
	if err != nil {
		return badRequest("flightDate")
	}
	// Chỉ cho tìm từ hôm nay tới tối đa 1 năm sau.
	start := time.Date(today.Year(), today.Month(), today.Day(), 0, 0, 0, 0, time.UTC)
	if date.Before(start) || date.After(start.AddDate(1, 0, 0)) {
		return badRequest("flightDate")
	}
	if q.ReturnDate != "" {
		// Ngày về không được trước ngày đi.
		ret, err := time.Parse("2006-01-02", q.ReturnDate)
		if err != nil || ret.Before(date) || ret.After(start.AddDate(1, 0, 0)) {
			return badRequest("returnDate")
		}
	}
	if q.Class == "" {
		q.Class = "economy"
	}
	if q.Class != "economy" && q.Class != "business" && q.Class != "firstClass" {
		return badRequest("class")
	}
	// Số khách: ít nhất 1 người lớn, tối đa 9 người có ghế, mỗi em bé cần một người lớn bế.
	if q.Adults < 1 {
		return badRequest("adults")
	}
	if q.Children < 0 || q.Adults+q.Children > 9 {
		return badRequest("children")
	}
	if q.Infants < 0 || q.Infants > q.Adults {
		return badRequest("infants")
	}
	return nil
}

// registerNativeFlight đăng ký FLIGHT_SEARCH, AIRPORT_LIST, FLIGHT_COMPARE (gọi từ registerFlight).
// Cả ba đều AuthNone: khách chưa đăng nhập vẫn tìm và so sánh chuyến được.
func registerNativeFlight(r *bridge.Router, n *NativeStore) {
	// FLIGHT_SEARCH: tìm chuyến một chiều theo sân bay, ngày, hạng và số khách.
	r.Handle(bridge.MsgFlightSearch, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q flightSearchRequest
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		// Ngày "hôm nay" tính theo giờ Việt Nam (UTC+7), không theo giờ của máy chạy server.
		if err := validateFlightSearch(&q, time.Now().In(time.FixedZone("ICT", 7*3600))); err != nil {
			return nil, err
		}
		// Mã sân bay phải có thật, để báo đúng ô nhập sai thay vì trả danh sách rỗng.
		for _, p := range [][2]string{{q.From, "departureCity"}, {q.To, "arrivalCity"}} {
			var exists bool
			if err := n.Pool.QueryRow(ctx, `SELECT EXISTS(SELECT 1 FROM Airports WHERE code=$1)`, p[0]).Scan(&exists); err != nil {
				return nil, err
			}
			if !exists {
				return nil, badRequest(p[1])
			}
		}

		// Cache kết quả 30 giây theo đúng bộ tham số: nhiều người tìm cùng tuyến cùng ngày thì
		// chỉ truy vấn DB một lần. seatMapChanged (booking_store.go) xóa cache khi ghế đổi.
		key := fmt.Sprintf("%s|%s|%s|%s|%d|%d|%d", q.From, q.To, q.Date, q.Class, q.Adults, q.Children, q.Infants)
		n.mu.Lock()
		cached, ok := n.cache[key]
		n.mu.Unlock()
		if ok && time.Now().Before(cached.until) {
			return map[string]any{"data": cached.data}, nil
		}

		// Ghế còn lại của một hạng = số ghế của hạng đó - số vé đang chiếm ghế.
		// Vé chiếm ghế: vé Active/CheckedIn, hoặc vé chưa hủy của đơn còn đang giữ chỗ (hold chưa hết hạn).
		// Điều kiện ở cuối WHERE dùng lại công thức này để bỏ các chuyến không đủ chỗ cho
		// adults+children (em bé không chiếm ghế).
		rows, err := n.Pool.Query(ctx, `SELECT f.flight_id,f.flight_number,a.name,da.code,aa.code,f.departure_time,f.arrival_time,fa.class::text,fa.price,
			(fa.seats_total-COALESCE((SELECT count(*) FROM Tickets t LEFT JOIN Bookings b ON b.booking_id=t.booking_id
				WHERE t.flight_id=f.flight_id AND t.flight_class=fa.class
				AND (t.status IN ('Active','CheckedIn') OR (b.hold_expires_at>now() AND b.hold_expires_at IS NOT NULL AND t.status<>'Cancelled'))),0))::int
			FROM Flights f JOIN FlightFares fa ON fa.flight_id=f.flight_id JOIN Airlines a ON a.airline_id=f.airline_id
			JOIN Airports da ON da.name=f.departure_airport JOIN Airports aa ON aa.name=f.arrival_airport
			WHERE da.code=$1 AND aa.code=$2 AND (f.departure_time AT TIME ZONE 'Asia/Ho_Chi_Minh')::date=$3
			AND f.departure_time>now() AND f.status<>'Cancelled' AND fa.class::text=$4
			AND fa.seats_total-COALESCE((SELECT count(*) FROM Tickets t LEFT JOIN Bookings b ON b.booking_id=t.booking_id
				WHERE t.flight_id=f.flight_id AND t.flight_class=fa.class
				AND (t.status IN ('Active','CheckedIn') OR (b.hold_expires_at>now() AND b.hold_expires_at IS NOT NULL AND t.status<>'Cancelled'))),0)>=$5
			ORDER BY f.departure_time`, q.From, q.To, q.Date, q.Class, q.Adults+q.Children)
		if err != nil {
			return nil, err
		}
		defer rows.Close()
		items := make([]map[string]any, 0) // make thay vì nil để JSON là [] chứ không phải null
		for rows.Next() {
			var id int64
			var number, airline, from, to, class string
			var dep, arr time.Time
			var price int64
			var seats int
			if err := rows.Scan(&id, &number, &airline, &from, &to, &dep, &arr, &class, &price, &seats); err != nil {
				return nil, err
			}
			// Tổng tiền theo phần trăm giá vé: người lớn 100%, trẻ em 75%, em bé 10%.
			total := price * int64(q.Adults*100+q.Children*75+q.Infants*10) / 100
			items = append(items, map[string]any{
				"flightId": fmt.Sprint(id), "flightNumber": number, "airline": airline,
				"departureCity": from, "arrivalCity": to,
				"departureTime": dep.Format(time.RFC3339), "arrivalTime": arr.Format(time.RFC3339),
				"durationMinutes": int(arr.Sub(dep).Minutes()),
				"class":           class, "basePrice": price, "totalPrice": total, "seatsLeft": seats,
			})
		}
		if err := rows.Err(); err != nil {
			return nil, err
		}

		// Lưu cache. Quá 256 khóa thì xóa sạch làm lại, để cache không phình mãi.
		n.mu.Lock()
		if n.cache == nil || len(n.cache) > 256 {
			n.cache = make(map[string]searchCache)
		}
		n.cache[key] = searchCache{time.Now().Add(30 * time.Second), items}
		n.mu.Unlock()
		return map[string]any{"data": items}, nil
	})

	// AIRPORT_LIST: danh sách sân bay cho ô chọn điểm đi/đến của app.
	r.Handle(bridge.MsgAirportList, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		rows, err := n.Pool.Query(ctx, `SELECT code,city,name FROM Airports ORDER BY city,name`)
		if err != nil {
			return nil, err
		}
		defer rows.Close()
		items := make([]map[string]string, 0)
		for rows.Next() {
			var code, city, name string
			if err := rows.Scan(&code, &city, &name); err != nil {
				return nil, err
			}
			items = append(items, map[string]string{"code": code, "city": city, "airport": name})
		}
		return map[string]any{"data": items}, rows.Err()
	})

	// FLIGHT_COMPARE: so sánh 2-4 chuyến cạnh nhau (giá 3 hạng + hành lý, phí đổi/hủy của hạng đang xem).
	r.Handle(bridge.MsgFlightCompare, bridge.AuthNone, func(ctx context.Context, s *bridge.Session, raw json.RawMessage) (any, error) {
		var q struct {
			IDs   []int64 `json:"flightIds"`
			Class string  `json:"class"`
		}
		if err := decode(raw, &q); err != nil {
			return nil, err
		}
		if q.Class == "" {
			q.Class = "economy"
		}
		if q.Class != "economy" && q.Class != "business" && q.Class != "firstClass" {
			return nil, badRequest("class")
		}
		// 2 đến 4 chuyến, id dương và không trùng nhau.
		if len(q.IDs) < 2 || len(q.IDs) > 4 {
			return nil, badRequest("flightIds")
		}
		seen := map[int64]bool{}
		for _, id := range q.IDs {
			if id <= 0 || seen[id] {
				return nil, badRequest("flightIds")
			}
			seen[id] = true
		}

		// Mỗi chuyến một dòng: GROUP BY chuyến, MAX(...) FILTER (WHERE hạng=...) xoay các dòng
		// FlightFares (mỗi hạng một dòng) thành cột. Hạng chuyến không bán thì cột đó NULL.
		rows, err := n.Pool.Query(ctx, `SELECT f.flight_id,a.name,f.departure_time,f.arrival_time,
			MAX(fa.price) FILTER (WHERE fa.class='economy'),
			MAX(fa.price) FILTER (WHERE fa.class='business'),
			MAX(fa.price) FILTER (WHERE fa.class='firstClass'),
			MAX(fa.checked_baggage_kg) FILTER (WHERE fa.class::text=$2),
			MAX(fa.change_fee) FILTER (WHERE fa.class::text=$2),
			MAX(fa.cancel_fee) FILTER (WHERE fa.class::text=$2)
			FROM Flights f JOIN Airlines a ON a.airline_id=f.airline_id LEFT JOIN FlightFares fa ON fa.flight_id=f.flight_id
			WHERE f.flight_id=ANY($1) GROUP BY f.flight_id,a.name`, q.IDs, q.Class)
		if err != nil {
			return nil, err
		}
		defer rows.Close()
		items := make([]map[string]any, 0)
		for rows.Next() {
			var id int64
			var airline string
			var dep, arr time.Time
			var economy, business, first *int64 // con trỏ: NULL (hạng không bán) thành null trong JSON
			var baggage, change, cancel *int64
			if err := rows.Scan(&id, &airline, &dep, &arr, &economy, &business, &first, &baggage, &change, &cancel); err != nil {
				return nil, err
			}
			items = append(items, map[string]any{
				"flightId": fmt.Sprint(id), "airline": airline,
				"departureTime": dep.Format(time.RFC3339), "arrivalTime": arr.Format(time.RFC3339),
				"durationMinutes": int(arr.Sub(dep).Minutes()),
				"economyPrice":    economy, "businessPrice": business, "firstPrice": first,
				"checkedBaggageKg": baggage, "changeFee": change, "cancelFee": cancel,
			})
		}
		if err := rows.Err(); err != nil {
			return nil, err
		}
		// Thiếu dòng nghĩa là có id không tồn tại.
		if len(items) != len(q.IDs) {
			return nil, badRequest("flightIds")
		}
		return map[string]any{"data": items}, nil
	})
}
