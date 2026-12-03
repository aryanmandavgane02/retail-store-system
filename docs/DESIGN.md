# Design Document: Online Retail Store Management System

## 1. Goals

Build a web-based retail store on Linux, written in C, that:

| Requirement (problem statement) | How it is met |
|---|---|
| User-friendly interface for inventory, sales and customers | Two browser UIs: a storefront (`index.html`) and an admin console (`admin.html`) |
| Real-time inventory, updated automatically when items sell | Stock is decremented inside the checkout transaction with row locks; every movement is written to `inventory_log` |
| Secure login for admin and customers | PBKDF2-SHA256 password hashes, random session tokens (only their SHA-256 is stored), HttpOnly/SameSite cookies, lockout after 5 failures, role checks on every endpoint |
| Add, modify, delete products | Admin CRUD API + UI; products with order history are archived instead of erased |
| Online payment processing | Simulated payment gateway module (card with Luhn/expiry/CVV checks, UPI); only brand and last 4 digits are stored |
| Order processing and tracking, placement to delivery | Enforced state machine with a timestamped event timeline visible to the customer |
| Reporting and analysis | Dashboard KPIs, daily revenue, best sellers, category revenue, inventory cover, CSV export, daemon-generated CSV snapshots |
| Stack: Linux, C, MySQL, Apache | All server code is C (C11) against libmysqlclient; served by Apache through CGI |

## 2. Architecture

```
 Browser (HTML/CSS/JS)                       Linux server
 ┌───────────────────┐   HTTP   ┌───────────────────────────────────────────────────────┐
 │ index.html  shop  │ ───────► │ Apache httpd                                          │
 │ admin.html  admin │ ◄─────── │  ├─ static files   /var/www/retailstore               │
 └───────────────────┘   JSON   │  └─ mod_cgid ──fork/exec──► api.cgi (one per request) │
                                │                               │                       │
                                │        shared memory + semaphores (live stats,        │
                                │        HEAVY_SLOTS)           │                       │
                                │                               ├── SQL ──► MySQL       │
                                │                               │           (InnoDB)    │
                                │                               │ msgsnd        ▲       │
                                │                               ▼               │       │
                                │   retailstored ◄── SysV message queue         │       │
                                │   (receiver + worker threads, maintenance, ───┘       │
                                │    socket server, report worker process)              │
                                │        ▲ Unix socket / FIFO / signals                 │
                                │   store-admin (CLI)                                   │
                                │   logs: /var/log/retailstore (flock, rotated)         │
                                └───────────────────────────────────────────────────────┘
```

Three C programs share one library (`src/common`):

| Program | Role |
|---|---|
| `api.cgi` | The JSON API. Apache starts one process per request (CGI/1.1). |
| `retailstored` | Multithreaded background daemon. It receives events from the CGI processes over a message queue and handles them in worker threads (real-time stock alerts, customer notifications). It also expires unpaid orders, purges sessions, and runs a separate report-worker process. |
| `store-admin` | Command-line tool: create the first admin, reset passwords, print summaries; talk to the daemon (socket, signals, FIFO) and read the shared-memory statistics. |

### Why CGI?

The problem statement asks for Apache and C. CGI is the standard interface between the two, and it makes the
operating-system mechanics visible: Apache `fork()`s, sets the request up as **environment variables**
(`REQUEST_METHOD`, `PATH_INFO`, `QUERY_STRING`, `HTTP_COOKIE`, `CONTENT_LENGTH`), connects the request body
to the child's **stdin**, and `exec()`s `api.cgi`. Whatever the program writes to **stdout** becomes the HTTP
response. Each request is an isolated process, so a crash in one request cannot affect another.
Measured on a laptop, an API call including the MySQL connection averages about 24 ms.

### Source layout

```
src/common/   buf.c       growable string buffer
              config.c    KEY=VALUE config file + RS_* environment overrides
              db.c        MySQL wrapper with '?' placeholders and escaping
              json.c      streaming JSON writer; serialises MySQL result sets
              security.c  PBKDF2 password hashing, random tokens, SHA-256 (OpenSSL)
              logger.c    multi-process safe log files (O_APPEND + flock)
              payment.c   simulated payment gateway
              orders.c    order cancellation + stock return (shared by API and daemon)
              ipc.c       message queue, shared memory, semaphores, Unix sockets
src/cgi/      main.c      request lifecycle, session lookup, CSRF check, routing
              cgi.c       CGI parsing (env, stdin, url-decoding, cookies) and responses
              h_auth.c    register, login, logout, account
              h_products.c catalogue, product CRUD, stock adjustments
              h_orders.c  checkout, payment, cancellation, status updates
              h_admin.c   customers and reports
src/daemon/   retailstored.c  daemon: threads, signals, maintenance, report worker
              sync.c          bounded buffer, readers-writers lock, barrier
src/tools/    store-admin.c
www/          index.html shop.js admin.html admin.js common.js style.css
sql/          schema.sql seed.sql
conf/         Apache vhost, systemd unit, config template
tests/        test_unit.c (C unit tests), api_test.sh (end-to-end HTTP tests)
```

## 3. Database design

```
users ─┬─< sessions
       └─< orders ─┬─< order_items >── products ─┬─< inventory_log
                   ├─< order_events              └─< stock_alerts
                   └─< payments
```

| Table | Purpose | Notes |
|---|---|---|
| `users` | Admins and customers | `role` ENUM, `password_hash`, `failed_logins` / `locked_until` for lockout, `active` flag |
| `sessions` | Logged-in browsers | Primary key is SHA-256 of the cookie token, so a DB leak does not leak live sessions |
| `products` | Catalogue + stock | `price_cents` as an integer (no floating-point money), `reorder_level`, `active` (soft delete), `CHECK (stock >= 0)` |
| `orders` | One row per order | `status` ENUM, `total_cents`, `paid_at`, `tracking_number` |
| `order_items` | Lines of an order | Copies `product_name` and `unit_price_cents` so later price changes don't rewrite history |
| `order_events` | Tracking timeline | Every status change with note, actor (customer/admin/daemon) and time |
| `payments` | Every payment attempt | Successful, failed and refunded; never the full card number or CVV |
| `inventory_log` | Every stock movement | `delta`, `stock_after`, reason (`INITIAL`/`SALE`/`CANCEL`/`RESTOCK`/`ADJUST`), who and which order |
| `stock_alerts` | Low-stock alerts | Opened and resolved by the daemon |

All tables are InnoDB (transactions, row locks, foreign keys) with `utf8mb4`.

## 4. Order lifecycle

```
             pay (card/UPI)        admin            admin           admin
 PENDING_PAYMENT ──────────► PAID ──────► PROCESSING ──────► SHIPPED ──────► DELIVERED
      │                       │               │
      │ customer / daemon     │ customer      │ admin
      │ (30 min timeout)      │ (refund)      │ (refund)
      └───────────────────────┴───────────────┴──────────► CANCELLED  (stock returned)
```

* **Placing an order reserves stock immediately.** Other customers see the reduced stock at once.
* If payment is not received within `PAYMENT_TIMEOUT_MIN` (default 30), the daemon cancels the order and
  returns the stock, so abandoned checkouts cannot lock up inventory.
* The server rejects any transition not in the diagram (for example PAID → DELIVERED), whatever the UI sends.
* Every transition appends to `order_events`, which is the customer's tracking timeline.

## 5. Concurrency and real-time stock

Many CGI processes run at once, so two customers can try to buy the last unit at the same moment.
Checkout (`h_orders.c: place_order`) runs in one transaction:

1. Parse the cart, merge duplicate lines, and **sort by product id**.
2. For each product: `SELECT … FOR UPDATE`. This takes an exclusive row lock, so a second buyer of the
   same product blocks until the first commits, then sees the reduced stock.
3. If any line has insufficient stock, `ROLLBACK` and return HTTP 409 ("Only N left").
4. Insert the order, its items, the stock decrement, the inventory-log rows and the first event, then `COMMIT`.

Locking rows in a fixed (ascending id) order means two carts that share products always request
locks in the same order, which rules out deadlocks. Cancellation and stock adjustments lock rows the same way.

**Verified by test:** `tests/api_test.sh` starts 12 concurrent buyers for a product with 4 units. Exactly 4
orders succeed, 8 receive "sold out", and the final stock is 0.

## 6. Security design

| Threat | Mitigation |
|---|---|
| Password theft from DB | PBKDF2-HMAC-SHA256, 120 000 iterations, 16-byte random salt per user; constant-time comparison |
| Session theft from DB | Only SHA-256(token) is stored; tokens are 256-bit from OpenSSL's CSPRNG |
| Cookie theft via JavaScript | `HttpOnly`; `Secure` when `COOKIE_SECURE=1`; `SameSite=Strict` |
| Cross-site request forgery | `SameSite=Strict` plus a required `X-Requested-With: RetailStore` header on every non-GET request (a cross-site form cannot set it) |
| SQL injection | Every value passes through `mysql_real_escape_string()` on a utf8mb4 connection via the `?` placeholder builder; `ORDER BY` uses a fixed whitelist. Tested with `' OR 1=1 --` |
| Cross-site scripting | The UI escapes all data before inserting HTML; the JSON writer escapes `< > &`; a strict Content-Security-Policy forbids inline scripts and styles |
| Brute-force login | 5 failures lock the account for 15 minutes; unknown emails cost the same CPU time as real ones (no user enumeration by timing) |
| Privilege escalation | Role checked on the server for every admin route; admin accounts can only be created with the CLI on the server |
| Insecure direct object reference | Customers' order lookups are filtered by `user_id`; other users' orders return 404 |
| Card data exposure | Card number and CVV are never stored or logged; only brand + last 4 digits |
| DB account abuse | The app's MySQL user has only SELECT/INSERT/UPDATE/DELETE on its own schema |
| Config file leak | `/etc/retailstore/retailstore.conf` is `0640 root:www-data` |
| CSV/formula injection | Exported CSV cells starting with `= + - @` are prefixed with `'` |
| Oversized requests | Bodies over 64 KB are rejected with 413 |

## 7. Operating-system concepts used

The full concept-by-concept map (Processes, Memory, Files, IPC lectures → file, function and line, with
how to see each one running) is in **[OS_CONCEPTS.md](OS_CONCEPTS.md)**. Summary:

| Lecture | Concepts and their job in the store |
|---|---|
| Processes | CGI process per request (fork/exec, env, stdin/stdout); daemon double-fork + `setsid`; fork+exec report worker; `pipe`+`fork`+`dup2`+`execvp` gzip pipeline; `waitpid` and exit-status decoding (no zombies); `kill()`; signal masks + `sigwait()`; `nice(10)` for reports |
| Memory | POSIX shared memory mapped with `mmap(MAP_SHARED)` into every process; separate address spaces after exec; copy-on-write fork |
| Files | `flock` on logs; `flock` on the PID file; `O_CREAT\|O_EXCL` lock file; inode check (`stat` vs `fstat`) for log rotation; hard-link daily archive; atomic symlink swap; `opendir`/`readdir`/`lstat`/`unlink` retention; `lseek` tail; write-`fsync`-`rename`; `dup2`; `O_CLOEXEC`/`O_NONBLOCK` via `fcntl`; `termios` |
| IPC & concurrency | pthreads; producer–consumer bounded buffer with `empty_slot`/`filled_slot` semaphores + mutex; mutex-protected critical section; readers–writers lock (monitor: mutex + condition variables); condition-variable timer; barrier; POSIX named semaphores (binary + counting); SysV message queue with priorities; pipes, self-pipe, FIFO; Unix domain socket server; deadlock prevention by lock ordering |

## 8. API reference

All endpoints are under `/api`. Requests use `application/x-www-form-urlencoded`; responses are JSON.
Non-GET requests must send `X-Requested-With: RetailStore`.

| Method | Path | Who | Purpose |
|---|---|---|---|
| POST | `/auth/register` | anyone | Create a customer account (logs in) |
| POST | `/auth/login` | anyone | Log in, sets `rs_session` cookie |
| POST | `/auth/logout` | anyone | Log out |
| GET | `/auth/me` | anyone | Current user or `null` |
| PUT | `/account` | user | Update name, phone, address |
| PUT | `/account/password` | user | Change password (signs out other devices) |
| GET | `/categories` | anyone | Categories with product counts |
| GET | `/products?q=&category=&sort=` | anyone | Catalogue search (`all=1`, `low=1` for admins) |
| GET | `/products/{id}` | anyone | One product |
| POST | `/products` | admin | Create product |
| PUT | `/products/{id}` | admin | Update product details / visibility |
| DELETE | `/products/{id}` | admin | Delete (or archive if it has orders) |
| POST | `/products/{id}/stock` | admin | Restock or correct stock (`delta`, `reason`, `note`) |
| GET | `/orders?status=&q=` | user | Own orders (admins: all) |
| POST | `/orders` | user | Checkout: `items=12:2,7:1`, `address` |
| GET | `/orders/{id}` | owner/admin | Order with items, events, payments |
| POST | `/orders/{id}/pay` | owner | `method=CARD` (+ card fields) or `method=UPI&upi_id=` |
| POST | `/orders/{id}/cancel` | owner/admin | Cancel; returns stock, refunds if paid |
| POST | `/orders/{id}/status` | admin | Advance status (`tracking_number`, `note`) |
| GET | `/customers?q=` | admin | Customers with order count and spend |
| GET | `/customers/{id}` | admin | Customer profile + orders |
| POST | `/customers/{id}/active` | admin | Enable/disable account |
| GET | `/reports/summary` | admin | KPIs and orders by status |
| GET | `/reports/sales?days=` | admin | Daily revenue |
| GET | `/reports/top-products?days=&limit=` | admin | Best sellers |
| GET | `/reports/categories?days=` | admin | Revenue by category |
| GET | `/reports/inventory` | admin | Stock, value, 30-day sales per product |
| GET | `/reports/inventory-log?product_id=` | admin | Stock movement history |
| GET | `/reports/alerts` | admin | Open low-stock alerts |
| GET | `/reports/orders.csv?days=` | admin | Orders export |
| GET | `/reports/system` | admin | Shared-memory statistics of all CGI processes + daemon status (socket) + recent daemon events |
| GET | `/reports/activity?lines=` | admin | Last lines of the audit log (read with `lseek`) |
| POST | `/system/run` | admin | Ask the daemon (socket) to run maintenance now |

Status codes: 200/201 success, 400 invalid input, 401 not logged in, 402 payment declined, 403 forbidden,
404 not found, 409 conflict (stock, state, duplicates), 423 account locked, 503 database offline.

## 9. Testing

| Suite | Command | Covers |
|---|---|---|
| C unit tests | `make test` | Luhn, payment rules, password hashing, SHA-256 vector, JSON escaping, producer–consumer buffer, readers–writers lock, barrier, `lseek` tail, inode-checked log rotation (42 checks) |
| End-to-end | `tests/api_test.sh` | 92 checks over real HTTP: auth, roles, CSRF, SQL injection, CRUD, stock, payment, state machine, refunds, the 12-buyer race, reports, CSV, lockout, deletion; and with the daemon running: socket status, real-time alerts through the message queue, notifications, the FIFO feed, shared-memory counters, the counting semaphore's limit, on-demand expiry, SIGHUP reload |

## 10. Limitations and future work

* The payment gateway is simulated. A real deployment would replace `payment_charge()` with an HTTPS call
  to a provider; the order and payment flow around it would stay the same.
* CGI opens a MySQL connection per request. For high traffic, FastCGI would keep processes and connections
  alive with the same C code structure.
* Product images are generated placeholders; an upload endpoint could be added.
* Email notifications (order shipped, low stock) could be sent by the daemon.
