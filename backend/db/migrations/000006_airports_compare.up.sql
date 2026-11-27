CREATE TABLE Airports (
  code CHAR(3) PRIMARY KEY CHECK (code ~ '^[A-Z]{3}$'),
  city VARCHAR(100) NOT NULL,
  name VARCHAR(255) UNIQUE NOT NULL
);
INSERT INTO Airports(code,city,name) VALUES
 ('HAN','Ha Noi','Noi Bai'),('SGN','Ho Chi Minh City','Tan Son Nhat'),
 ('DAD','Da Nang','Da Nang Airport'),('PQC','Phu Quoc','Phu Quoc Airport'),
 ('CXR','Nha Trang','Cam Ranh Airport'),('VCA','Can Tho','Can Tho Airport'),
 ('HUI','Hue','Phu Bai Airport'),('HPH','Hai Phong','Cat Bi Airport');

-- Give first class real fare and seat rows for the seeded schema.
UPDATE Seats SET class='firstClass' WHERE seat_code ~ '^1[A-F]$' AND class='business';
UPDATE FlightFares SET seats_total=GREATEST(seats_total-6,0) WHERE class='business';
INSERT INTO FlightFares(flight_id,class,price,seats_total)
SELECT flight_id,'firstClass',price*3/2,6 FROM FlightFares WHERE class='business'
ON CONFLICT (flight_id,class) DO NOTHING;

ALTER TABLE FlightFares ADD COLUMN checked_baggage_kg INT NOT NULL DEFAULT 20,
  ADD COLUMN change_fee INT NOT NULL DEFAULT 860000,
  ADD COLUMN cancel_fee INT NOT NULL DEFAULT 860000;
UPDATE FlightFares SET checked_baggage_kg=30,change_fee=360000,cancel_fee=360000 WHERE class='business';
UPDATE FlightFares SET checked_baggage_kg=40,change_fee=0,cancel_fee=0 WHERE class='firstClass';
