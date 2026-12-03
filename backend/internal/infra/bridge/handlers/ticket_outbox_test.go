package handlers

import (
	"errors"
	"os"
	"strings"
	"testing"
)

type brokenRandom struct{}

func (brokenRandom) Read([]byte) (int, error) { return 0, errors.New("entropy unavailable") }

func TestPNRReportsEntropyFailure(t *testing.T) {
	if _, err := newPNRFrom(brokenRandom{}); err == nil {
		t.Fatal("expected crypto random error")
	}
}

func TestTicketArtifacts(t *testing.T) {
	data := ticketArtifact{PNR: "AB23CD", Contact: "Nguyễn <An>", Legs: []ticketLegInfo{{ID: "1", Number: "VN123", From: "Hà Nội", To: "Đà Nẵng", Departure: "2026-12-05"}},
		Tickets: []ticketItemInfo{{Code: "7380000000042", Passenger: "Nguyễn An", Seat: "12A", Leg: "VN123"}}}
	html, err := renderTicketHTML(data)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(html, "7380000000042") || !strings.Contains(html, "Nguyễn &lt;An&gt;") {
		t.Fatalf("bad escaped html: %s", html)
	}
	outputDir := t.TempDir()
	if preview := os.Getenv("TICKET_VISUAL_OUT"); preview != "" {
		outputDir = preview
	}
	t.Setenv("TICKET_OUTPUT_DIR", outputDir)
	path, err := renderTicketPDF(data, 7)
	if err != nil {
		t.Fatal(err)
	}
	b, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if !strings.HasPrefix(string(b), "%PDF-") || len(b) < 1000 {
		t.Fatalf("invalid pdf: %d bytes", len(b))
	}
	path2, err := renderTicketPDF(data, 7)
	if err != nil || path2 != path {
		t.Fatalf("retry should reuse complete pdf: %s %v", path2, err)
	}
}
