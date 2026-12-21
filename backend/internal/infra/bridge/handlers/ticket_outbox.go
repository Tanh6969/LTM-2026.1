package handlers

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"html/template"
	"log"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/go-pdf/fpdf"
	"github.com/jackc/pgx/v5"
	"github.com/skip2/go-qrcode"
	"golang.org/x/image/font/gofont/goregular"
)

// Both rows are inserted with the successful payment, so a crash after commit
// cannot lose the ticket generation or simulated SMS job.
func enqueueTicketNotices(ctx context.Context, tx pgx.Tx, bookingID int64, resend bool) error {
	var pnr, phone string
	if err := tx.QueryRow(ctx, `SELECT pnr,contact_phone FROM Bookings WHERE booking_id=$1 AND status='confirmed'`, bookingID).Scan(&pnr, &phone); err != nil {
		return err
	}
	rows, err := tx.Query(ctx, `SELECT ticket_code FROM Tickets WHERE booking_id=$1 AND status='Active' ORDER BY ticket_id`, bookingID)
	if err != nil {
		return err
	}
	var codes []string
	for rows.Next() {
		var code string
		if err := rows.Scan(&code); err != nil {
			rows.Close()
			return err
		}
		codes = append(codes, code)
	}
	if err := rows.Err(); err != nil {
		rows.Close()
		return err
	}
	rows.Close()
	if len(codes) == 0 {
		return fmt.Errorf("booking %d has no active tickets", bookingID)
	}
	if _, err := tx.Exec(ctx, `INSERT INTO TicketOutbox(booking_id,is_resend) VALUES($1,$2)`, bookingID, resend); err != nil {
		return err
	}
	message := fmt.Sprintf("Ve dien tu PNR %s, ma ve %s", pnr, strings.Join(codes, ", "))
	if resend {
		message = "Gui lai: " + message
	}
	_, err = tx.Exec(ctx, `INSERT INTO SmsOutbox(booking_id,phone,message) VALUES($1,$2,$3)`, bookingID, phone, message)
	return err
}

func (n *NativeStore) ResendTicket(ctx context.Context, q bookingRefRequest) (map[string]any, error) {
	q.PNR = strings.ToUpper(strings.TrimSpace(q.PNR))
	q.Email = strings.ToLower(strings.TrimSpace(q.Email))
	if len(q.PNR) != 6 || !emailPattern.MatchString(q.Email) {
		return nil, badRequest("INVALID_BOOKING_REF")
	}
	tx, err := n.Pool.Begin(ctx)
	if err != nil {
		return nil, err
	}
	defer tx.Rollback(ctx)
	id, _, status, _, err := lockBooking(ctx, tx, q.PNR, q.Email)
	if err != nil {
		return nil, err
	}
	if status != "confirmed" {
		return nil, conflict("BOOKING_NOT_CONFIRMED")
	}
	var recent bool
	if err := tx.QueryRow(ctx, `SELECT EXISTS(SELECT 1 FROM TicketOutbox WHERE booking_id=$1 AND is_resend AND created_at>now()-interval '1 minute')`, id).Scan(&recent); err != nil {
		return nil, err
	}
	if recent {
		return nil, conflict("TICKET_RESEND_TOO_SOON")
	}
	if err := enqueueTicketNotices(ctx, tx, id, true); err != nil {
		return nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return nil, err
	}
	return map[string]any{"pnr": q.PNR, "status": "queued", "emailEnabled": n.MailerAddress != ""}, nil
}

type ticketArtifact struct {
	PNR          string
	Contact      string
	ContactEmail string
	Legs         []ticketLegInfo
	Tickets      []ticketItemInfo
}
type ticketLegInfo struct{ ID, Number, From, To, Departure string }
type ticketItemInfo struct{ Code, Passenger, Seat, Leg string }

// displayTime doi "2026-12-21T06:00:00+07:00" thanh "06:00 21/12/2026" cho nguoi doc ve.
func displayTime(s string) string {
	t, err := time.Parse(time.RFC3339, s)
	if err != nil {
		return s
	}
	return t.Format("15:04 02/01/2006")
}

func ticketData(ctx context.Context, q dbq, bookingID int64) (ticketArtifact, error) {
	summary, err := loadBookingSummary(ctx, q, bookingID)
	if err != nil {
		return ticketArtifact{}, err
	}
	data := ticketArtifact{PNR: summary["pnr"].(string)}
	contact := summary["contact"].(map[string]string)
	data.Contact = contact["name"]
	data.ContactEmail = contact["email"]
	legs := []map[string]any{summary["flight"].(map[string]any)}
	if back, ok := summary["returnFlight"]; ok {
		legs = append(legs, back.(map[string]any))
	}
	for _, f := range legs {
		data.Legs = append(data.Legs, ticketLegInfo{ID: f["flightId"].(string), Number: f["flightNumber"].(string),
			From: f["departureCityName"].(string), To: f["arrivalCityName"].(string), Departure: displayTime(f["departureTime"].(string))})
	}
	for _, t := range summary["tickets"].([]map[string]any) {
		if t["status"] != "Active" {
			continue
		}
		legName := ""
		for _, leg := range data.Legs {
			if leg.ID == t["flightId"] {
				legName = leg.Number
				break
			}
		}
		data.Tickets = append(data.Tickets, ticketItemInfo{Code: t["ticketCode"].(string), Passenger: t["passengerName"].(string), Seat: t["seatCode"].(string), Leg: legName})
	}
	if len(data.Tickets) == 0 {
		return ticketArtifact{}, fmt.Errorf("booking %d has no active tickets", bookingID)
	}
	return data, nil
}

var ticketTemplate = template.Must(template.New("ticket").Parse(`<!doctype html><html lang="vi"><head><meta charset="utf-8"><title>Vé {{.PNR}}</title></head><body><h1>Vé điện tử - {{.PNR}}</h1><p>Liên hệ: {{.Contact}} ({{.ContactEmail}})</p><h2>Hành trình</h2><ul>{{range .Legs}}<li>{{.Number}}: {{.From}} - {{.To}}, {{.Departure}}</li>{{end}}</ul><h2>Hành khách và mã vé</h2><table border="1"><tr><th>Hành khách</th><th>Chuyến</th><th>Mã vé</th><th>Ghế</th></tr>{{range .Tickets}}<tr><td>{{.Passenger}}</td><td>{{.Leg}}</td><td>{{.Code}}</td><td>{{.Seat}}</td></tr>{{end}}</table><p>Mã QR cho từng vé nằm trong file PDF đính kèm.</p></body></html>`))

func renderTicketHTML(data ticketArtifact) (string, error) {
	var b bytes.Buffer
	if err := ticketTemplate.Execute(&b, data); err != nil {
		return "", err
	}
	return b.String(), nil
}

// PDF is written atomically; a retry can reuse a complete file after a DB error.
func renderTicketPDF(data ticketArtifact, outboxID int64) (string, error) {
	dir := os.Getenv("TICKET_OUTPUT_DIR")
	if dir == "" {
		dir = "tickets"
	}
	abs, err := filepath.Abs(dir)
	if err != nil {
		return "", err
	}
	if err := os.MkdirAll(abs, 0o700); err != nil {
		return "", err
	}
	path := filepath.Join(abs, fmt.Sprintf("Ve-%s-%d.pdf", data.PNR, outboxID))
	if _, err := os.Stat(path); err == nil {
		return path, nil
	} else if !os.IsNotExist(err) {
		return "", err
	}
	pdf := fpdf.New("P", "mm", "A4", "")
	pdf.AddUTF8FontFromBytes("GoRegular", "", goregular.TTF)
	for i, ticket := range data.Tickets {
		pdf.AddPage()
		pdf.SetFont("GoRegular", "", 16)
		pdf.Cell(0, 12, "VE DIEN TU / E-TICKET")
		pdf.Ln(15)
		pdf.SetFont("GoRegular", "", 12)
		pdf.Cell(0, 9, "PNR: "+data.PNR)
		pdf.Ln(9)
		pdf.Cell(0, 9, "Hanh khach: "+ticket.Passenger)
		pdf.Ln(9)
		pdf.Cell(0, 9, "Ma ve: "+ticket.Code)
		pdf.Ln(9)
		pdf.Cell(0, 9, "Chuyen: "+ticket.Leg+"   Ghe: "+ticket.Seat)
		pdf.Ln(12)
		for _, leg := range data.Legs {
			if leg.Number == ticket.Leg {
				pdf.MultiCell(0, 8, leg.From+" - "+leg.To+" | "+leg.Departure, "", "L", false)
				break
			}
		}
		png, err := qrcode.Encode("PNR="+data.PNR+";TICKET="+ticket.Code, qrcode.Medium, 256)
		if err != nil {
			return "", err
		}
		name := fmt.Sprintf("qr-%d", i)
		pdf.RegisterImageOptionsReader(name, fpdf.ImageOptions{ImageType: "PNG"}, bytes.NewReader(png))
		pdf.Image(name, 15, 85, 55, 55, false, "PNG", 0, "")
		if pdf.Error() != nil {
			return "", pdf.Error()
		}
	}
	tmp := path + ".tmp"
	if err := pdf.OutputFileAndClose(tmp); err != nil {
		_ = os.Remove(tmp)
		return "", err
	}
	if err := os.Rename(tmp, path); err != nil {
		_ = os.Remove(tmp)
		return "", err
	}
	return path, nil
}

// Worker calls each processor repeatedly; FOR UPDATE SKIP LOCKED permits more
// than one server without processing the same row concurrently.
func (n *NativeStore) ProcessTicketOutbox(ctx context.Context) (bool, error) {
	tx, err := n.Pool.Begin(ctx)
	if err != nil {
		return false, err
	}
	defer tx.Rollback(ctx)
	var id, bookingID int64
	err = tx.QueryRow(ctx, `SELECT outbox_id,booking_id FROM TicketOutbox WHERE status='pending' AND next_attempt_at<=now()
		ORDER BY next_attempt_at,outbox_id LIMIT 1 FOR UPDATE SKIP LOCKED`).Scan(&id, &bookingID)
	if errors.Is(err, pgx.ErrNoRows) {
		return false, nil
	}
	if err != nil {
		return false, err
	}
	data, jobErr := ticketData(ctx, tx, bookingID)
	var html, path string
	if jobErr == nil {
		html, jobErr = renderTicketHTML(data)
	}
	if jobErr == nil {
		path, jobErr = renderTicketPDF(data, id)
	}
	if jobErr == nil {
		_, err = tx.Exec(ctx, `UPDATE TicketOutbox SET status='done',attempts=attempts+1,html_content=$2,pdf_path=$3,
			last_error=NULL,completed_at=now() WHERE outbox_id=$1`, id, html, path)
		if err == nil {
			err = n.enqueueTicketEmail(ctx, tx, id)
		}
	} else {
		_, err = tx.Exec(ctx, `UPDATE TicketOutbox SET status=CASE WHEN attempts+1>=3 THEN 'failed' ELSE 'pending' END,
			attempts=attempts+1,next_attempt_at=now()+interval '5 seconds',last_error=$2 WHERE outbox_id=$1`, id, jobErr.Error())
		log.Printf("ticket outbox %d attempt failed: %v", id, jobErr)
	}
	if err != nil {
		return false, err
	}
	return true, tx.Commit(ctx)
}

func (n *NativeStore) ProcessSMSOutbox(ctx context.Context) (bool, error) {
	tx, err := n.Pool.Begin(ctx)
	if err != nil {
		return false, err
	}
	defer tx.Rollback(ctx)
	var id int64
	var phone, message string
	err = tx.QueryRow(ctx, `SELECT sms_id,phone,message FROM SmsOutbox WHERE status='pending' AND next_attempt_at<=now()
		ORDER BY next_attempt_at,sms_id LIMIT 1 FOR UPDATE SKIP LOCKED`).Scan(&id, &phone, &message)
	if errors.Is(err, pgx.ErrNoRows) {
		return false, nil
	}
	if err != nil {
		return false, err
	}
	var sendErr error
	if os.Getenv("SMS_DEMO_FAIL") == "1" {
		sendErr = errors.New("SMS_DEMO_FAIL enabled")
	} else {
		log.Printf("SMS DEMO to=%s text=%s", phone, message)
	}
	if sendErr == nil {
		_, err = tx.Exec(ctx, `UPDATE SmsOutbox SET status='sent',attempts=attempts+1,sent_at=now(),last_error=NULL WHERE sms_id=$1`, id)
	} else {
		_, err = tx.Exec(ctx, `UPDATE SmsOutbox SET status=CASE WHEN attempts+1>=3 THEN 'failed' ELSE 'pending' END,
			attempts=attempts+1,next_attempt_at=now()+interval '5 seconds',last_error=$2 WHERE sms_id=$1`, id, sendErr.Error())
		log.Printf("SMS outbox %d attempt failed: %v", id, sendErr)
	}
	if err != nil {
		return false, err
	}
	return true, tx.Commit(ctx)
}

func (n *NativeStore) RunOutboxWorker(ctx context.Context) {
	ticker := time.NewTicker(2 * time.Second)
	defer ticker.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
		}
		for i := 0; i < 20; i++ {
			ok, err := n.ProcessTicketOutbox(ctx)
			if err != nil {
				log.Printf("ticket outbox: %v", err)
				break
			}
			if !ok {
				break
			}
		}
		for i := 0; i < 20; i++ {
			ok, err := n.ProcessSMSOutbox(ctx)
			if err != nil {
				log.Printf("SMS outbox: %v", err)
				break
			}
			if !ok {
				break
			}
		}
	}
}
