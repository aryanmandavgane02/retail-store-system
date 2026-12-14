# Installation Guide

Target: **Ubuntu 22.04 or 24.04** (Debian 12 also works). Any machine or VM with 1 GB RAM is enough.

## Option A: automatic install (recommended)

```bash
git clone <your-repo-url> retail-store-system     # or copy the folder onto the machine
cd retail-store-system
sudo ./scripts/install.sh
```

The script:

1. installs `apache2`, `mysql-server`, `libmysqlclient-dev`, `libssl-dev` and `build-essential`
2. creates the `retailstore` database, loads the schema and the sample catalogue (only if empty)
3. creates a MySQL user `retailstore` with a random password and **only** SELECT/INSERT/UPDATE/DELETE rights
4. compiles the C programs and runs the unit tests
5. installs everything (paths below), writes the password into the config file
6. enables the Apache site and modules (`cgid`, `headers`) and starts the `retailstored` service
7. asks for the first administrator's email, name and password

Then open `http://<server-ip>/` for the shop and `http://<server-ip>/admin.html` for the admin console.

## Option B: manual install

```bash
# 1. Packages
sudo apt update
sudo apt install -y build-essential pkg-config apache2 mysql-server libmysqlclient-dev libssl-dev

# 2. Database
sudo mysql < sql/schema.sql
sudo mysql < sql/seed.sql                      # optional sample products
sudo mysql -e "CREATE USER 'retailstore'@'localhost' IDENTIFIED BY 'choose-a-strong-password';
               GRANT SELECT, INSERT, UPDATE, DELETE ON retailstore.* TO 'retailstore'@'localhost';"

# 3. Build, test, install
make
make test
sudo make install

# 4. Configuration: set DB_PASS to the password chosen above
sudo nano /etc/retailstore/retailstore.conf
sudo chown root:www-data /etc/retailstore/retailstore.conf
sudo chmod 0640 /etc/retailstore/retailstore.conf

# 5. Apache
sudo a2enmod cgid headers
sudo a2dissite 000-default
sudo a2ensite retailstore
sudo systemctl reload apache2

# 6. Background daemon
sudo systemctl daemon-reload
sudo systemctl enable --now retailstored

# 7. First administrator
sudo RS_CONFIG=/etc/retailstore/retailstore.conf /opt/retailstore/bin/store-admin create-admin admin@example.com "Store Admin"
```

## What goes where

| Path | Contents |
|---|---|
| `/opt/retailstore/cgi-bin/api.cgi` | The C API program Apache runs |
| `/opt/retailstore/bin/retailstored` | Background daemon |
| `/opt/retailstore/bin/store-admin` | Admin command-line tool |
| `/var/www/retailstore/` | HTML, CSS, JavaScript |
| `/etc/retailstore/retailstore.conf` | Configuration (DB password; mode 0640) |
| `/etc/apache2/sites-available/retailstore.conf` | Apache virtual host |
| `/etc/systemd/system/retailstored.service` | systemd unit for the daemon |
| `/var/log/retailstore/` | `audit.log`, `error.log`, `retailstored.log`, `notifications.log` (rotated to `.1`) |
| `/var/lib/retailstore/reports/` | CSV reports written by the daemon (daily hard-link snapshots, gzip sales reports, `sales-latest.csv.gz` symlink) |
| `/var/lib/retailstore/retailstored.{pid,sock}`, `events.fifo` | Daemon PID file (`flock`ed), control socket, live event FIFO |
| `/dev/shm/rs.stats`, `/dev/shm/sem.rs.*` | POSIX shared memory and semaphores (Linux) |

## Configuration reference

`/etc/retailstore/retailstore.conf` (each key can also be set as an environment variable `RS_<KEY>`):

| Key | Default | Meaning |
|---|---|---|
| `DB_HOST`, `DB_PORT` | `localhost`, `3306` | MySQL server |
| `DB_USER`, `DB_PASS`, `DB_NAME` | `retailstore`, n/a, `retailstore` | Credentials and schema |
| `DB_SOCKET` | (empty) | Optional unix socket path |
| `LOG_DIR` | `/var/log/retailstore` | Log files |
| `REPORT_DIR` | `/var/lib/retailstore/reports` | Daemon CSV output |
| `RUN_DIR` | `/var/lib/retailstore` | Daemon PID file, control socket, event FIFO; `ftok()` key path for the message queue |
| `WORKERS` | `3` | Daemon worker threads |
| `HEAVY_SLOTS` | `4` | Counting semaphore: concurrent password-hashing / export requests (change needs `store-admin ipc-reset` while the daemon is stopped) |
| `REPORT_KEEP_DAYS` | `30` | Dated reports older than this are deleted |
| `LOG_MAX_KB` | `1024` | Log rotation threshold |
| `SESSION_HOURS` | `8` | Login lifetime |
| `PAYMENT_TIMEOUT_MIN` | `30` | Unpaid orders are cancelled after this |
| `DAEMON_INTERVAL_SEC` | `60` | How often the daemon runs |
| `COOKIE_SECURE` | `0` | Set to `1` when serving over HTTPS |

After editing, `sudo systemctl reload retailstored` sends SIGHUP so the daemon re-reads the file.
The CGI reads it on every request, so no restart is needed.

## Verify the installation

```bash
curl -s http://localhost/api/categories          # JSON list of categories
systemctl status retailstored                     # active (running)
sudo tail /var/log/retailstore/retailstored.log   # "started (pid …)"
sudo RS_CONFIG=/etc/retailstore/retailstore.conf /opt/retailstore/bin/store-admin summary
```

Run the full end-to-end test suite (it creates test customers and products, so use a demo database):

```bash
BASE=http://localhost ADMIN_EMAIL=admin@example.com ADMIN_PASS='your-admin-password' tests/api_test.sh
```

To include the daemon and IPC tests (message queue, FIFO, shared memory, semaphore, socket, signals),
the daemon must be running and these variables set (run as root or `www-data` so the CLI can reach the
socket and shared memory):

```bash
sudo -E env MYSQL="mysql retailstore" STORE_ADMIN=/opt/retailstore/bin/store-admin \
  LOG_DIR=/var/log/retailstore RS_CONFIG=/etc/retailstore/retailstore.conf \
  BASE=http://localhost ADMIN_EMAIL=admin@example.com ADMIN_PASS='your-admin-password' tests/api_test.sh
```

## Enabling HTTPS (recommended on a public server)

```bash
sudo apt install -y certbot python3-certbot-apache
sudo certbot --apache -d shop.example.com
sudo sed -i 's/^COOKIE_SECURE=.*/COOKIE_SECURE=1/' /etc/retailstore/retailstore.conf
```

## Troubleshooting

| Symptom | Fix |
|---|---|
| Browser shows the Apache "It works" page | `sudo a2dissite 000-default && sudo systemctl reload apache2` |
| `/api/...` downloads a binary or returns 500 | `sudo a2enmod cgid && sudo systemctl restart apache2`; check `ls -l /opt/retailstore/cgi-bin/api.cgi` is executable |
| API returns 503 "database offline" | MySQL is down or `DB_PASS` is wrong: see `/var/log/retailstore/error.log` |
| API returns 500 "configuration file is unreadable" | `sudo chown root:www-data /etc/retailstore/retailstore.conf && sudo chmod 0640 …` |
| `retailstored: already running (pid N)` | Another instance holds the PID-file `flock` lock: `systemctl status retailstored` |
| System page shows "daemon offline" | `systemctl status retailstored`; the socket is `/var/lib/retailstore/retailstored.sock` |
| `store-admin live` says no statistics / counters look wrong after an upgrade | Stop the daemon, run `sudo store-admin ipc-reset`, start it again (recreates shared memory and semaphores) |
| Logins feel slow under heavy load | Requests queue on the `HEAVY_SLOTS` semaphore; raise `HEAVY_SLOTS`, then `ipc-reset` as above |
| Forgot the admin password | `sudo RS_CONFIG=/etc/retailstore/retailstore.conf /opt/retailstore/bin/store-admin reset-password admin@example.com` |
| Apache errors | `sudo tail /var/log/apache2/retailstore-error.log` |

## Uninstall

```bash
sudo systemctl disable --now retailstored
sudo a2dissite retailstore && sudo systemctl reload apache2
sudo make uninstall
sudo mysql -e "DROP DATABASE retailstore; DROP USER 'retailstore'@'localhost';"
sudo rm -rf /etc/retailstore /var/log/retailstore /var/lib/retailstore
```

## Developing on macOS

The code is portable POSIX C, so it also builds on macOS with Homebrew:

```bash
brew install mysql httpd openssl@3
make && make test
```

To run the whole system locally (MySQL, Apache and the daemon) use `scripts/run-mac.sh start`;
see "Run on macOS" in the [README](../README.md). It writes its own `httpd.conf` (Apache on port 8080 with
`mod_cgi` and `mpm_prefork`, `ScriptAlias /api` pointing at `build/api.cgi`) and runs MySQL on port 3307,
keeping all data in `.local/`. The project was developed and fully tested this way.
