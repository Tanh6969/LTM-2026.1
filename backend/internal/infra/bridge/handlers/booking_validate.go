package handlers

// booking_validate.go: kieu du lieu request cua luong dat ve va cac ham kiem tra THUAN
// (khong cham DB) de de viet unit test. Logic DB nam o booking_store.go.
//
// Ma loi tra ve client la chuoi co dinh (vd "SEAT_TAKEN:12A,12B") de app GTK dich sang tieng Viet.

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"io"
	"math/big"
	"regexp"
	"strings"
	"time"

	"ltm-flight/internal/infra/bridge"
)

// holdMinutes: so phut giu ghe sau BOOKING_CREATE. Qua han ma chua thanh toan thi ghe duoc nha.
const holdMinutes = 10

var (
	seatCodePattern = regexp.MustCompile(`^[0-9]{1,2}[A-Z]$`)
	idNumberPattern = regexp.MustCompile(`^[A-Za-z0-9]{6,20}$`)
	digitsPattern   = regexp.MustCompile(`^[0-9]{13,19}$`)
)

// ictZone la mui gio Viet Nam, dung de tinh tuoi hanh khach theo ngay bay.
var ictZone = time.FixedZone("ICT", 7*3600)

type contactInput struct {
	Name  string `json:"name"`
	Email string `json:"email"`
	Phone string `json:"phone"`
}

type passengerInput struct {
	Type           string `json:"type"` // adult | child | infant
	FirstName      string `json:"firstName"`
	LastName       string `json:"lastName"`
	Gender         string `json:"gender"`         // Male | Female | Other
	BirthDate      string `json:"dateOfBirth"`    // YYYY-MM-DD
	IDNumber       string `json:"idNumber"`       // CCCD/ho chieu, bat buoc voi nguoi lon
	SeatCode       string `json:"seatCode"`       // em be ngoi cung nguoi lon nen de trong
	ReturnSeatCode string `json:"returnSeatCode"` // ghe chieu ve, neu co returnFlightId
}

type bookingCreateRequest struct {
	FlightID       flexInt64        `json:"flightId"`
	ReturnFlightID flexInt64        `json:"returnFlightId"`
	Class          string           `json:"class"`
	Contact        contactInput     `json:"contact"`
	Passengers     []passengerInput `json:"passengers"`
}

type bookingRefRequest struct {
	PNR   string `json:"pnr"`
	Email string `json:"email"`
}

type paymentRequest struct {
	PNR      string `json:"pnr"`
	Email    string `json:"email"`
	Method   string `json:"method"`   // card | ewallet
	TestCard string `json:"testCard"` // so the THU NGHIEM, khong co CVV/ngay het han
	Wallet   string `json:"wallet"`   // momo | zalopay | vnpay
}

func validClass(c string) bool { return c == "economy" || c == "business" || c == "firstClass" }

// ageAt tinh tuoi tron cua nguoi sinh ngay dob tai ngay at.
func ageAt(dob, at time.Time) int {
	years := at.Year() - dob.Year()
	if at.Month() < dob.Month() || (at.Month() == dob.Month() && at.Day() < dob.Day()) {
		years--
	}
	return years
}

// ticketPrice: gia ve theo loai khach, cung cong thuc voi FLIGHT_SEARCH
// (nguoi lon 100%, tre em 75%, em be 10%).
func ticketPrice(fare int64, passengerType string) int64 {
	switch passengerType {
	case "child":
		return fare * 75 / 100
	case "infant":
		return fare * 10 / 100
	}
	return fare
}

// passengerTypeFromBirth suy ra loai khach tu ngay sinh (vi DB khong luu cot loai khach).
func passengerTypeFromBirth(birth string, departure time.Time) string {
	dob, err := time.Parse("2006-01-02", birth)
	if err != nil {
		return "adult"
	}
	switch age := ageAt(dob, departure); {
	case age < 2:
		return "infant"
	case age < 12:
		return "child"
	}
	return "adult"
}

func passengerError(index int, field string) error {
	return badRequest(fmt.Sprintf("INVALID_PASSENGER:%d:%s", index+1, field))
}

// validateBookingRequest chuan hoa va kiem tra toan bo don dat ve.
// departure la gio khoi hanh (dung de kiem tra tuoi tung loai khach).
func validateBookingRequest(q *bookingCreateRequest, departure time.Time) error {
	if q.FlightID <= 0 {
		return badRequest("FLIGHT_NOT_FOUND")
	}
	if q.ReturnFlightID < 0 {
		return badRequest("INVALID_RETURN_FLIGHT")
	}
	if q.Class == "" {
		q.Class = "economy"
	}
	if !validClass(q.Class) {
		return badRequest("INVALID_CLASS")
	}

	c := &q.Contact
	c.Name = strings.TrimSpace(c.Name)
	c.Email = strings.ToLower(strings.TrimSpace(c.Email))
	c.Phone = strings.TrimSpace(c.Phone)
	if c.Name == "" || len(c.Name) > 200 || !emailPattern.MatchString(c.Email) || !phonePattern.MatchString(c.Phone) {
		return badRequest("INVALID_CONTACT")
	}

	adults, children, infants := 0, 0, 0
	seen := map[string]bool{}
	depDay := departure.In(ictZone)
	for i := range q.Passengers {
		p := &q.Passengers[i]
		p.FirstName = strings.TrimSpace(p.FirstName)
		p.LastName = strings.TrimSpace(p.LastName)
		p.IDNumber = strings.TrimSpace(p.IDNumber)
		p.SeatCode = strings.ToUpper(strings.TrimSpace(p.SeatCode))
		p.ReturnSeatCode = strings.ToUpper(strings.TrimSpace(p.ReturnSeatCode))

		if p.FirstName == "" || len(p.FirstName) > 100 {
			return passengerError(i, "firstName")
		}
		if p.LastName == "" || len(p.LastName) > 100 {
			return passengerError(i, "lastName")
		}
		if p.Gender != "Male" && p.Gender != "Female" && p.Gender != "Other" {
			return passengerError(i, "gender")
		}
		dob, err := time.Parse("2006-01-02", p.BirthDate)
		if err != nil || dob.After(depDay) {
			return passengerError(i, "dateOfBirth")
		}
		age := ageAt(dob, depDay)
		switch p.Type {
		case "adult":
			adults++
			if age < 12 || age > 120 {
				return passengerError(i, "age")
			}
			if !idNumberPattern.MatchString(p.IDNumber) {
				return passengerError(i, "idNumber")
			}
		case "child":
			children++
			if age < 2 || age >= 12 {
				return passengerError(i, "age")
			}
		case "infant":
			infants++
			if age >= 2 {
				return passengerError(i, "age")
			}
		default:
			return passengerError(i, "type")
		}
		if p.IDNumber != "" && !idNumberPattern.MatchString(p.IDNumber) {
			return passengerError(i, "idNumber")
		}

		// Em be khong co ghe rieng; nguoi lon/tre em bat buoc co ghe va khong trung nhau.
		if p.Type == "infant" {
			if p.SeatCode != "" || p.ReturnSeatCode != "" {
				return passengerError(i, "seatCode")
			}
			continue
		}
		if !seatCodePattern.MatchString(p.SeatCode) {
			return badRequest(fmt.Sprintf("SEAT_REQUIRED:%d", i+1))
		}
		if seen[p.SeatCode] {
			return badRequest("SEAT_DUPLICATE:" + p.SeatCode)
		}
		seen[p.SeatCode] = true
		if q.ReturnFlightID > 0 {
			if !seatCodePattern.MatchString(p.ReturnSeatCode) {
				return badRequest(fmt.Sprintf("RETURN_SEAT_REQUIRED:%d", i+1))
			}
			if seen["return:"+p.ReturnSeatCode] {
				return badRequest("RETURN_SEAT_DUPLICATE:" + p.ReturnSeatCode)
			}
			seen["return:"+p.ReturnSeatCode] = true
		} else if p.ReturnSeatCode != "" {
			return passengerError(i, "returnSeatCode")
		}
	}
	if adults < 1 || adults+children > 9 || infants > adults {
		return badRequest("INVALID_PASSENGERS")
	}
	return nil
}

// luhnValid kiem tra chu so kiem tra cua so the (thuat toan Luhn).
func luhnValid(number string) bool {
	sum, double := 0, false
	for i := len(number) - 1; i >= 0; i-- {
		d := int(number[i] - '0')
		if double {
			d *= 2
			if d > 9 {
				d -= 9
			}
		}
		sum += d
		double = !double
	}
	return sum%10 == 0
}

// declinedTestCards: the thu nghiem luon bi tu choi (giong quy uoc cua cong thanh toan that).
var declinedTestCards = map[string]string{
	"4000000000000002": "CARD_DECLINED",
	"4000000000009995": "INSUFFICIENT_FUNDS",
}

var mockWallets = map[string]string{"momo": "MoMo", "zalopay": "ZaloPay", "vnpay": "VNPay"}

// validatePayment chuan hoa yeu cau thanh toan. Tra ve (provider de luu DB, ly do tu choi neu co).
// Ly do tu choi khac rong nghia la yeu cau HOP LE nhung cong thanh toan mo phong tu choi.
func validatePayment(q *paymentRequest) (provider string, declined string, err error) {
	q.PNR = strings.ToUpper(strings.TrimSpace(q.PNR))
	q.Email = strings.ToLower(strings.TrimSpace(q.Email))
	if len(q.PNR) != 6 || !emailPattern.MatchString(q.Email) {
		return "", "", badRequest("BOOKING_NOT_FOUND")
	}
	switch q.Method {
	case "card":
		card := strings.NewReplacer(" ", "", "-", "").Replace(q.TestCard)
		if !digitsPattern.MatchString(card) || !luhnValid(card) {
			return "", "", badRequest("INVALID_CARD")
		}
		q.TestCard = card
		return "mock-card *" + card[len(card)-4:], declinedTestCards[card], nil
	case "ewallet":
		name, ok := mockWallets[q.Wallet]
		if !ok {
			return "", "", badRequest("INVALID_WALLET")
		}
		return "mock-" + strings.ToLower(name), "", nil
	}
	return "", "", badRequest("INVALID_PAYMENT_METHOD")
}

// pnrAlphabet bo cac ky tu de nham (0/O, 1/I).
const pnrAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"

func newPNR() (string, error) { return newPNRFrom(rand.Reader) }

func newPNRFrom(source io.Reader) (string, error) {
	out := make([]byte, 6)
	for i := range out {
		v, err := rand.Int(source, big.NewInt(int64(len(pnrAlphabet))))
		if err != nil {
			return "", err
		}
		out[i] = pnrAlphabet[v.Int64()]
	}
	return string(out), nil
}

func formatTicketCode(prefix string, serial int64) (string, error) {
	if len(prefix) != 3 || strings.Trim(prefix, "0123456789") != "" || serial < 1 || serial > 9999999999 {
		return "", fmt.Errorf("invalid ticket prefix or sequence")
	}
	return fmt.Sprintf("%s%010d", prefix, serial), nil
}

func newPaymentRef() string {
	var b [5]byte
	_, _ = rand.Read(b[:])
	return "MOCK-" + strings.ToUpper(hex.EncodeToString(b[:]))
}

func conflict(code string) error { return bridge.NewError(bridge.StatusConflict, code) }
func notFound(code string) error { return bridge.NewError(bridge.StatusNotFound, code) }
