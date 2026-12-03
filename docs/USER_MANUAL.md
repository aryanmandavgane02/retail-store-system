# User Manual

There are two web interfaces and one command-line tool:

| Who | Where |
|---|---|
| Customers | `http://<server>/`: the shop |
| Store staff | `http://<server>/admin.html`: the admin console |
| Server operator | `store-admin` on the server's terminal |

---

## Part 1: Customers

### Browsing
* The home page lists every product with price and availability: **In stock**, **Only N left** or
  **Out of stock**. Stock levels are live: if someone else buys the last unit, the page shows it on reload.
* Filter with the category buttons, search with the box at the top (name, SKU or description), and change
  the order with **Sort**.

### Creating an account and logging in
1. Click **Sign up**, enter your name, email and a password (8+ characters with at least one letter and one digit).
   Phone and address are optional; the address pre-fills checkout.
2. Next time, click **Log in**. After 5 wrong passwords the account is locked for 15 minutes.

### Buying
1. Click **Add to cart** on products. The cart count in the header updates.
2. Open **Cart** to change quantities or remove items.
3. Check the shipping address and click **Place order**. Your items are now **reserved** for you.
4. The payment window opens. Pay by **Card** or **UPI**.
   You have 30 minutes to pay; after that the order is cancelled automatically and the items go back on sale.
   You can also pay later from **My orders → Pay now**.

> **Demo payment details** (no real money moves):
> | Method | Approved | Declined |
> |---|---|---|
> | Card | `4111 1111 1111 1111` or `5555 5555 5555 4444`, any future expiry, any 3-digit CVV | `4000 0000 0000 0002` |
> | UPI | any ID like `name@bank` | `fail@upi` |
>
> The store never saves your card number or CVV, only the card type and last 4 digits.

### Tracking orders
**My orders** lists every order with its status. Open one to see:
* a progress bar: Paid → Processing → Shipped → Delivered
* the **Tracking** timeline with every update and its time
* the courier tracking number once shipped
* payment attempts and their result

### Cancelling
You can cancel while the order is **Pending payment** or **Paid** (before the store starts processing it).
A paid order is marked **Refunded**, and the items return to stock.

### Your account
**My account** (your first name in the header) lets you change your name, phone and default address,
and change your password. Changing the password signs you out on all other devices.

---

## Part 2: Store staff (admin console)

Log in at `/admin.html` with an administrator account. Customer accounts cannot open the console.

### Dashboard
* **KPIs:** revenue today / 30 days / all time, orders waiting to be fulfilled, customers, value of stock,
  low-stock and out-of-stock counts (highlighted in orange when non-zero).
* **Revenue, last 30 days:** one bar per day; hover a bar for the amount and number of orders.
* **Top products** by revenue.
* **Orders by status:** click a status to open the filtered order list.
* **Low-stock alerts:** raised automatically by the background daemon when stock falls to the reorder level.
  Click **Restock** to add stock directly from here.

### Products & stock
| Task | How |
|---|---|
| Add a product | **+ Add product**: SKU (unique), category, name, description, price in ₹, low-stock alert level, opening stock |
| Edit | **Edit**: change details, price, alert level, or set **Archived** to hide it from the shop |
| Receive goods / fix a count | **Stock ±**: choose *Restock* or *Correction*, enter `+25` or `-2`, add a note (e.g. invoice number). Stock can never go below zero |
| See stock history | **History**: every sale, cancellation, restock and correction with who/when/why |
| Delete | **Delete**: products that were never ordered are removed; products with order history are archived so old orders stay intact |
| Find low stock | tick **Low stock only** |

Prices you change apply to new orders only; existing orders keep the price the customer paid.

### Orders
* Filter by status with the chips at the top, or search by order number, customer name or email.
* The button on each row moves the order to its next step:
  **Start processing** (Paid → Processing) → **Mark shipped** (enter a courier tracking number, or leave it
  blank to generate one) → **Mark delivered**.
* Click a row for full details, the timeline and payments. You can add a note the customer will see.
* **Cancel & refund** is available until the order ships. Stock is returned and the payment marked refunded.
* **Export CSV** downloads the last 30 days of orders for Excel / Google Sheets.

Orders can only move forward one step at a time; the server rejects anything else.

### Customers
* See every customer with phone, join date, last login, number of orders and total spent (sorted by spend).
* Click a row for the customer's address and order history.
* **Disable** blocks a customer from logging in and signs them out immediately. **Enable** reverses it.

### System (live)
A view of the server itself, refreshed every 3 seconds:
* **Web server processes:** requests served (each one is a separate `api.cgi` process), how many are
  running right now and the peak, logins, orders, payments, and the last 16 requests with their process IDs
* **retailstored:** whether the daemon is running, its worker threads, queue length, events handled,
  alerts, expired orders, notifications and maintenance cycles. **Run maintenance now** triggers a cycle.
* **Recent daemon events** and the last 15 lines of the **audit log**

### Reports
Choose a period (7, 30, 90 or 365 days):
* revenue, number of paid orders, average order value
* best sellers (units and revenue)
* revenue by category
* inventory levels with 30-day sales and **days of cover** (how long current stock will last at the current
  sales rate; ∞ means no recent sales)
* **Download orders CSV**

---

## Part 3: Server operator

### `store-admin` command-line tool

```bash
export RS_CONFIG=/etc/retailstore/retailstore.conf
sudo -E /opt/retailstore/bin/store-admin <command>
```

| Command | What it does |
|---|---|
| `create-admin <email> "<name>"` | Creates an administrator (prompts for the password with echo off) |
| `reset-password <email>` | Sets a new password for any user, clears lockouts, signs them out everywhere |
| `list-users` | Table of all accounts |
| `summary` | Revenue, orders, customers and stock figures |
| `low-stock` | Products at or below their reorder level |
| `status` | The daemon's live state over its Unix socket: threads, queue depth, events, alerts, cycles |
| `run` | Ask the daemon to run maintenance now |
| `signal reload\|run\|stop` | Send SIGHUP / SIGUSR1 / SIGTERM to the daemon |
| `watch` | Live feed of store events (orders, payments, stock) from the daemon's FIFO; Ctrl-C to stop |
| `live` | Web-server counters from shared memory: requests, in-flight, logins, orders, semaphore use |
| `reports` | Report files with inode number, link count, size and symlink targets |
| `ipc-reset` | Delete shared memory, semaphores and the message queue (daemon must be stopped) |

For scripts, the password can be passed in `RS_NEW_PASSWORD` instead of typing it.

### The `retailstored` daemon

**Immediately**, for every order, payment, cancellation and stock change (the web server sends it an event):
* opens a low-stock alert the moment stock reaches the reorder level, and closes it when restocked
* writes a customer notification (payment received, shipped, cancelled) to `notifications.log`

**Every 60 seconds** (configurable), or on demand:
1. cancels orders unpaid for 30 minutes and returns their stock
2. re-checks all stock alerts (catches changes made directly in MySQL)
3. deletes expired login sessions
4. writes `inventory-latest.csv`, a dated daily copy `inventory-YYYY-MM-DD.csv`, and once a day
   `sales-YYYY-MM-DD.csv.gz` (yesterday, compressed) plus the shortcut `sales-latest.csv.gz`, in
   `/var/lib/retailstore/reports/`; dated files older than 30 days are deleted

Control it with systemd or with signals:

| Action | Command |
|---|---|
| Start / stop / status | `sudo systemctl start|stop|status retailstored` |
| Reload configuration | `sudo systemctl reload retailstored` (sends SIGHUP) |
| Run the checks immediately | `sudo -E store-admin run` (or `store-admin signal run`) |
| See what it is doing | `sudo -E store-admin status`, `store-admin watch` |
| Run once in the terminal (debugging) | `sudo -u www-data RS_CONFIG=… /opt/retailstore/bin/retailstored -1` |
| Run in the foreground | `retailstored -f` |

Only one copy can run at a time; a second one exits with "already running".

### Logs

| File | Contains |
|---|---|
| `/var/log/retailstore/audit.log` | Security and business events: logins (ok/failed/locked), registrations, product and stock changes, orders, payments, cancellations, exports, each with IP and user |
| `/var/log/retailstore/error.log` | Database errors from the API |
| `/var/log/retailstore/retailstored.log` | Daemon activity: expired orders, stock alerts, reports, signals |
| `/var/log/retailstore/notifications.log` | Simulated customer emails written by the daemon |
| `/var/log/apache2/retailstore-*.log` | Apache access and error logs |

### Backups

```bash
sudo mysqldump --single-transaction retailstore | gzip > retailstore-$(date +%F).sql.gz
```
