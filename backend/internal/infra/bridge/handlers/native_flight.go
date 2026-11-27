package handlers

import (
 "context"
 "encoding/json"
 "fmt"
 "strings"
 "time"
 "ltm-flight/internal/infra/bridge"
)

type flightSearchRequest struct {
 From string `json:"departureCity"`
 To string `json:"arrivalCity"`
 Date string `json:"flightDate"`
 ReturnDate string `json:"returnDate"`
 Class string `json:"class"`
 Adults int `json:"adults"`
 Children int `json:"children"`
 Infants int `json:"infants"`
}

func validateFlightSearch(q *flightSearchRequest, today time.Time) error {
 q.From=strings.ToUpper(strings.TrimSpace(q.From)); q.To=strings.ToUpper(strings.TrimSpace(q.To))
 if q.From=="" {return badRequest("departureCity")}
 if q.To=="" || q.To==q.From {return badRequest("arrivalCity")}
 date,err:=time.Parse("2006-01-02",q.Date); if err!=nil{return badRequest("flightDate")}
 start:=time.Date(today.Year(),today.Month(),today.Day(),0,0,0,0,time.UTC)
 if date.Before(start)||date.After(start.AddDate(1,0,0)){return badRequest("flightDate")}
 if q.ReturnDate!="" {ret,err:=time.Parse("2006-01-02",q.ReturnDate);if err!=nil||ret.Before(date)||ret.After(start.AddDate(1,0,0)){return badRequest("returnDate")}}
 if q.Class=="" {q.Class="economy"}
 if q.Class!="economy"&&q.Class!="business"&&q.Class!="firstClass"{return badRequest("class")}
 if q.Adults<1{return badRequest("adults")}
 if q.Children<0||q.Adults+q.Children>9{return badRequest("children")}
 if q.Infants<0||q.Infants>q.Adults{return badRequest("infants")}
 return nil
}

func registerNativeFlight(r *bridge.Router,n *NativeStore) {
 r.Handle(bridge.MsgFlightSearch,bridge.AuthNone,func(ctx context.Context,s *bridge.Session,raw json.RawMessage)(any,error){
  var q flightSearchRequest; if err:=decode(raw,&q);err!=nil{return nil,err}
  if err:=validateFlightSearch(&q,time.Now().In(time.FixedZone("ICT",7*3600)));err!=nil{return nil,err}
  for _,p:=range [][2]string{{q.From,"departureCity"},{q.To,"arrivalCity"}}{var exists bool;if err:=n.Pool.QueryRow(ctx,`SELECT EXISTS(SELECT 1 FROM Airports WHERE code=$1)`,p[0]).Scan(&exists);err!=nil{return nil,err};if !exists{return nil,badRequest(p[1])}}
  key:=fmt.Sprintf("%s|%s|%s|%s|%d|%d|%d",q.From,q.To,q.Date,q.Class,q.Adults,q.Children,q.Infants)
  n.mu.Lock();cached,ok:=n.cache[key];n.mu.Unlock();if ok&&time.Now().Before(cached.until){return map[string]any{"data":cached.data},nil}
  rows,err:=n.Pool.Query(ctx,`SELECT f.flight_id,f.flight_number,a.name,da.code,aa.code,f.departure_time,f.arrival_time,fa.class::text,fa.price,
   (fa.seats_total-COALESCE((SELECT count(*) FROM Tickets t LEFT JOIN Bookings b ON b.booking_id=t.booking_id WHERE t.flight_id=f.flight_id AND t.flight_class=fa.class AND (t.status IN ('Active','CheckedIn') OR (b.hold_expires_at>now() AND b.hold_expires_at IS NOT NULL AND t.status<>'Cancelled'))),0))::int
   FROM Flights f JOIN FlightFares fa ON fa.flight_id=f.flight_id JOIN Airlines a ON a.airline_id=f.airline_id
   JOIN Airports da ON da.name=f.departure_airport JOIN Airports aa ON aa.name=f.arrival_airport
   WHERE da.code=$1 AND aa.code=$2 AND (f.departure_time AT TIME ZONE 'Asia/Ho_Chi_Minh')::date=$3
   AND f.departure_time>now() AND f.status<>'Cancelled' AND fa.class::text=$4
   AND fa.seats_total-COALESCE((SELECT count(*) FROM Tickets t LEFT JOIN Bookings b ON b.booking_id=t.booking_id WHERE t.flight_id=f.flight_id AND t.flight_class=fa.class AND (t.status IN ('Active','CheckedIn') OR (b.hold_expires_at>now() AND b.hold_expires_at IS NOT NULL AND t.status<>'Cancelled'))),0)>=$5
   ORDER BY f.departure_time`,q.From,q.To,q.Date,q.Class,q.Adults+q.Children)
  if err!=nil{return nil,err};defer rows.Close()
  items:=make([]map[string]any,0)
  for rows.Next(){var id int64;var number,airline,from,to,class string;var dep,arr time.Time;var price int64;var seats int
   if err:=rows.Scan(&id,&number,&airline,&from,&to,&dep,&arr,&class,&price,&seats);err!=nil{return nil,err}
   total:=price*int64(q.Adults*100+q.Children*75+q.Infants*10)/100
   items=append(items,map[string]any{"flightId":fmt.Sprint(id),"flightNumber":number,"airline":airline,"departureCity":from,"arrivalCity":to,"departureTime":dep.Format(time.RFC3339),"arrivalTime":arr.Format(time.RFC3339),"durationMinutes":int(arr.Sub(dep).Minutes()),"class":class,"basePrice":price,"totalPrice":total,"seatsLeft":seats})
  }
  if err:=rows.Err();err!=nil{return nil,err}
  n.mu.Lock();if n.cache==nil||len(n.cache)>256{n.cache=make(map[string]searchCache)};n.cache[key]=searchCache{time.Now().Add(30*time.Second),items};n.mu.Unlock()
  return map[string]any{"data":items},nil
 })
 r.Handle(bridge.MsgAirportList,bridge.AuthNone,func(ctx context.Context,s *bridge.Session,raw json.RawMessage)(any,error){
  rows,err:=n.Pool.Query(ctx,`SELECT code,city,name FROM Airports ORDER BY city,name`);if err!=nil{return nil,err};defer rows.Close()
  items:=make([]map[string]string,0);for rows.Next(){var code,city,name string;if err:=rows.Scan(&code,&city,&name);err!=nil{return nil,err};items=append(items,map[string]string{"code":code,"city":city,"airport":name})}
  return map[string]any{"data":items},rows.Err()
 })
 r.Handle(bridge.MsgFlightCompare,bridge.AuthNone,func(ctx context.Context,s *bridge.Session,raw json.RawMessage)(any,error){
  var q struct{IDs []int64 `json:"flightIds"`;Class string `json:"class"`};if err:=decode(raw,&q);err!=nil{return nil,err}
  if q.Class==""{q.Class="economy"};if q.Class!="economy"&&q.Class!="business"&&q.Class!="firstClass"{return nil,badRequest("class")}
  if len(q.IDs)<2||len(q.IDs)>4{return nil,badRequest("flightIds")};seen:=map[int64]bool{};for _,id:=range q.IDs{if id<=0||seen[id]{return nil,badRequest("flightIds")};seen[id]=true}
  rows,err:=n.Pool.Query(ctx,`SELECT f.flight_id,a.name,f.departure_time,f.arrival_time,MAX(fa.price) FILTER (WHERE fa.class='economy'),MAX(fa.price) FILTER (WHERE fa.class='business'),MAX(fa.price) FILTER (WHERE fa.class='firstClass'),MAX(fa.checked_baggage_kg) FILTER (WHERE fa.class::text=$2),MAX(fa.change_fee) FILTER (WHERE fa.class::text=$2),MAX(fa.cancel_fee) FILTER (WHERE fa.class::text=$2) FROM Flights f JOIN Airlines a ON a.airline_id=f.airline_id LEFT JOIN FlightFares fa ON fa.flight_id=f.flight_id WHERE f.flight_id=ANY($1) GROUP BY f.flight_id,a.name`,q.IDs,q.Class)
  if err!=nil{return nil,err};defer rows.Close();items:=make([]map[string]any,0)
  for rows.Next(){var id int64;var airline string;var dep,arr time.Time;var economy,business,first *int64;var baggage,change,cancel *int64
   if err:=rows.Scan(&id,&airline,&dep,&arr,&economy,&business,&first,&baggage,&change,&cancel);err!=nil{return nil,err}
   items=append(items,map[string]any{"flightId":fmt.Sprint(id),"airline":airline,"departureTime":dep.Format(time.RFC3339),"arrivalTime":arr.Format(time.RFC3339),"durationMinutes":int(arr.Sub(dep).Minutes()),"economyPrice":economy,"businessPrice":business,"firstPrice":first,"checkedBaggageKg":baggage,"changeFee":change,"cancelFee":cancel})
  }
  if err:=rows.Err();err!=nil{return nil,err};if len(items)!=len(q.IDs){return nil,badRequest("flightIds")}
  return map[string]any{"data":items},nil
 })
}
