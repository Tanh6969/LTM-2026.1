ALTER TABLE FlightFares DROP COLUMN checked_baggage_kg,DROP COLUMN change_fee,DROP COLUMN cancel_fee;
DELETE FROM FlightFares WHERE class='firstClass';
UPDATE FlightFares SET seats_total=seats_total+6 WHERE class='business';
UPDATE Seats SET class='business' WHERE seat_code ~ '^1[A-F]$' AND class='firstClass';
DROP TABLE Airports;
