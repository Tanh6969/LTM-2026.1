-- name: CreateAirline :one
INSERT INTO airlines (code, ticket_prefix, name, logo_url)
VALUES ($1, $2, $3, $4)
RETURNING *;

-- name: GetAirline :one
SELECT * FROM airlines
WHERE airline_id = $1
LIMIT 1;

-- name: ListAirlines :many
SELECT * FROM airlines
ORDER BY name;
