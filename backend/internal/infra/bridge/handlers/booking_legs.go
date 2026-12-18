package handlers

import (
	"context"
	"strings"
	"time"

	"github.com/jackc/pgx/v5"
)

type bookingLeg struct {
	id        int64
	fare      int64
	returnLeg bool
}

func legCodes(passengers []passengerInput, returnLeg bool) []string {
	codes := make([]string, 0, len(passengers))
	for _, p := range passengers {
		code := p.SeatCode
		if returnLeg {
			code = p.ReturnSeatCode
		}
		if code != "" {
			codes = append(codes, code)
		}
	}
	return codes
}

func validateLegSeats(ctx context.Context, tx pgx.Tx, flightID int64, class string, codes []string) error {
	rows, err := tx.Query(ctx, `SELECT seat_code,class::text FROM Seats WHERE flight_id=$1 AND seat_code=ANY($2)`, flightID, codes)
	if err != nil {
		return err
	}
	classes := map[string]string{}
	for rows.Next() {
		var code, seatClass string
		if err := rows.Scan(&code, &seatClass); err != nil {
			rows.Close()
			return err
		}
		classes[code] = seatClass
	}
	if err := rows.Err(); err != nil {
		rows.Close()
		return err
	}
	rows.Close()
	for _, code := range codes {
		seatClass, ok := classes[code]
		if !ok {
			return badRequest("SEAT_NOT_FOUND:" + code)
		}
		if seatClass != class {
			return badRequest("SEAT_CLASS_MISMATCH:" + code)
		}
	}
	return nil
}

// seatTakenPrefix: ma loi khi ghe vua bi nguoi khac giu. Chieu ve dung "RETURN_SEAT_TAKEN:" vi
// cung mot ma ghe (vd 12A) co o ca hai chuyen, client can biet bo chon ghe o chieu nao.
func seatTakenPrefix(returnLeg bool) string {
	if returnLeg {
		return "RETURN_SEAT_TAKEN:"
	}
	return "SEAT_TAKEN:"
}

func holdLegSeats(ctx context.Context, tx pgx.Tx, leg bookingLeg, codes []string, bookingID int64, until time.Time) (map[string]int64, error) {
	flightID := leg.id
	rows, err := tx.Query(ctx, `UPDATE Seats SET status='held',held_until=$4,held_by_booking=$3
		WHERE flight_id=$1 AND seat_code=ANY($2)
		AND (status='available' OR (status='held' AND (held_until IS NULL OR held_until<=now())))
		RETURNING seat_code,seat_id`, flightID, codes, bookingID, until)
	if err != nil {
		return nil, err
	}
	ids := map[string]int64{}
	for rows.Next() {
		var code string
		var id int64
		if err := rows.Scan(&code, &id); err != nil {
			rows.Close()
			return nil, err
		}
		ids[code] = id
	}
	if err := rows.Err(); err != nil {
		rows.Close()
		return nil, err
	}
	rows.Close()
	if len(ids) != len(codes) {
		var taken []string
		for _, code := range codes {
			if _, ok := ids[code]; !ok {
				taken = append(taken, code)
			}
		}
		return nil, conflict(seatTakenPrefix(leg.returnLeg) + strings.Join(taken, ","))
	}
	return ids, nil
}
