# Live Demonstration Script (about 8 minutes)

This is the full walkthrough for demonstrating the system live. The recorded video,
[demo/demo-final.mp4](../demo/demo-final.mp4), is a 3-minute narrated version covering the main scenes.

**Setup before the demo**
* Fresh install with the sample catalogue and one admin account.
* Two browser windows side by side: a normal window (customer) and a private window (admin).
* A terminal with three tabs: `tail -f /var/log/retailstore/audit.log`, `tail -f /var/log/retailstore/retailstored.log`, and a free shell.
* For scene 7, temporarily set `PAYMENT_TIMEOUT_MIN=1` and `DAEMON_INTERVAL_SEC=10`, then `sudo systemctl reload retailstored`.

---

### Scene 1: Introduction (0:00–0:40)
*Show the title slide, then the architecture diagram from `docs/DESIGN.md`.*

> "This is an online retail store written in C for Linux. Apache serves the web pages and runs our C program
> through CGI, MySQL stores the data, and a C daemon does background maintenance."

### Scene 2: Customer shopping (0:40–1:40)
1. Open the shop. Point out live stock badges ("Only 3 left").
2. Click the **Books** category; search for "mouse"; sort by price.
3. Click **Sign up** and register "Priya Sharma" with an address.
4. Add two items to the cart, change a quantity, open **Cart**.

### Scene 3: Real-time inventory (1:40–2:30)
1. In the admin window open **Products & stock** and note the stock of one cart item (e.g. Desk Lamp: 18).
2. In the customer window click **Place order**.
3. Refresh the admin product list: stock is now 16. "Stock is reserved the moment the order is placed, inside
   a database transaction with row locks."
4. Show the audit-log tab: `ORDER_PLACE …`.

### Scene 4: Payment (2:30–3:30)
1. In the payment window enter the declined card `4000 0000 0000 0002`. Show the error.
2. Enter `4111 1111 1111 1111`, `12/29`, `123`. Show **Payment successful** and the order turning **PAID**.
3. Point out the payments panel: the failed attempt is recorded and only `VISA •••• 1111` is stored.

### Scene 5: Order processing and tracking (3:30–4:40)
1. Admin → **Orders**. The new order is at the top with **Start processing**. Click it.
2. Open the order; click **Mark shipped**, type tracking number `DTDC12345`, add the note "Dispatched from Pune".
3. Click **Mark delivered**.
4. Back in the customer window open **My orders → the order**: the progress bar is full and the timeline
   shows each step with its time.

### Scene 6: Inventory management (4:40–5:40)
1. Admin → **+ Add product**: "Laptop Stand", SKU `HOME-004`, ₹1,299, opening stock 3, alert at 5.
2. Show it in the shop immediately.
3. **Stock ±** on Hoodie: Restock +20, note "Invoice #4471". Open **History** to show the logged movement.
4. **Delete** an item with past orders and show the message that it was archived rather than erased.

### Scene 7: The background daemon (5:40–6:40)
1. In the customer window place an order and **do not pay**.
2. Watch the daemon log tab. Within about a minute: `expired unpaid order #N, stock returned`.
3. The customer's order now shows **CANCELLED**: "Payment not received within 1 minutes; stock released".
4. Dashboard → **Low-stock alerts**: the new Laptop Stand (3 ≤ 5) appears automatically. Click **Restock**
   with +10; on the next cycle the alert closes.
5. In the shell:
   ```bash
   ps -o pid,ppid,command -C retailstored      # parent is PID 1 (systemd)
   sudo -E store-admin signal run              # kill(SIGUSR1): "SIGUSR1: running maintenance now"
   sudo -E store-admin reports                 # same inode + 2 links: hard-link snapshot; symlink
   ```

### Scene 7b: Operating-system concepts (about 2 extra minutes)
Show [OS_CONCEPTS.md](OS_CONCEPTS.md) on screen, then:
1. Terminal: `sudo -E store-admin watch`. Place an order in the browser: the event appears instantly.
   "CGI process → System V message queue → receiver thread (producer) → bounded buffer → worker
   thread (consumer) → FIFO → this terminal."
2. Admin → Products: reduce a product to its reorder level with **Stock ±**. The low-stock alert appears
   on the dashboard immediately, without waiting for the 60-second cycle.
3. Admin → **System (live)**: requests from many PIDs (one process per request) counted in **shared
   memory**; daemon status fetched over a **Unix socket**; **Run maintenance now**.
4. `sudo -E store-admin live`: the same shared memory read from a different program.
5. Counting semaphore: run the 12-buyer race test and point at "heavy semaphore peak 2" with `HEAVY_SLOTS=2`.
6. `ps -T -p $(cat /var/lib/retailstore/retailstored.pid)`: the daemon's threads.

### Scene 8: Reports (6:40–7:20)
1. Dashboard KPIs and the 30-day revenue chart.
2. **Reports** → change the period; best sellers, revenue by category, days of cover.
3. **Download orders CSV** and open it in a spreadsheet.
4. `store-admin summary` in the terminal.

### Scene 9: Security and robustness (7:20–8:00)
1. Customer tries the wrong password 5 times → "Too many failed attempts".
2. Run the race test and show the result:
   ```bash
   tests/api_test.sh | grep -A3 Concurrency
   ```
   "12 buyers raced for 4 units: exactly 4 succeeded, stock never went negative."
3. Close with the test summary line: `Passed: 92 Failed: 0`.

> "To summarise: inventory, sales and customers in one C system on Linux, with real-time stock, secure
> logins, payments, order tracking and reporting."
