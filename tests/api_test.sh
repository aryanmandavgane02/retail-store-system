#!/usr/bin/env bash
# End-to-end API tests against a running installation.
#
#   BASE=http://localhost ADMIN_EMAIL=admin@store.test ADMIN_PASS=... tests/api_test.sh
#
# Optional, to test the running daemon and the IPC paths too (needs a MySQL login that
# can UPDATE orders, and RS_CONFIG pointing at the server's configuration):
#   MYSQL="mysql -uroot retailstore" STORE_ADMIN=/opt/retailstore/bin/store-admin \
#   LOG_DIR=/var/log/retailstore RS_CONFIG=/etc/retailstore/retailstore.conf
#
# Creates throwaway customers and products; safe to run repeatedly on a demo database.
set -u

BASE=${BASE:-http://localhost}
API="$BASE/api"
ADMIN_EMAIL=${ADMIN_EMAIL:-admin@store.test}
ADMIN_PASS=${ADMIN_PASS:?set ADMIN_PASS}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
RUN=$(date +%s)$$
PASS=0
FAIL=0

green() { printf '\033[32m%s\033[0m\n' "$*"; }
red()   { printf '\033[31m%s\033[0m\n' "$*"; }

# req <cookiejar> <METHOD> <path> [form-data]  -> sets $STATUS and $BODY
req() {
  local jar=$1 method=$2 path=$3 data=${4:-}
  local args=(-s -o "$TMP/body" -w '%{http_code}' -b "$TMP/$jar" -c "$TMP/$jar"
              -X "$method" -H 'X-Requested-With: RetailStore')
  [ -n "$data" ] && args+=(--data "$data")
  STATUS=$(curl "${args[@]}" "$API$path")
  BODY=$(cat "$TMP/body")
}

# json <python-expression on d>  e.g. json "d['order']['id']"
json() { printf '%s' "$BODY" | python3 -c "import sys, json; d = json.load(sys.stdin); print($1)"; }

check() {   # check <description> <expected-status>
  if [ "$STATUS" = "$2" ]; then PASS=$((PASS + 1)); green "  ok   $1 ($STATUS)"
  else FAIL=$((FAIL + 1)); red "  FAIL $1: expected $2, got $STATUS  $BODY"; fi
}
assert() {  # assert <description> <actual> <expected>
  if [ "$2" = "$3" ]; then PASS=$((PASS + 1)); green "  ok   $1 ($2)"
  else FAIL=$((FAIL + 1)); red "  FAIL $1: expected '$3', got '$2'"; fi
}

echo "== Security basics"
STATUS=$(curl -s -o /dev/null -w '%{http_code}' -X POST --data 'email=x&password=y' "$API/auth/login")
assert "POST without anti-CSRF header is rejected" "$STATUS" 403
req anon GET "/orders";                 check "orders require login" 401
req anon GET "/reports/summary";        check "reports require login" 401
req anon GET "/products?q=%27%20OR%201%3D1%20--%20"
check "SQL injection attempt in search is harmless" 200
assert "  ...and matches nothing" "$(json "len(d['products'])")" 0

echo "== Customer registration & login"
C1="cust1_$RUN@example.com"
req c1 POST /auth/register "name=Asha%20Rao&email=$C1&password=short";   check "weak password rejected" 400
req c1 POST /auth/register "name=Asha%20Rao&email=bad-email&password=secret123"; check "bad email rejected" 400
req c1 POST /auth/register "name=Asha%20Rao&email=$C1&password=secret123&address=12%20MG%20Road%2C%20Bengaluru%20560001"
check "register customer" 200
req c1x POST /auth/register "name=Dup&email=$C1&password=secret123";     check "duplicate email rejected" 409
req c1 GET /auth/me
assert "session cookie identifies customer" "$(json "d['user']['email']")" "$C1"
req c1 POST /products "sku=X&name=Hack&category=Hack&price=1";          check "customer cannot add products" 403
req c1 GET /customers;                                                    check "customer cannot list customers" 403

echo "== Admin inventory management"
req admin POST /auth/login "email=$ADMIN_EMAIL&password=$ADMIN_PASS";     check "admin login" 200
SKU="TEST-$RUN"
req admin POST /products "sku=$SKU&name=Test%20Widget&category=Testing&description=Made%20by%20tests&price=250.50&stock=5&reorder_level=2"
check "create product" 200
PID=$(json "d['product']['id']")
assert "price stored in paise" "$(json "d['product']['price_cents']")" 25050
req admin POST /products "sku=$SKU&name=Dup&category=Testing&price=1";   check "duplicate SKU rejected" 409
req admin POST /products "sku=NEG-$RUN&name=Bad&category=Testing&price=-5"; check "negative price rejected" 400
req admin PUT "/products/$PID" "sku=$SKU&name=Test%20Widget%20v2&category=Testing&price=300&reorder_level=2&active=1"
check "update product" 200
assert "name updated" "$(json "d['product']['name']")" "Test Widget v2"
req admin POST "/products/$PID/stock" "delta=-10&reason=ADJUST";          check "stock cannot go negative" 409
req admin POST "/products/$PID/stock" "delta=5&reason=RESTOCK&note=Invoice%201"; check "restock +5" 200
assert "stock now 10" "$(json "d['product']['stock']")" 10

echo "== Ordering, real-time stock and payment"
req c1 POST /orders "items=$PID:3";                                        check "place order" 201
OID=$(json "d['order']['id']")
assert "order awaits payment" "$(json "d['order']['status']")" PENDING_PAYMENT
assert "total = 3 x 300.00" "$(json "d['order']['total_cents']")" 90000
req c1 GET "/products/$PID";  assert "stock reserved immediately (10-3)" "$(json "d['product']['stock']")" 7
req c1 POST /orders "items=$PID:50";                                       check "cannot order more than stock" 409
req c1 POST "/orders/$OID/pay" "method=CARD&card_number=4111111111111112&exp_month=12&exp_year=2099&cvv=123&card_holder=Asha"
check "invalid card number rejected before charging" 400
req c1 POST "/orders/$OID/pay" "method=CARD&card_number=4000000000000002&exp_month=12&exp_year=2099&cvv=123&card_holder=Asha"
check "declined card returns 402" 402
req c1 POST "/orders/$OID/pay" "method=CARD&card_number=4111%201111%201111%201111&exp_month=12&exp_year=2099&cvv=123&card_holder=Asha"
check "valid card is approved" 200
assert "order now PAID" "$(json "d['order']['status']")" PAID
assert "only last 4 digits stored" "$(json "d['payments'][-1]['card_last4']")" 1111
assert "failed attempt recorded too" "$(json "len(d['payments'])")" 2
req c1 POST "/orders/$OID/pay" "method=UPI&upi_id=a@bank";                check "cannot pay twice" 409

echo "== Order tracking (admin)"
C2="cust2_$RUN@example.com"
req c2 POST /auth/register "name=Ravi&email=$C2&password=secret123";      check "second customer" 200
req c2 GET "/orders/$OID";                                                 check "customers cannot see others' orders" 404
req c1 POST "/orders/$OID/status" "status=SHIPPED";                        check "customer cannot change status" 403
req admin POST "/orders/$OID/status" "status=DELIVERED";                   check "cannot skip states" 409
req admin POST "/orders/$OID/status" "status=PROCESSING";                  check "PAID -> PROCESSING" 200
req admin POST "/orders/$OID/status" "status=SHIPPED&tracking_number=TRK123"; check "PROCESSING -> SHIPPED" 200
assert "tracking saved" "$(json "d['order']['tracking_number']")" TRK123
req admin POST "/orders/$OID/status" "status=DELIVERED";                   check "SHIPPED -> DELIVERED" 200
req c1 GET "/orders/$OID"
assert "customer sees 5 timeline events" "$(json "len(d['events'])")" 5
req c1 POST "/orders/$OID/cancel";                                          check "delivered order cannot be cancelled" 409

echo "== Cancellation returns stock and refunds"
req c2 POST /orders "items=$PID:2&address=Flat%204%2C%20Park%20Street%2C%20Kolkata";   check "order 2" 201
OID2=$(json "d['order']['id']")
req c2 POST "/orders/$OID2/pay" "method=UPI&upi_id=ravi@okbank";           check "UPI payment" 200
req c2 GET "/products/$PID";  assert "stock 7-2" "$(json "d['product']['stock']")" 5
req c2 POST "/orders/$OID2/cancel" "reason=Changed%20my%20mind";            check "customer cancels paid order" 200
assert "payment marked refunded" "$(json "d['payments'][0]['status']")" REFUNDED
req c2 GET "/products/$PID";  assert "stock restored" "$(json "d['product']['stock']")" 7

echo "== Concurrency: 12 buyers race for the last 4 units"
req admin POST /products "sku=RACE-$RUN&name=Limited%20Edition&category=Testing&price=999&stock=4&reorder_level=1"
RPID=$(json "d['product']['id']")
for i in $(seq 1 12); do
  ( req "r$i" POST /auth/register "name=Racer%20$i&email=race${i}_$RUN@example.com&password=secret123&address=Somewhere%20long%20enough"
    req "r$i" POST /orders "items=$RPID:1"
    echo "$STATUS" > "$TMP/race_$i" ) &
done
wait
WON=$(cat "$TMP"/race_* | grep -c '^201$')
LOST=$(cat "$TMP"/race_* | grep -c '^409$')
assert "exactly 4 orders succeed" "$WON" 4
assert "the other 8 are told it's sold out" "$LOST" 8
req admin GET "/products/$RPID"; assert "stock is exactly 0, never negative" "$(json "d['product']['stock']")" 0

echo "== Reports"
for r in summary sales top-products categories inventory inventory-log alerts; do
  req admin GET "/reports/$r"; check "report $r" 200
done
req admin GET "/reports/summary"
REV=$(json "d['summary']['revenue_cents']")
[ "$REV" -ge 90000 ] && assert "revenue includes delivered order" yes yes || assert "revenue includes delivered order" "$REV" ">=90000"
STATUS=$(curl -s -o "$TMP/csv" -w '%{http_code}' -b "$TMP/admin" "$API/reports/orders.csv?days=7")
assert "CSV export" "$STATUS" 200
assert "CSV has header" "$(head -c 8 "$TMP/csv")" "order_id"

echo "== Customer management"
C2ID=$(curl -s -b "$TMP/admin" "$API/customers?q=$C2" | python3 -c "import sys,json; print(json.load(sys.stdin)['customers'][0]['id'])")
req admin POST "/customers/$C2ID/active" "active=0";                     check "disable customer" 200
req c2 GET /orders;                                                        check "disabled customer is logged out" 401
req c2 POST /auth/login "email=$C2&password=secret123";                   check "disabled customer cannot log in" 403
req admin POST "/customers/$C2ID/active" "active=1";                     check "re-enable customer" 200

echo "== Brute-force lockout"
for i in 1 2 3 4 5; do req lock POST /auth/login "email=$C1&password=wrong$i"; done
check "5th wrong password still 401" 401
req lock POST /auth/login "email=$C1&password=secret123";                 check "account locked even with right password" 423

echo "== Product deletion"
req admin DELETE "/products/$PID";                                         check "product with orders is archived" 200
req anon GET "/products/$PID";                                             check "archived product hidden from shop" 404
req admin POST /products "sku=DEL-$RUN&name=Delete%20Me&category=Testing&price=1"
DPID=$(json "d['product']['id']")
req admin DELETE "/products/$DPID";                                        check "unused product deleted" 200
req admin GET "/products/$DPID";                                           check "deleted product gone" 404

if [ -n "${MYSQL:-}" ] && [ -n "${STORE_ADMIN:-}" ]; then
  # Needs retailstored running and RS_CONFIG pointing at the same configuration.
  pyget() { python3 -c "import sys,json; d=json.load(sys.stdin); print($1)"; }
  wait_for() {   # wait_for <seconds> <command...>: retry until the command succeeds
    local t=$1; shift
    for _ in $(seq 1 $((t * 5))); do "$@" >/dev/null 2>&1 && return 0; sleep 0.2; done
    return 1
  }

  echo "== Daemon over its Unix socket"
  "$STORE_ADMIN" status > "$TMP/status" 2>&1
  assert "store-admin status answers over the socket" "$(grep -c '^workers=' "$TMP/status")" 1

  echo "== Message queue -> worker threads: real-time low-stock alerts"
  "$STORE_ADMIN" watch > "$TMP/watch" 2>/dev/null &
  WATCH=$!
  sleep 0.5
  req admin POST /products "sku=RT-$RUN&name=Realtime%20Test&category=Testing&price=50&stock=3&reorder_level=1"
  RTPID=$(json "d['product']['id']")
  req c1x POST /auth/register "name=Realtime%20Buyer&email=rt_$RUN@example.com&password=secret123&address=Somewhere%20long%20enough"
  req c1x POST /orders "items=$RTPID:2";            check "order takes stock to the reorder level" 201
  RTOID=$(json "d['order']['id']")
  alert_open() { curl -s -b "$TMP/admin" "$API/reports/alerts" | pyget "any(a['product_id']==$RTPID for a in d['alerts'])" | grep -q True; }
  wait_for 3 alert_open && OK=yes || OK=no
  assert "alert raised within 3 s (maintenance interval is 1 h, so via the queue)" "$OK" yes
  req admin POST "/products/$RTPID/stock" "delta=10&reason=RESTOCK"
  alert_closed() { ! alert_open; }
  wait_for 3 alert_closed && OK=yes || OK=no
  assert "alert resolved in real time after restock" "$OK" yes

  echo "== Notifications and the event FIFO"
  req c1x POST "/orders/$RTOID/pay" "method=UPI&upi_id=rt@okbank"; check "pay" 200
  notified() { curl -s -b "$TMP/admin" "$API/reports/system" | pyget "d['daemon']['notifications']" | grep -qv '^0$'; }
  wait_for 3 notified && OK=yes || OK=no
  assert "worker wrote a customer notification" "$OK" yes
  sleep 0.5
  kill "$WATCH" 2>/dev/null; wait "$WATCH" 2>/dev/null
  assert "store-admin watch saw ORDER_PLACED through the FIFO" "$(grep -c "ORDER_PLACED *id=$RTOID " "$TMP/watch")" 1
  assert "...and ORDER_PAID" "$(grep -c "ORDER_PAID *id=$RTOID " "$TMP/watch")" 1

  echo "== Shared memory statistics and the counting semaphore"
  req admin GET /reports/system;                     check "system report" 200
  assert "shared memory counts requests from many processes" "$(json "d['live']['requests'] > 50")" True
  assert "orders counted across processes" "$(json "d['live']['orders_placed'] >= 6")" True
  assert "heavy semaphore never exceeded its slots" "$(json "d['live']['heavy_peak'] <= d['live']['heavy_slots']")" True
  assert "daemon status merged in" "$(json "d['daemon']['events_processed'] > 0")" True
  req admin GET "/reports/activity?lines=5";          check "audit tail (lseek)" 200
  assert "exactly 5 lines" "$(json "len(d['lines'])")" 5

  echo "== Maintenance on demand: unpaid order expiry"
  req c1x POST /orders "items=$RTPID:1";              check "order that will never be paid" 201
  EOID=$(json "d['order']['id']")
  $MYSQL -e "UPDATE orders SET created_at = NOW() - INTERVAL 2 HOUR WHERE id=$EOID"
  "$STORE_ADMIN" run >/dev/null
  expired() { curl -s -b "$TMP/c1x" "$API/orders/$EOID" | pyget "d['order']['status']" | grep -q CANCELLED; }
  wait_for 5 expired && OK=yes || OK=no
  assert "daemon cancelled the stale order" "$OK" yes
  req admin GET "/products/$RTPID"; assert "and returned its stock (11 = 3 - 2 + 10 restock - 1 + 1 back)" "$(json "d['product']['stock']")" 11

  echo "== Signals"
  "$STORE_ADMIN" signal reload >/dev/null;          check_log() { grep -q "configuration reloaded" "$1"; }
  wait_for 3 check_log "${LOG_DIR:?set LOG_DIR}/retailstored.log" && OK=yes || OK=no
  assert "SIGHUP reloads configuration" "$OK" yes
fi
echo
echo "Passed: $PASS   Failed: $FAIL"
[ "$FAIL" -eq 0 ]
