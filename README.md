# Online Retail Store Management System

[![Linux build and test](https://github.com/aryanmandavgane02/retail-store-system/actions/workflows/linux.yml/badge.svg)](https://github.com/aryanmandavgane02/retail-store-system/actions/workflows/linux.yml)

| | |
|---|---|
| **Student** | Aryan Mandavgane · IC2025017 |
| **Course** | Operating Systems Lab · B Thangaraju |
| **Repository** | https://github.com/aryanmandavgane02/retail-store-system |
| **Linux test runs** | https://github.com/aryanmandavgane02/retail-store-system/actions |

A complete online store built with **Linux systems programming in C**, **MySQL** and **Apache**.
Customers browse, buy, pay and track orders in the browser; staff manage inventory, orders and customers
and read sales reports; a background daemon keeps stock and orders tidy.

```
Browser ──HTTP──► Apache ──fork/exec (CGI)──► api.cgi (C) ──► MySQL
                                                  │ message queue, shared memory, semaphores
                                                  ▼
                       store-admin ◄─socket/FIFO─ retailstored (C daemon, threads)
```

## Features

| Requirement | Implementation |
|---|---|
| User-friendly interface | Storefront (`/`) and admin console (`/admin.html`), responsive, no frameworks |
| Real-time inventory | Stock reserved inside the checkout transaction with `SELECT … FOR UPDATE`; every movement logged; the daemon raises low-stock alerts in real time (message queue → worker threads) |
| Secure login (admin + customers) | PBKDF2-SHA256 hashes, hashed session tokens, HttpOnly/SameSite cookies, CSRF header, lockout after 5 failures, server-side role checks |
| Add / modify / delete products | Admin CRUD; products with order history are archived, not erased |
| Online payment | Simulated card + UPI gateway (Luhn, expiry, CVV checks; only last 4 digits stored) |
| Order processing & tracking | Enforced state machine (Pending payment → Paid → Processing → Shipped → Delivered / Cancelled) with a customer-visible timeline and tracking number |
| Reporting & analysis | KPIs, 30-day revenue chart, best sellers, category revenue, inventory days-of-cover, CSV export, daily CSV reports from the daemon |

### Operating-system concepts

Every topic of the OS course has a real job in the system. See [docs/OS_CONCEPTS.md](docs/OS_CONCEPTS.md).

| Lecture | Used for |
|---|---|
| **Processes** | one CGI process per request (fork/exec); daemon (double fork, `setsid`); fork+exec report worker; `pipe`+`dup2`+`execvp` gzip pipeline; `waitpid`; `kill`; `sigwait`; `nice` |
| **Memory** | POSIX shared memory (`shm_open` + `mmap`) holding live statistics written by every web process |
| **Files** | `flock` logs; `flock`ed PID file; `O_CREAT\|O_EXCL` lock file; inode-checked log rotation; hard-link snapshots; atomic symlink; `readdir`/`stat` clean-up; `lseek` tail |
| **IPC & concurrency** | threads; producer–consumer bounded buffer (semaphores + mutex); readers–writers lock; condition variables; barrier; counting semaphore limiting CPU-heavy requests; System V message queue; pipes and a FIFO; Unix domain socket server; deadlock prevention by lock ordering |

## Quick start (Ubuntu)

```bash
sudo ./scripts/install.sh
```

Then open `http://<server>/` (shop) and `http://<server>/admin.html` (admin).
Demo card: `4111 1111 1111 1111`, any future expiry, CVV `123`.

## Run on macOS (local demo)

Needs Homebrew: `brew install mysql httpd openssl@3`. Then, from the project folder:

```bash
scripts/run-mac.sh start     # builds, starts MySQL (port 3307), Apache (port 8080) and the daemon
```

* Shop: <http://localhost:8080/>
* Admin: <http://localhost:8080/admin.html>, login `admin@store.test` / `Admin@12345` (local demo account,
  created on first start; set `ADMIN_EMAIL` / `ADMIN_PASS` before the first start to choose your own)

`scripts/run-mac.sh stop` stops everything, `status` shows what is running, and `reset` deletes the local
data for a fresh store. All local data lives in `.local/` (not committed). To use `store-admin`:

```bash
export RS_CONFIG=$PWD/.local/retailstore.conf
build/store-admin status     # also: live, watch, reports, signal run
```

## Demo walkthrough

A step-by-step tour of the features and the OS concepts, using the macOS setup above
(on a Linux install, drop the `build/` prefix and use `RS_CONFIG=/etc/retailstore/retailstore.conf`).

Open the shop in a normal browser window and the admin console in a **private window**: each window
keeps its own login, so the customer and the admin can stay signed in side by side.
In a second terminal tab, run `export RS_CONFIG=$PWD/.local/retailstore.conf` from the project folder first.

| # | Do this | What it shows |
|---|---|---|
| 1 | Shop: browse categories, search, sign up, add two items to the cart | Catalogue and accounts served by the C API (one process per request) |
| 2 | Terminal: `build/store-admin watch`, then place the order and pay with `4111 1111 1111 1111` (try `4000 0000 0000 0002` first for a decline) | Real-time events: CGI process → **message queue** → receiver thread → **bounded buffer** → worker thread → **FIFO** → this terminal |
| 3 | Admin → Orders: Start processing → Mark shipped (tracking no.) → Mark delivered; then the customer's **My orders** | Order state machine and tracking timeline |
| 4 | Admin → Products & stock: **Stock ±** down to the alert level, then open the Dashboard | Low-stock alert raised at once by a daemon worker, not on a timer |
| 5 | `build/store-admin status` | Daemon state over a **Unix domain socket** |
| 6 | `build/store-admin live`, or Admin → System (live) | Counters written by every CGI process into **POSIX shared memory**, guarded by a semaphore |
| 7 | `build/store-admin signal run` | `kill(SIGUSR1)` → `sigwait()` in the daemon → maintenance runs now |
| 8 | `rm -f .local/reports/inventory-$(date +%F).csv; build/store-admin signal run; sleep 2; build/store-admin reports` | Report worker (**fork + exec**, result through a **pipe**): today's snapshot is a **hard link** (same inode, 2 links); `sales-latest.csv.gz` is a **symlink** |
| 9 | `ps -o pid,ppid,command -p $(cat .local/run/retailstored.pid)` and `ps -M -p $(cat .local/run/retailstored.pid)` (Linux: `ps -T -p …`) | Daemon's parent is PID 1 (double fork + `setsid`); its 7 threads |
| 10 | `ipcs -q` | The System V message queue in the kernel |
| 11 | `build/store-admin summary`, `build/store-admin low-stock` | Quick reports from the database |
| 12 | `make test` | 42 unit tests, including producer–consumer, readers–writers and the barrier |

Demo payment details: card `4111 1111 1111 1111` (approved) or `4000 0000 0000 0002` (declined), any future
expiry and 3-digit CVV; UPI `name@bank` (approved) or `fail@upi` (declined). The gateway is simulated.

## Build and test

```bash
make            # build/api.cgi, build/retailstored, build/store-admin
make test       # 42 C unit tests (incl. producer-consumer, readers-writers, barrier)
BASE=http://localhost ADMIN_EMAIL=… ADMIN_PASS=… tests/api_test.sh   # 73 end-to-end checks
                # 92 with the daemon running (see docs/INSTALL.md)
```

Every push is built, installed with `scripts/install.sh` and fully tested on Ubuntu 22.04 and 24.04 by
GitHub Actions ([workflow](.github/workflows/linux.yml)). Development was done on macOS.

The end-to-end suite includes a race in which 12 concurrent buyers compete for 4 units. Exactly 4
orders succeed and stock never goes negative.

## Documentation

| Document | Contents |
|---|---|
| [docs/OS_CONCEPTS.md](docs/OS_CONCEPTS.md) | Every OS concept (processes, memory, files, IPC) → where it is in the code and how to see it |
| [docs/DESIGN.md](docs/DESIGN.md) | Architecture, database design, order state machine, concurrency, security, API reference, tests |
| [docs/INSTALL.md](docs/INSTALL.md) | Automatic and manual installation, configuration, HTTPS, troubleshooting |
| [docs/USER_MANUAL.md](docs/USER_MANUAL.md) | Guide for customers, store staff and the server operator |
| [docs/DEMO_SCRIPT.md](docs/DEMO_SCRIPT.md) | Scene-by-scene script for the demonstration video |
| [demo/demo-final.mp4](demo/demo-final.mp4) | Demonstration video (3:01, narrated): shopping, payment, order tracking, admin, real-time alerts, the daemon and the OS concepts at work |

## Project layout

```
src/common/   shared C library: MySQL wrapper, JSON, config, security, logging, payments, orders
src/cgi/      api.cgi: CGI parsing, routing and request handlers
src/daemon/   retailstored background daemon
src/tools/    store-admin command-line tool
www/          HTML, CSS and JavaScript front end
sql/          schema and sample data
conf/         Apache vhost, systemd unit, config template
scripts/      install.sh
tests/        C unit tests and end-to-end API tests
docs/         design, installation, user manual, demo script
```
