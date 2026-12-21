package handlers

// Gui ve dien tu qua email. Go dung noi dung thu va giu hang doi (bang EmailOutbox);
// tien trinh C netcore/bin/mail_server nhan thu qua khung bridge roi noi chuyen SMTP.
//
// Mot dong EmailOutbox di qua: pending -> sent
//                                      -> pending (loi tam thoi, hen gio thu lai) -> failed
//                              skipped (server chay khong bat MAILER_ADDRESS)

import (
	"bytes"
	"context"
	"encoding/base64"
	"errors"
	"fmt"
	"log"
	"mime"
	"mime/multipart"
	"net"
	"net/textproto"
	"os"
	"strings"
	"time"

	"github.com/jackc/pgx/v5"
	"ltm-flight/internal/infra/bridge"
)

const (
	emailMaxAttempts = 5
	// Thoi gian cho mail_server tra loi. Phai ngan hon emailLease, neu khong mot worker khac co the
	// nhan lai cung mot thu trong luc thu do dang duoc gui.
	emailSendTimeout = 4 * time.Minute
	emailLease       = 5 * time.Minute
)

type emailJob struct {
	ID        int64
	Attempts  int
	Recipient string
	PNR       string
	HTML      string
	PDFPath   string
}

// enqueueTicketEmail chay trong cung transaction danh dau TicketOutbox 'done': da co ve thi chac chan co thu.
func (n *NativeStore) enqueueTicketEmail(ctx context.Context, tx pgx.Tx, ticketJobID int64) error {
	status := "pending"
	if n.MailerAddress == "" {
		status = "skipped" // ghi lai de biet, nhung khong gui don ve cu khi sau nay bat email
	}
	_, err := tx.Exec(ctx, `INSERT INTO EmailOutbox(ticket_outbox_id,booking_id,recipient,status)
		SELECT o.outbox_id,b.booking_id,b.contact_email,$2 FROM TicketOutbox o JOIN Bookings b USING(booking_id)
		WHERE o.outbox_id=$1`, ticketJobID, status)
	return err
}

// claimEmail nhan mot thu den han. Khac hai outbox kia, transaction ket thuc truoc khi gui: SMTP co the
// mat nhieu giay, giu khoa dong suot thoi gian do se lam BOOKING_CANCEL phai cho. Thay vao do next_attempt_at
// duoc day toi 5 phut: server chet giua chung thi het han do thu se duoc nhan lai.
func (n *NativeStore) claimEmail(ctx context.Context) (*emailJob, error) {
	var j emailJob
	err := n.Pool.QueryRow(ctx, `
		UPDATE EmailOutbox e SET attempts=e.attempts+1, next_attempt_at=now()+make_interval(secs=>$1)
		FROM TicketOutbox o, Bookings b
		WHERE e.email_id=(SELECT email_id FROM EmailOutbox WHERE status='pending' AND next_attempt_at<=now()
				ORDER BY next_attempt_at,email_id LIMIT 1 FOR UPDATE SKIP LOCKED)
			AND o.outbox_id=e.ticket_outbox_id AND b.booking_id=e.booking_id
		RETURNING e.email_id,e.attempts,e.recipient,b.pnr,COALESCE(o.html_content,''),COALESCE(o.pdf_path,'')`,
		emailLease.Seconds()).Scan(&j.ID, &j.Attempts, &j.Recipient, &j.PNR, &j.HTML, &j.PDFPath)
	if errors.Is(err, pgx.ErrNoRows) {
		return nil, nil
	}
	return &j, err
}

// buildTicketEmail tao thu MIME: phan HTML va file PDF dinh kem. Khong co dong From: vi dia chi gui
// nam trong cau hinh SMTP cua mail_server, ben do tu them.
func buildTicketEmail(j *emailJob, pdf []byte, now time.Time) ([]byte, error) {
	if strings.ContainsAny(j.Recipient, "\r\n") {
		return nil, errors.New("invalid recipient") // xuong dong trong dia chi se chen them header
	}
	var body bytes.Buffer
	parts := multipart.NewWriter(&body)
	add := func(contentType, disposition string, data []byte) error {
		h := textproto.MIMEHeader{"Content-Type": {contentType}, "Content-Transfer-Encoding": {"base64"}}
		if disposition != "" {
			h.Set("Content-Disposition", disposition)
		}
		w, err := parts.CreatePart(h)
		if err != nil {
			return err
		}
		// SMTP gioi han do dai dong (998 ky tu) nen base64 duoc ngat moi 76 ky tu.
		s := base64.StdEncoding.EncodeToString(data)
		for len(s) > 76 {
			fmt.Fprintf(w, "%s\r\n", s[:76])
			s = s[76:]
		}
		_, err = fmt.Fprintf(w, "%s\r\n", s)
		return err
	}
	if err := add("text/html; charset=utf-8", "", []byte(j.HTML)); err != nil {
		return nil, err
	}
	name := "Ve-" + j.PNR + ".pdf"
	if err := add(`application/pdf; name="`+name+`"`, `attachment; filename="`+name+`"`, pdf); err != nil {
		return nil, err
	}
	if err := parts.Close(); err != nil {
		return nil, err
	}

	var msg bytes.Buffer
	fmt.Fprintf(&msg, "To: %s\r\n", j.Recipient)
	fmt.Fprintf(&msg, "Subject: %s\r\n", mime.BEncoding.Encode("utf-8", "Vé điện tử QAirline - "+j.PNR))
	fmt.Fprintf(&msg, "Date: %s\r\n", now.Format(time.RFC1123Z))
	// Message-ID giu nguyen giua cac lan thu lai, de hop thu co the nhan ra thu trung.
	fmt.Fprintf(&msg, "Message-ID: <ve-%s-%d@qairline.local>\r\n", j.PNR, j.ID)
	fmt.Fprintf(&msg, "MIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=%q\r\n\r\n", parts.Boundary())
	msg.Write(body.Bytes())
	return msg.Bytes(), nil
}

// sendMail gui yeu cau MAIL_SEND qua ket noi da mo. permanent = true: SMTP server tu choi han, dung thu lai.
func sendMail(conn net.Conn, id int64, recipient string, msg []byte) (permanent bool, err error) {
	if err := conn.SetDeadline(time.Now().Add(emailSendTimeout)); err != nil {
		return false, err
	}
	req := &bridge.Frame{Header: bridge.Header{Kind: bridge.KindRequest, Type: bridge.MsgMailSend, ReqID: uint64(id)},
		Payload: append([]byte(recipient+"\n"), msg...)}
	if err := bridge.WriteFrame(conn, req); err != nil {
		return errors.Is(err, bridge.ErrPayloadTooLarge), err
	}
	res, err := bridge.ReadFrame(conn)
	if err != nil {
		return false, fmt.Errorf("mail_server: %w", err)
	}
	if res.Kind != bridge.KindResponse || res.ReqID != req.ReqID {
		return false, errors.New("mail_server: unexpected frame")
	}
	if res.Status != bridge.StatusOK {
		return res.Status == bridge.StatusBadRequest, errors.New(string(res.Payload))
	}
	return false, nil
}

// ProcessEmailOutbox gui mot thu. Tra false neu khong con thu nao den han.
func (n *NativeStore) ProcessEmailOutbox(ctx context.Context) (bool, error) {
	var due bool
	if err := n.Pool.QueryRow(ctx, `SELECT EXISTS(SELECT 1 FROM EmailOutbox
		WHERE status='pending' AND next_attempt_at<=now())`).Scan(&due); err != nil || !due {
		return false, err
	}
	// Noi truoc khi nhan viec: mail_server chua chay thi khong tinh la mot lan gui, thu nam cho trong hang doi.
	conn, err := (&net.Dialer{Timeout: 5 * time.Second}).DialContext(ctx, "tcp", n.MailerAddress)
	if err != nil {
		return false, fmt.Errorf("mail_server is not reachable: %w", err)
	}
	defer conn.Close()
	job, err := n.claimEmail(ctx)
	if err != nil || job == nil {
		return false, err
	}

	var msg []byte
	permanent := false
	pdf, sendErr := os.ReadFile(job.PDFPath)
	if sendErr == nil {
		msg, sendErr = buildTicketEmail(job, pdf, time.Now())
	}
	if sendErr == nil {
		permanent, sendErr = sendMail(conn, job.ID, job.Recipient, msg)
	}

	// Server dang tat (ctx da huy) van phai ghi ket qua, neu khong thu da gui se bi gui lai.
	saveCtx, cancel := context.WithTimeout(context.WithoutCancel(ctx), 5*time.Second)
	defer cancel()
	if sendErr == nil {
		_, err = n.Pool.Exec(saveCtx, `UPDATE EmailOutbox SET status='sent',sent_at=now(),last_error=NULL WHERE email_id=$1`, job.ID)
		return true, err
	}
	log.Printf("email outbox %d attempt %d failed: %v", job.ID, job.Attempts, sendErr)
	status := "pending"
	if permanent || job.Attempts >= emailMaxAttempts {
		status = "failed"
	}
	// Cho lau dan: 1, 4, 9, 16 phut. Dieu kien status='pending' de khong ghi de khi don vua bi huy.
	wait := time.Duration(job.Attempts*job.Attempts) * time.Minute
	_, err = n.Pool.Exec(saveCtx, `UPDATE EmailOutbox SET status=$2,next_attempt_at=now()+make_interval(secs=>$3),last_error=$4
		WHERE email_id=$1 AND status='pending'`, job.ID, status, wait.Seconds(), strings.ToValidUTF8(sendErr.Error(), "?"))
	return true, err
}

// RunEmailWorker chay rieng voi RunOutboxWorker de SMTP cham khong lam tre viec xuat ve.
func (n *NativeStore) RunEmailWorker(ctx context.Context) {
	if n.MailerAddress == "" {
		return
	}
	ticker := time.NewTicker(2 * time.Second)
	defer ticker.Stop()
	lastErr := ""
	for {
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
		}
		for {
			ok, err := n.ProcessEmailOutbox(ctx)
			if err != nil {
				if ctx.Err() == nil && err.Error() != lastErr { // loi lap lai moi 2 giay chi ghi mot lan
					log.Printf("email outbox: %v", err)
				}
				lastErr = err.Error()
				break
			}
			lastErr = ""
			if !ok {
				break
			}
		}
	}
}
