#!/usr/bin/env bash
# Runs the Online Retail Store on macOS (Homebrew MySQL + Apache) for development and demos.
# Needs: brew install mysql httpd openssl@3   (Linux servers use scripts/install.sh instead)
#   scripts/run-mac.sh start    start MySQL, Apache and the daemon (first run also sets everything up)
#   scripts/run-mac.sh stop     stop all three
#   scripts/run-mac.sh status   show what is running
#   scripts/run-mac.sh reset    stop and delete all local data (orders, users...) for a fresh start
set -uo pipefail
PROJECT="$(cd "$(dirname "$0")/.." && pwd)"
HERE="$PROJECT/.local"   # all local data lives here (git-ignored)
PORT=8080; DBPORT=3307
DATA="$HERE/mysql-data"; RUN="$HERE/run"; LOGS="$HERE/logs"; REPORTS="$HERE/reports"
SOCK="$RUN/mysql.sock"; CONF="$HERE/retailstore.conf"; HCONF="$HERE/httpd.conf"
ADMIN_EMAIL="${ADMIN_EMAIL:-admin@store.test}"; ADMIN_PASS="${ADMIN_PASS:-Admin@12345}"   # local demo only
MODS="$(brew --prefix httpd)/lib/httpd/modules"
export RS_CONFIG="$CONF"
mysql_root() { mysql --socket="$SOCK" -uroot "$@"; }

setup_files() {
  mkdir -p "$RUN" "$LOGS" "$REPORTS"
  cat > "$CONF" <<C
DB_HOST=127.0.0.1
DB_PORT=$DBPORT
DB_USER=retailstore
DB_PASS=local-demo-pass
DB_NAME=retailstore
LOG_DIR=$LOGS
REPORT_DIR=$REPORTS
RUN_DIR=$RUN
SESSION_HOURS=8
PAYMENT_TIMEOUT_MIN=30
DAEMON_INTERVAL_SEC=60
COOKIE_SECURE=0
WORKERS=3
HEAVY_SLOTS=4
REPORT_KEEP_DAYS=30
LOG_MAX_KB=1024
C
  cat > "$HCONF" <<H
ServerRoot "$(brew --prefix httpd)"
Listen 127.0.0.1:$PORT
ServerName localhost
LoadModule mpm_prefork_module $MODS/mod_mpm_prefork.so
LoadModule authz_core_module $MODS/mod_authz_core.so
LoadModule mime_module $MODS/mod_mime.so
LoadModule dir_module $MODS/mod_dir.so
LoadModule alias_module $MODS/mod_alias.so
LoadModule cgi_module $MODS/mod_cgi.so
LoadModule env_module $MODS/mod_env.so
LoadModule headers_module $MODS/mod_headers.so
LoadModule log_config_module $MODS/mod_log_config.so
LoadModule unixd_module $MODS/mod_unixd.so
TypesConfig $(brew --prefix)/etc/httpd/mime.types
PidFile "$RUN/httpd.pid"
ErrorLog "$LOGS/apache-error.log"
LogFormat "%h %t \"%r\" %>s %b" common
CustomLog "$LOGS/apache-access.log" common
DocumentRoot "$PROJECT/www"
<Directory "$PROJECT/www">
    Options -Indexes
    Require all granted
    DirectoryIndex index.html
</Directory>
ScriptAlias /api "$PROJECT/build/api.cgi"
<Directory "$PROJECT/build">
    Options +ExecCGI
    Require all granted
</Directory>
SetEnv RS_CONFIG "$CONF"
Header always set X-Frame-Options "DENY"
Header always set Content-Security-Policy "default-src 'self'; img-src 'self' data:; style-src 'self'; script-src 'self'; frame-ancestors 'none'"
H
}

start_mysql() {
  if [ -S "$SOCK" ] && mysql_root -e "SELECT 1" >/dev/null 2>&1; then echo "MySQL      already running"; return; fi
  local first=0
  if [ ! -d "$DATA/mysql" ]; then
    echo "MySQL      first run: creating database files…"
    mkdir -p "$DATA"; mysqld --initialize-insecure --datadir="$DATA" >"$LOGS/mysql-init.log" 2>&1 || { echo "MySQL init failed, see $LOGS/mysql-init.log"; exit 1; }
    first=1
  fi
  mysqld --datadir="$DATA" --socket="$SOCK" --port=$DBPORT --bind-address=127.0.0.1 --mysqlx=OFF \
         --pid-file="$RUN/mysqld.pid" --log-error="$LOGS/mysql.log" >/dev/null 2>&1 &
  for _ in $(seq 1 60); do mysql_root -e "SELECT 1" >/dev/null 2>&1 && break; sleep 0.5; done
  mysql_root -e "SELECT 1" >/dev/null 2>&1 || { echo "MySQL did not start, see $LOGS/mysql.log"; exit 1; }
  echo "MySQL      started (port $DBPORT)"
  if [ $first = 1 ] || ! mysql_root -e "USE retailstore" >/dev/null 2>&1; then
    echo "Database   loading tables and the 12 sample products…"
    mysql_root < "$PROJECT/sql/schema.sql" && mysql_root < "$PROJECT/sql/seed.sql"
    mysql_root -e "CREATE USER IF NOT EXISTS 'retailstore'@'127.0.0.1' IDENTIFIED BY 'local-demo-pass';
                   GRANT SELECT, INSERT, UPDATE, DELETE ON retailstore.* TO 'retailstore'@'127.0.0.1'; FLUSH PRIVILEGES;"
    RS_NEW_PASSWORD="$ADMIN_PASS" "$PROJECT/build/store-admin" create-admin "$ADMIN_EMAIL" "Store Admin" >/dev/null && echo "Admin      created: $ADMIN_EMAIL"
  fi
}

start_all() {
  setup_files
  echo "Build      compiling the C programs…"; make -s -C "$PROJECT" >/dev/null 2>&1 || { echo "Build failed: run 'make' in $PROJECT to see why"; exit 1; }
  start_mysql
  if [ -f "$RUN/httpd.pid" ] && kill -0 "$(cat "$RUN/httpd.pid")" 2>/dev/null; then echo "Apache     already running"
  else httpd -f "$HCONF" -k start && sleep 1 && echo "Apache     started (port $PORT)"; fi
  if "$PROJECT/build/store-admin" status >/dev/null 2>&1; then echo "Daemon     already running"
  else "$PROJECT/build/retailstored" -c "$CONF" && sleep 1 && echo "Daemon     started (retailstored)"; fi
  cat <<M

  Shop:   http://localhost:$PORT/
  Admin:  http://localhost:$PORT/admin.html    ($ADMIN_EMAIL / $ADMIN_PASS)
  CLI:    export RS_CONFIG=$CONF
          $PROJECT/build/store-admin status
M
}

stop_all() {
  "$PROJECT/build/store-admin" signal stop >/dev/null 2>&1 && echo "Daemon     stopped" || echo "Daemon     not running"
  if [ -f "$RUN/httpd.pid" ]; then httpd -f "$HCONF" -k stop 2>/dev/null; echo "Apache     stopped"; else echo "Apache     not running"; fi
  if [ -f "$RUN/mysqld.pid" ] && kill "$(cat "$RUN/mysqld.pid")" 2>/dev/null; then
    for _ in $(seq 1 40); do [ -f "$RUN/mysqld.pid" ] || break; sleep 0.5; done; echo "MySQL      stopped"
  else echo "MySQL      not running"; fi
}

status_all() {
  [ -f "$RUN/mysqld.pid" ] && kill -0 "$(cat "$RUN/mysqld.pid")" 2>/dev/null && echo "MySQL      running" || echo "MySQL      stopped"
  [ -f "$RUN/httpd.pid" ] && kill -0 "$(cat "$RUN/httpd.pid")" 2>/dev/null && echo "Apache     running → http://localhost:$PORT/" || echo "Apache     stopped"
  "$PROJECT/build/store-admin" status >/dev/null 2>&1 && echo "Daemon     running" || echo "Daemon     stopped"
}

case "${1:-}" in
  start)  start_all ;;
  stop)   stop_all ;;
  status) status_all ;;
  reset)  stop_all; rm -rf "$DATA" "$RUN" "$LOGS" "$REPORTS"; echo "Local data deleted. Run scripts/run-mac.sh start for a fresh store." ;;
  *) echo "usage: $0 start|stop|status|reset"; exit 1 ;;
esac
