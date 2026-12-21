#!/usr/bin/env bash
# =============================================================================
# apply_migrations.sh - Ap dung cac migration con thieu len DB (chay trong WSL/Linux)
#
#   cd backend && ./db/apply_migrations.sh          # doc DB_SOURCE tu backend/.env
#   DB_SOURCE=postgresql://... ./db/apply_migrations.sh
#
# Du an khong dung cong cu migrate nen khong co bang ghi lai migration da chay.
# Script nay kiem tra "dau hieu" cua tung migration (bang/cot/chi muc ma no tao ra);
# co roi thi bo qua, chua co thi chay file .up.sql trong MOT transaction.
# Chay lai nhieu lan van an toan.
# =============================================================================
set -euo pipefail
cd "$(dirname "$0")"

if [ -z "${DB_SOURCE:-}" ]; then
    DB_SOURCE="$(sed -n 's/^DB_SOURCE=//p' ../.env | tr -d '\r')"
fi
if [ -z "$DB_SOURCE" ]; then
    echo "Chua co DB_SOURCE (dat bien moi truong hoac sua backend/.env)." >&2
    exit 1
fi

q() { psql "$DB_SOURCE" -Atq -c "$1"; }

q "SELECT 1" >/dev/null || { echo "Khong ket noi duoc DB. Kiem tra DB_SOURCE trong backend/.env." >&2; exit 1; }

if [ "$(q "SELECT to_regclass('public.flightfares') IS NOT NULL")" != "t" ]; then
    echo "DB chua co schema 000001-000004." >&2
    echo "  DB moi/thu nghiem: psql \"\$DB_SOURCE\" -f db/full_setup.sql   (XOA du lieu cu)" >&2
    echo "  DB cu: chay tay lan luot migrations/000001..000004_*.up.sql" >&2
    exit 1
fi

# apply <ten migration> <cau SQL tra ve t neu migration da co trong DB>
apply() {
    local name="$1" check="$2"
    if [ "$(q "$check")" = "t" ]; then
        echo "  [da co]   $name"
    else
        echo "  [ap dung] $name"
        psql "$DB_SOURCE" -q -v ON_ERROR_STOP=1 --single-transaction -f "migrations/$name.up.sql"
    fi
}

echo "DB: $(q "SELECT current_database() || ' (user ' || current_user || ')'")"
apply 000005_native_auth      "SELECT to_regclass('public.sessions') IS NOT NULL"
apply 000006_airports_compare "SELECT to_regclass('public.airports') IS NOT NULL"
apply 000007_booking_flow     "SELECT to_regclass('public.idx_bookings_pending_hold') IS NOT NULL"
apply 000008_ticket_outbox    "SELECT to_regclass('public.ticketoutbox') IS NOT NULL"
apply 000009_email_outbox     "SELECT to_regclass('public.emailoutbox') IS NOT NULL"
echo "Xong."
