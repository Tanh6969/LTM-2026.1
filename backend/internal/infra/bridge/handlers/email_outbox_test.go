package handlers

import (
	"bytes"
	"context"
	"encoding/base64"
	"io"
	"mime"
	"mime/multipart"
	"net"
	"net/mail"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"ltm-flight/internal/infra/bridge"
)

func TestBuildTicketEmail(t *testing.T) {
	job := &emailJob{ID: 7, Recipient: "khach@example.com", PNR: "AB23CD", HTML: strings.Repeat("<p>Vé của Nguyễn An</p>", 50)}
	pdf := bytes.Repeat([]byte("%PDF\x00\xff\n."), 500)
	raw, err := buildTicketEmail(job, pdf, time.Now())
	if err != nil {
		t.Fatal(err)
	}
	for _, line := range strings.Split(string(raw), "\r\n") {
		if len(line) > 200 || strings.ContainsAny(line, "\r\n") {
			t.Fatalf("bad line: %.80q", line)
		}
	}
	msg, err := mail.ReadMessage(bytes.NewReader(raw))
	if err != nil {
		t.Fatal(err)
	}
	subject, err := new(mime.WordDecoder).DecodeHeader(msg.Header.Get("Subject"))
	if err != nil || subject != "Vé điện tử QAirline - AB23CD" {
		t.Fatalf("subject %q %v", subject, err)
	}
	if _, err := msg.Header.Date(); err != nil {
		t.Fatal(err)
	}
	_, params, err := mime.ParseMediaType(msg.Header.Get("Content-Type"))
	if err != nil {
		t.Fatal(err)
	}
	r := multipart.NewReader(msg.Body, params["boundary"])
	for _, want := range []struct {
		data []byte
		file string
	}{{[]byte(job.HTML), ""}, {pdf, "Ve-AB23CD.pdf"}} {
		p, err := r.NextPart()
		if err != nil {
			t.Fatal(err)
		}
		got, err := io.ReadAll(base64.NewDecoder(base64.StdEncoding, p))
		if err != nil || !bytes.Equal(got, want.data) || p.FileName() != want.file {
			t.Fatalf("part %q differs: %v", p.FileName(), err)
		}
	}
	if _, err := r.NextPart(); err != io.EOF {
		t.Fatalf("extra part: %v", err)
	}
	job.Recipient = "a@b.com\r\nBcc: x@y.com"
	if _, err := buildTicketEmail(job, pdf, time.Now()); err == nil {
		t.Fatal("header injection accepted")
	}
}

// fakeMailer dong vai mail_server: tra loi lan luot cac status, het danh sach thi dong ket noi khong tra loi.
func fakeMailer(t *testing.T, statuses ...uint16) (string, chan string) {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { ln.Close() })
	got := make(chan string, 10)
	go func() {
		for {
			conn, err := ln.Accept()
			if err != nil {
				return
			}
			if f, err := bridge.ReadFrame(conn); err == nil {
				got <- string(f.Payload)
				if len(statuses) > 0 {
					f.Kind, f.Status, f.Payload = bridge.KindResponse, statuses[0], []byte("ly do")
					statuses = statuses[1:]
					_ = bridge.WriteFrame(conn, f)
				}
			}
			conn.Close()
		}
	}()
	return ln.Addr().String(), got
}

func TestSendMailStatus(t *testing.T) {
	addr, got := fakeMailer(t, bridge.StatusOK, bridge.StatusBadRequest, bridge.StatusUnavailable)
	for i, want := range []struct{ fail, permanent bool }{{false, false}, {true, true}, {true, false}, {true, false}} {
		conn, err := net.Dial("tcp", addr)
		if err != nil {
			t.Fatal(err)
		}
		permanent, err := sendMail(conn, 5, "a@b.com", []byte("Subject: x\r\n\r\ny"))
		conn.Close()
		if (err != nil) != want.fail || permanent != want.permanent {
			t.Fatalf("case %d: permanent=%v err=%v", i, permanent, err)
		}
		if p := <-got; p != "a@b.com\nSubject: x\r\n\r\ny" {
			t.Fatalf("payload %q", p)
		}
	}
}

// ---- Test tich hop (can LTM_TEST_DB_SOURCE, xem booking_store_test.go) ----

func TestEmailOutbox(t *testing.T) {
	n := testStore(t)
	ctx := context.Background()
	// DB thu nghiem dung chung: bo viec dang cho cua cac test khac.
	if _, err := n.Pool.Exec(ctx, `UPDATE TicketOutbox SET status='failed' WHERE status='pending'`); err != nil {
		t.Fatal(err)
	}
	if _, err := n.Pool.Exec(ctx, `UPDATE EmailOutbox SET status='skipped' WHERE status='pending'`); err != nil {
		t.Fatal(err)
	}
	t.Setenv("TICKET_OUTPUT_DIR", t.TempDir())

	// Thanh toan -> xuat ve -> co dong EmailOutbox.
	issue := func(mailer string) (pnr string, id int64) {
		t.Helper()
		n.MailerAddress = mailer
		_, _, _, pnr = paidBooking(t, n, false)
		if ok, err := n.ProcessTicketOutbox(ctx); err != nil || !ok {
			t.Fatalf("ticket: %v %v", ok, err)
		}
		if err := n.Pool.QueryRow(ctx, `SELECT email_id FROM EmailOutbox e JOIN Bookings b USING(booking_id)
			WHERE b.pnr=$1 AND e.recipient='booking-test@example.com'`, pnr).Scan(&id); err != nil {
			t.Fatal(err)
		}
		return
	}
	expect := func(id int64, status string, attempts int) {
		t.Helper()
		var s string
		var a int
		if err := n.Pool.QueryRow(ctx, `SELECT status,attempts FROM EmailOutbox WHERE email_id=$1`, id).Scan(&s, &a); err != nil {
			t.Fatal(err)
		}
		if s != status || a != attempts {
			t.Fatalf("want %s/%d, got %s/%d", status, attempts, s, a)
		}
	}
	process := func(want bool) {
		t.Helper()
		if ok, err := n.ProcessEmailOutbox(ctx); err != nil || ok != want {
			t.Fatalf("email: want %v, got %v %v", want, ok, err)
		}
	}
	retryNow := func(id int64) {
		t.Helper()
		if _, err := n.Pool.Exec(ctx, `UPDATE EmailOutbox SET next_attempt_at=now() WHERE email_id=$1`, id); err != nil {
			t.Fatal(err)
		}
	}

	_, id := issue("") // khong bat email
	expect(id, "skipped", 0)

	addr, got := fakeMailer(t, bridge.StatusUnavailable, bridge.StatusOK, bridge.StatusBadRequest)
	pnr, id := issue(addr)
	process(true)
	expect(id, "pending", 1)
	process(false) // chua den gio thu lai
	retryNow(id)
	process(true)
	expect(id, "sent", 2)
	first, second := <-got, <-got
	if !strings.HasPrefix(second, "booking-test@example.com\n") || !strings.Contains(second, `filename="Ve-`+pnr+`.pdf"`) {
		t.Fatalf("bad mail: %.300s", second)
	}
	messageID := func(s string) string { return strings.Split(strings.SplitN(s, "Message-ID: ", 2)[1], "\r\n")[0] }
	if messageID(first) != messageID(second) {
		t.Fatal("retry must keep Message-ID")
	}

	_, id = issue(addr) // tu choi han
	process(true)
	expect(id, "failed", 1)
	<-got

	_, id = issue(addr) // mail_server ngat giua chung: thu toi da 5 lan
	for i := 1; i <= emailMaxAttempts; i++ {
		process(true)
		retryNow(id)
	}
	expect(id, "failed", emailMaxAttempts)

	// mail_server chua chay: thu nam cho, khong mat luot.
	_, id = issue("127.0.0.1:1")
	if ok, err := n.ProcessEmailOutbox(ctx); err == nil || ok {
		t.Fatalf("want dial error, got %v %v", ok, err)
	}
	expect(id, "pending", 0)
	// Bo thu nay ra khoi hang doi de cac buoc sau khong nhat phai no.
	if _, err := n.Pool.Exec(ctx, `UPDATE EmailOutbox SET status='failed' WHERE email_id=$1`, id); err != nil {
		t.Fatal(err)
	}

	// PDF bi xoa: ghi loi, khong gui thu thieu ve.
	n.MailerAddress = addr
	_, id = issue(addr)
	files, _ := filepath.Glob(filepath.Join(os.Getenv("TICKET_OUTPUT_DIR"), "*.pdf"))
	for _, f := range files {
		_ = os.Remove(f)
	}
	process(true)
	expect(id, "pending", 1)
}
