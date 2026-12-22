package handlers

// email_outbox.go - Gửi vé điện tử qua email. Go dựng nội dung thư và giữ hàng đợi (bảng EmailOutbox);
// tiến trình C netcore/bin/mail_server nhận thư qua khung bridge rồi nói chuyện SMTP.
//
// Ở đây Go đóng vai CLIENT TCP (ngược với server.go, nơi Go là server):
//
//	RunEmailWorker (2 giây một lần)
//	  └─ ProcessEmailOutbox: có thư đến hạn?
//	       ├─ net.Dial("tcp", MAILER_ADDRESS = 127.0.0.1:9200)        mỗi thư một kết nối mới
//	       ├─ claimEmail: nhận một thư trong DB (attempts+1, hẹn giờ thuê 5 phút)
//	       ├─ buildTicketEmail: thư MIME = HTML + PDF vé đính kèm
//	       ├─ sendMail: WriteFrame(REQUEST MAIL_SEND) -> ReadFrame(RESPONSE)
//	       │      payload gửi đi = "<người nhận>\n<toàn bộ thư MIME>", req_id = email_id
//	       │      status về: 0 đã giao cho SMTP server, 503 lỗi tạm thời, 400 bị từ chối hẳn
//	       └─ ghi kết quả vào EmailOutbox
//
// Go không tự nói SMTP: mật khẩu SMTP chỉ nằm trong netcore/mail.env, do mail_server đọc lúc
// khởi động. mail_server xử lý tuần tự từng kết nối (server lặp, không tạo luồng), nên mỗi lần
// Go chỉ gửi một thư rồi đóng kết nối.
//
// Một dòng EmailOutbox đi qua: pending -> sent
//                                      -> pending (lỗi tạm thời, hẹn giờ thử lại) -> failed
//                              skipped (server chạy không bật MAILER_ADDRESS)

import (
	"bytes"           // bytes.Buffer: dựng thư MIME trong bộ nhớ.
	"context"         // context.Context, WithTimeout, WithoutCancel: hạn chót cho truy vấn DB và kết nối.
	"encoding/base64" // base64.StdEncoding: mã hóa HTML và PDF để đi qua SMTP (giao thức văn bản).
	"errors"          // errors.New, errors.Is: lỗi giao thức với mail_server, nhận ra pgx.ErrNoRows.
	"fmt"             // fmt.Fprintf ghi header thư; fmt.Errorf bọc lỗi.
	"log"             // log.Printf: ghi lỗi gửi thư ra log chung.
	"mime"            // mime.BEncoding.Encode: mã hóa tiêu đề có dấu tiếng Việt (=?utf-8?b?...?=).
	"mime/multipart"  // multipart.NewWriter: thư nhiều phần (HTML + file đính kèm), tự sinh boundary.
	"net"             // net.Dialer.DialContext: mở kết nối TCP tới mail_server; net.Conn.SetDeadline.
	"net/textproto"   // textproto.MIMEHeader: header của từng phần trong thư multipart.
	"os"              // os.ReadFile: đọc file PDF vé do worker xuất vé tạo ra.
	"strings"         // strings.ContainsAny chặn xuống dòng trong địa chỉ; ToValidUTF8 làm sạch thông báo lỗi.
	"time"            // time.Duration, time.Now, NewTicker: timeout, lịch thử lại, nhịp quét hàng đợi.

	"github.com/jackc/pgx/v5"          // pgx.Tx (transaction), pgx.ErrNoRows (hàng đợi rỗng).
	"ltm-flight/internal/infra/bridge" // bridge.Frame, WriteFrame, ReadFrame, MsgMailSend: cùng định dạng khung 24 byte.
)

const (
	// Số lần gửi tối đa của một thư (lần đầu + 4 lần thử lại), sau đó thành 'failed'.
	emailMaxAttempts = 5
	// Thời gian chờ mail_server trả lời. Phải ngắn hơn emailLease, nếu không một worker khác có thể
	// nhận lại cùng một thư trong lúc thư đó đang được gửi.
	emailSendTimeout = 4 * time.Minute
	// Thời gian "thuê" một thư: claimEmail đẩy next_attempt_at ra sau bấy nhiêu, coi như khóa mềm.
	emailLease = 5 * time.Minute
)

// emailJob: một thư đã nhận từ hàng đợi, đủ dữ liệu để dựng và gửi.
type emailJob struct {
	ID        int64  // email_id, cũng dùng làm req_id của khung MAIL_SEND
	Attempts  int    // số lần đã thử, tính cả lần này
	Recipient string // email liên hệ của đơn
	PNR       string
	HTML      string // nội dung vé dạng HTML (TicketOutbox.html_content)
	PDFPath   string // đường dẫn file PDF vé có QR (TicketOutbox.pdf_path)
}

// enqueueTicketEmail chạy trong cùng transaction đánh dấu TicketOutbox 'done': đã có vé thì chắc chắn có thư.
// (Transaction lỗi thì cả hai cùng không được ghi, không có vé mà thiếu thư hay thư mà thiếu vé.)
//
// Tham số:
//
//	tx          : transaction đang mở của worker xuất vé.
//	ticketJobID : outbox_id của TicketOutbox vừa xuất xong.
func (n *NativeStore) enqueueTicketEmail(ctx context.Context, tx pgx.Tx, ticketJobID int64) error {
	status := "pending"
	if n.MailerAddress == "" {
		status = "skipped" // ghi lại để biết, nhưng không gửi đơn vé cũ khi sau này bật email
	}
	_, err := tx.Exec(ctx, `INSERT INTO EmailOutbox(ticket_outbox_id,booking_id,recipient,status)
		SELECT o.outbox_id,b.booking_id,b.contact_email,$2 FROM TicketOutbox o JOIN Bookings b USING(booking_id)
		WHERE o.outbox_id=$1`, ticketJobID, status)
	return err
}

// claimEmail nhận một thư đến hạn. Khác hai outbox kia, transaction kết thúc trước khi gửi: SMTP có thể
// mất nhiều giây, giữ khóa dòng suốt thời gian đó sẽ làm BOOKING_CANCEL phải chờ. Thay vào đó next_attempt_at
// được đẩy tới 5 phút: server chết giữa chừng thì hết hạn đó thư sẽ được nhận lại.
//
// FOR UPDATE SKIP LOCKED: nếu có nhiều worker cùng chạy, mỗi worker bỏ qua dòng worker khác đang khóa
// thay vì đứng chờ, nên hai worker không bao giờ nhận cùng một thư.
//
// Trả về: (nil, nil) khi không có thư nào đến hạn.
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

// buildTicketEmail tạo thư MIME: phần HTML và file PDF đính kèm. Không có dòng From: vì địa chỉ gửi
// nằm trong cấu hình SMTP của mail_server, bên đó tự thêm.
//
// Cấu trúc thư:
//
//	To / Subject / Date / Message-ID / MIME-Version / Content-Type: multipart/mixed; boundary=...
//	(dòng trống)
//	--boundary  phần 1: text/html, base64
//	--boundary  phần 2: application/pdf, base64, attachment "Ve-<PNR>.pdf"
//	--boundary--
//
// Mọi dòng kết thúc bằng "\r\n" (CRLF) vì SMTP và chuẩn thư (RFC 5322) yêu cầu.
//
// Tham số:
//
//	j   : thư cần dựng (người nhận, PNR, HTML).
//	pdf : nội dung file PDF vé.
//	now : thời điểm ghi vào header Date (truyền vào để test cố định được).
//
// Trả về: toàn bộ thư dạng byte, hoặc lỗi nếu địa chỉ người nhận chứa ký tự xuống dòng.
func buildTicketEmail(j *emailJob, pdf []byte, now time.Time) ([]byte, error) {
	if strings.ContainsAny(j.Recipient, "\r\n") {
		return nil, errors.New("invalid recipient") // xuống dòng trong địa chỉ sẽ chèn thêm header
	}
	var body bytes.Buffer
	parts := multipart.NewWriter(&body)
	// add ghi một phần của thư multipart: header riêng của phần rồi nội dung base64.
	add := func(contentType, disposition string, data []byte) error {
		h := textproto.MIMEHeader{"Content-Type": {contentType}, "Content-Transfer-Encoding": {"base64"}}
		if disposition != "" {
			h.Set("Content-Disposition", disposition)
		}
		w, err := parts.CreatePart(h)
		if err != nil {
			return err
		}
		// SMTP giới hạn độ dài dòng (998 ký tự) nên base64 được ngắt mỗi 76 ký tự.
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
	// Close ghi dòng boundary kết thúc "--boundary--".
	if err := parts.Close(); err != nil {
		return nil, err
	}

	var msg bytes.Buffer
	fmt.Fprintf(&msg, "To: %s\r\n", j.Recipient)
	// Header thư chỉ được chứa ASCII; tiêu đề có dấu phải mã hóa dạng =?utf-8?b?...?=.
	fmt.Fprintf(&msg, "Subject: %s\r\n", mime.BEncoding.Encode("utf-8", "Vé điện tử QAirline - "+j.PNR))
	fmt.Fprintf(&msg, "Date: %s\r\n", now.Format(time.RFC1123Z))
	// Message-ID giữ nguyên giữa các lần thử lại, để hộp thư có thể nhận ra thư trùng.
	fmt.Fprintf(&msg, "Message-ID: <ve-%s-%d@qairline.local>\r\n", j.PNR, j.ID)
	// Dòng trống ("\r\n\r\n") ngăn cách phần header với phần thân thư.
	fmt.Fprintf(&msg, "MIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=%q\r\n\r\n", parts.Boundary())
	msg.Write(body.Bytes())
	return msg.Bytes(), nil
}

// sendMail gửi yêu cầu MAIL_SEND qua kết nối đã mở và chờ đúng một phản hồi (hỏi-đáp đồng bộ).
//
// Tham số:
//
//	conn      : kết nối TCP tới mail_server (chỉ goroutine này dùng, nên WriteFrame không cần khóa).
//	id        : email_id, gửi làm req_id để đối chiếu phản hồi.
//	recipient : người nhận, đặt ở dòng đầu payload (mail_server cần cho lệnh RCPT TO).
//	msg       : toàn bộ thư MIME.
//
// Trả về: permanent = true khi thư bị từ chối hẳn (status 400 hoặc thư quá lớn), đừng thử lại;
// err != nil khi gửi không thành công vì bất kỳ lý do nào.
func sendMail(conn net.Conn, id int64, recipient string, msg []byte) (permanent bool, err error) {
	// Một deadline cho cả lần ghi lẫn lần đọc: mail_server treo (SMTP server không trả lời...) thì
	// ReadFrame không chờ mãi mà trả lỗi timeout sau emailSendTimeout.
	if err := conn.SetDeadline(time.Now().Add(emailSendTimeout)); err != nil {
		return false, err
	}
	req := &bridge.Frame{Header: bridge.Header{Kind: bridge.KindRequest, Type: bridge.MsgMailSend, ReqID: uint64(id)},
		Payload: append([]byte(recipient+"\n"), msg...)}
	if err := bridge.WriteFrame(conn, req); err != nil {
		// Thư lớn hơn 1 MiB thì lần sau cũng không gửi được: coi là lỗi vĩnh viễn.
		return errors.Is(err, bridge.ErrPayloadTooLarge), err
	}
	res, err := bridge.ReadFrame(conn)
	if err != nil {
		return false, fmt.Errorf("mail_server: %w", err)
	}
	// Phản hồi phải là RESPONSE của đúng thư vừa gửi; khác thì luồng byte có vấn đề, không tin kết quả.
	if res.Kind != bridge.KindResponse || res.ReqID != req.ReqID {
		return false, errors.New("mail_server: unexpected frame")
	}
	if res.Status != bridge.StatusOK {
		// Payload của khung lỗi là thông báo của mail_server (vd "AUTH ... bi tu choi: 535 ..."), lưu vào last_error.
		return res.Status == bridge.StatusBadRequest, errors.New(string(res.Payload))
	}
	return false, nil
}

// ProcessEmailOutbox gửi một thư. Trả false nếu không còn thư nào đến hạn.
// Trả true (kể cả khi gửi lỗi) nghĩa là đã xử lý một thư, worker gọi tiếp để lấy thư sau.
func (n *NativeStore) ProcessEmailOutbox(ctx context.Context) (bool, error) {
	// Kiểm nhanh trước để không mở kết nối TCP tới mail_server mỗi 2 giây khi hàng đợi rỗng.
	var due bool
	if err := n.Pool.QueryRow(ctx, `SELECT EXISTS(SELECT 1 FROM EmailOutbox
		WHERE status='pending' AND next_attempt_at<=now())`).Scan(&due); err != nil || !due {
		return false, err
	}
	// Nối trước khi nhận việc: mail_server chưa chạy thì không tính là một lần gửi, thư nằm chờ trong hàng đợi.
	conn, err := (&net.Dialer{Timeout: 5 * time.Second}).DialContext(ctx, "tcp", n.MailerAddress)
	if err != nil {
		return false, fmt.Errorf("mail_server is not reachable: %w", err)
	}
	defer conn.Close()
	job, err := n.claimEmail(ctx)
	if err != nil || job == nil {
		return false, err
	}

	// Ba bước nối tiếp, bước nào lỗi thì các bước sau bỏ qua, sendErr giữ lỗi đầu tiên.
	var msg []byte
	permanent := false
	pdf, sendErr := os.ReadFile(job.PDFPath)
	if sendErr == nil {
		msg, sendErr = buildTicketEmail(job, pdf, time.Now())
	}
	if sendErr == nil {
		permanent, sendErr = sendMail(conn, job.ID, job.Recipient, msg)
	}

	// Server đang tắt (ctx đã hủy) vẫn phải ghi kết quả, nếu không thư đã gửi sẽ bị gửi lại.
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
	// Chờ lâu dần: 1, 4, 9, 16 phút. Điều kiện status='pending' để không ghi đè khi đơn vừa bị hủy.
	wait := time.Duration(job.Attempts*job.Attempts) * time.Minute
	_, err = n.Pool.Exec(saveCtx, `UPDATE EmailOutbox SET status=$2,next_attempt_at=now()+make_interval(secs=>$3),last_error=$4
		WHERE email_id=$1 AND status='pending'`, job.ID, status, wait.Seconds(), strings.ToValidUTF8(sendErr.Error(), "?"))
	return true, err
}

// RunEmailWorker chạy riêng với RunOutboxWorker để SMTP chậm không làm trễ việc xuất vé.
// Cứ 2 giây quét một lần, mỗi lần gửi hết các thư đã đến hạn rồi mới chờ nhịp sau.
// Dừng khi ctx bị hủy. MAILER_ADDRESS trống thì không chạy.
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
				if ctx.Err() == nil && err.Error() != lastErr { // lỗi lặp lại mỗi 2 giây chỉ ghi một lần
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
