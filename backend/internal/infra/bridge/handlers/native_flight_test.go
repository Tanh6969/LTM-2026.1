package handlers

import (
 "strings"
 "testing"
 "time"
)

func TestValidateFlightSearch(t *testing.T) {
 today:=time.Date(2026,11,27,10,0,0,0,time.FixedZone("ICT",7*3600))
 base:=flightSearchRequest{From:"han",To:"sgn",Date:"2026-11-28",Class:"economy",Adults:1}
 cases:=[]struct{name string;change func(*flightSearchRequest);field string}{
  {"valid",func(*flightSearchRequest){},""},
  {"same airport",func(q *flightSearchRequest){q.To="HAN"},"arrivalCity"},
  {"past",func(q *flightSearchRequest){q.Date="2026-11-26"},"flightDate"},
  {"over year",func(q *flightSearchRequest){q.Date="2027-11-28"},"flightDate"},
  {"return before departure",func(q *flightSearchRequest){q.ReturnDate="2026-11-27"},"returnDate"},
  {"infant without adult",func(q *flightSearchRequest){q.Adults=0;q.Infants=1},"adults"},
  {"too many infants",func(q *flightSearchRequest){q.Infants=2},"infants"},
  {"bad class",func(q *flightSearchRequest){q.Class="premium"},"class"},
 }
 for _,tc:=range cases{t.Run(tc.name,func(t *testing.T){q:=base;tc.change(&q);err:=validateFlightSearch(&q,today);if tc.field==""&&err!=nil{t.Fatalf("unexpected error: %v",err)};if tc.field!=""&&(err==nil||!strings.Contains(err.Error(),tc.field)){t.Fatalf("want %s, got %v",tc.field,err)}})}
}
