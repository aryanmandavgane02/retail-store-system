#!/usr/bin/env bash
# One-shot installer for Ubuntu 22.04 / 24.04 (and Debian 12).
#
#   sudo ./scripts/install.sh
#
# Unattended: sudo ADMIN_EMAIL=a@b.c ADMIN_NAME="Store Admin" RS_NEW_PASSWORD=... ./scripts/install.sh
#
# Installs Apache, MySQL and the build tools, creates the database and a
# least-privilege MySQL user, builds and installs the C programs, enables the
# Apache site and the retailstored service, then asks for the first admin.
# Safe to re-run: existing data is kept; the DB password is rotated.
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
  echo "Please run with sudo: sudo $0" >&2
  exit 1
fi
cd "$(dirname "$0")/.."

step() { printf '\n\033[1;34m==> %s\033[0m\n' "$*"; }

step "Installing packages"
export DEBIAN_FRONTEND=noninteractive
apt-get update -q
# libmysqlclient-dev on Ubuntu; Debian ships the compatible MariaDB client library instead
CLIENT_DEV=libmysqlclient-dev
apt-cache show libmysqlclient-dev >/dev/null 2>&1 || CLIENT_DEV=default-libmysqlclient-dev
SERVER=mysql-server
apt-cache show mysql-server >/dev/null 2>&1 || SERVER=default-mysql-server
apt-get install -y -q build-essential pkg-config apache2 "$SERVER" "$CLIENT_DEV" libssl-dev curl python3
systemctl enable --now mysql 2>/dev/null || systemctl enable --now mariadb

step "Creating database"
mysql < sql/schema.sql
if [ "$(mysql -N -e 'SELECT COUNT(*) FROM retailstore.products')" -eq 0 ]; then
  mysql < sql/seed.sql
  echo "Loaded sample catalogue (12 products)."
fi
DB_PASS=$(openssl rand -hex 16)
mysql <<SQL
CREATE USER IF NOT EXISTS 'retailstore'@'localhost' IDENTIFIED BY '$DB_PASS';
ALTER USER 'retailstore'@'localhost' IDENTIFIED BY '$DB_PASS';
GRANT SELECT, INSERT, UPDATE, DELETE ON retailstore.* TO 'retailstore'@'localhost';
FLUSH PRIVILEGES;
SQL
echo "MySQL user 'retailstore' can only read/write rows (no DROP/ALTER)."

step "Building and testing"
make clean >/dev/null
make
make test

step "Installing files"
make install
CONF=/etc/retailstore/retailstore.conf
sed -i "s/^DB_PASS=.*/DB_PASS=$DB_PASS/" "$CONF"
chown root:www-data "$CONF"
chmod 0640 "$CONF"

step "Configuring Apache"
a2enmod -q cgid headers
a2dissite -q 000-default >/dev/null 2>&1 || true
a2ensite -q retailstore
apache2ctl configtest
systemctl enable apache2 >/dev/null 2>&1 || true
systemctl restart apache2   # restart: also loads the newly enabled modules, and works if it was stopped

step "Starting the retailstored daemon"
systemctl daemon-reload
systemctl enable --now retailstored
systemctl restart retailstored
systemctl --no-pager --lines=0 status retailstored || true

step "Administrator account"
ADMINS=$(mysql -N -e "SELECT COUNT(*) FROM retailstore.users WHERE role='admin'")
if [ "$ADMINS" -eq 0 ]; then
  # Unattended installs (CI) can pass ADMIN_EMAIL, ADMIN_NAME and RS_NEW_PASSWORD.
  [ -n "${ADMIN_EMAIL:-}" ] || read -rp "Admin email: " ADMIN_EMAIL
  [ -n "${ADMIN_NAME:-}" ]  || read -rp "Admin name:  " ADMIN_NAME
  RS_CONFIG=$CONF /opt/retailstore/bin/store-admin create-admin "$ADMIN_EMAIL" "$ADMIN_NAME"
else
  echo "An admin already exists (use store-admin reset-password to change it)."
fi

IP=$(hostname -I 2>/dev/null | awk '{print $1}')
step "Done"
cat <<EOF
  Shop:   http://${IP:-localhost}/
  Admin:  http://${IP:-localhost}/admin.html
  Logs:   /var/log/retailstore/{audit,error,retailstored}.log
  CLI:    sudo RS_CONFIG=$CONF /opt/retailstore/bin/store-admin summary
EOF
