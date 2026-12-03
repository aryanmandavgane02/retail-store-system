/* Order placement, payment, cancellation and status tracking. */
#include "handlers.h"
#include "../common/ipc.h"
#include "../common/orders.h"
#include "../common/payment.h"
#include "../common/security.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINES   50
#define MAX_QTY     100

typedef struct {
    long long pid;
    long long qty;
} Line;

static int cmp_line(const void *a, const void *b)
{
    const Line *x = a, *y = b;
    return (x->pid > y->pid) - (x->pid < y->pid);
}

/* Parses "12:2,7:1" into lines, merging duplicates and sorting by product id.
 * Returns the number of lines, or -1 on malformed input. */
static int parse_items(const char *s, Line *out)
{
    int n = 0;
    const char *p = s;
    while (*p) {
        char *end;
        long long pid = strtoll(p, &end, 10);
        if (end == p || *end != ':' || pid <= 0)
            return -1;
        p = end + 1;
        long long qty = strtoll(p, &end, 10);
        if (end == p || qty <= 0 || qty > MAX_QTY)
            return -1;
        p = end;
        if (*p == ',')
            p++;
        else if (*p)
            return -1;

        int merged = 0;
        for (int i = 0; i < n; i++) {
            if (out[i].pid == pid) {
                out[i].qty += qty;
                if (out[i].qty > MAX_QTY)
                    return -1;
                merged = 1;
            }
        }
        if (!merged) {
            if (n == MAX_LINES)
                return -1;
            out[n].pid = pid;
            out[n].qty = qty;
            n++;
        }
    }
    /* Always lock rows in ascending id order: two concurrent checkouts can then never
     * hold locks the other one is waiting for (no deadlock). */
    qsort(out, (size_t)n, sizeof *out, cmp_line);
    return n;
}

static int is_admin(Req *req) { return strcmp(req->user.role, "admin") == 0; }

/* Writes {"order": {...}, "items": [...], "events": [...], "payments": [...]} */
static int write_order(Req *req, int status)
{
    MYSQL_RES *res = db_query(&req->db,
        "SELECT o.id, o.user_id, o.status, o.total_cents, o.shipping_address, o.tracking_number, "
        "o.created_at, o.paid_at, o.updated_at, u.name AS customer_name, u.email AS customer_email "
        "FROM orders o JOIN users u ON u.id = o.user_id "
        "WHERE o.id=? AND (? = 1 OR o.user_id = ?)", "ldl",
        req->id, is_admin(req), req->user.id);
    if (!res)
        return db_fail(req);
    MYSQL_ROW row = mysql_fetch_row(res);
    if (!row) {
        mysql_free_result(res);
        return send_error(req, 404, "Order not found"), 1;
    }
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "order");
    jw_row(&w, res, row);
    mysql_free_result(res);

    static const struct { const char *key, *sql; } parts[] = {
        { "items",    "SELECT product_id, product_name, qty, unit_price_cents, "
                      "qty * unit_price_cents AS line_total_cents FROM order_items "
                      "WHERE order_id=? ORDER BY product_name" },
        { "events",   "SELECT status, note, actor, created_at FROM order_events "
                      "WHERE order_id=? ORDER BY id" },
        { "payments", "SELECT id, method, amount_cents, status, txn_ref, card_brand, card_last4, "
                      "upi_id, message, created_at FROM payments WHERE order_id=? ORDER BY id" },
    };
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++) {
        res = db_query(&req->db, parts[i].sql, "l", req->id);
        if (!res) {
            jw_free(&w);
            return db_fail(req);
        }
        jw_key(&w, parts[i].key);
        jw_rows(&w, res);
        mysql_free_result(res);
    }
    jw_end_obj(&w);
    send_json(req, status, &w);
    jw_free(&w);
    return 1;
}

static int place_order(Req *req)
{
    if (!require_login(req))
        return 1;
    Line lines[MAX_LINES];
    int n = parse_items(param_s(req, "items"), lines);
    if (n <= 0)
        return send_error(req, 400, "Your cart is empty or invalid"), 1;

    char address[501];
    snprintf(address, sizeof address, "%s", param_s(req, "address"));
    if (!*address) {
        MYSQL_RES *r = db_query(&req->db, "SELECT address FROM users WHERE id=?", "l", req->user.id);
        MYSQL_ROW row = r ? mysql_fetch_row(r) : NULL;
        if (row && row[0])
            snprintf(address, sizeof address, "%s", row[0]);
        if (r)
            mysql_free_result(r);
    }
    if (strlen(address) < 10)
        return send_error(req, 400, "Enter a full shipping address"), 1;

    if (db_begin(&req->db) != 0)
        return db_fail(req);

    char names[MAX_LINES][151];
    long long prices[MAX_LINES], total = 0;
    for (int i = 0; i < n; i++) {
        /* FOR UPDATE takes a row lock: a second buyer of the same item blocks here
         * until we commit, so stock can never be sold twice. */
        MYSQL_RES *res = db_query(&req->db,
            "SELECT name, price_cents, stock, active FROM products WHERE id=? FOR UPDATE",
            "l", lines[i].pid);
        if (!res) {
            db_rollback(&req->db);
            return db_fail(req);
        }
        MYSQL_ROW row = mysql_fetch_row(res);
        char msg[256];
        if (!row || atoi(row[3]) == 0) {
            mysql_free_result(res);
            db_rollback(&req->db);
            snprintf(msg, sizeof msg, "Product #%lld is no longer available", lines[i].pid);
            return send_error(req, 409, msg), 1;
        }
        long long stock = atoll(row[2]);
        snprintf(names[i], sizeof names[i], "%s", row[0]);
        prices[i] = atoll(row[1]);
        mysql_free_result(res);
        if (stock < lines[i].qty) {
            db_rollback(&req->db);
            snprintf(msg, sizeof msg, "Only %lld left of \"%.150s\"", stock, names[i]);
            return send_error(req, 409, msg), 1;
        }
        total += prices[i] * lines[i].qty;
    }

    if (db_exec(&req->db,
            "INSERT INTO orders (user_id, status, total_cents, shipping_address) "
            "VALUES (?, 'PENDING_PAYMENT', ?, ?)", "lls", req->user.id, total, address) < 0) {
        db_rollback(&req->db);
        return db_fail(req);
    }
    long long oid = db_last_id(&req->db);

    for (int i = 0; i < n; i++) {
        if (db_exec(&req->db,
                "INSERT INTO order_items (order_id, product_id, product_name, qty, unit_price_cents) "
                "VALUES (?, ?, ?, ?, ?)", "llsll", oid, lines[i].pid, names[i], lines[i].qty, prices[i]) < 0 ||
            db_exec(&req->db, "UPDATE products SET stock = stock - ? WHERE id=?", "ll",
                    lines[i].qty, lines[i].pid) < 0 ||
            db_exec(&req->db,
                "INSERT INTO inventory_log (product_id, delta, stock_after, reason, order_id, user_id) "
                "SELECT id, ?, stock, 'SALE', ?, ? FROM products WHERE id=?", "llll",
                -lines[i].qty, oid, req->user.id, lines[i].pid) < 0) {
            db_rollback(&req->db);
            return db_fail(req);
        }
    }
    if (db_exec(&req->db, "INSERT INTO order_events (order_id, status, note, actor) "
                          "VALUES (?, 'PENDING_PAYMENT', ?, 'customer')", "ls", oid,
                          "Order placed, stock reserved") < 0 ||
        db_commit(&req->db) != 0) {
        db_rollback(&req->db);
        return db_fail(req);
    }
    audit(req, "ORDER_PLACE id=%lld lines=%d total=%lld", oid, n, total);
    STATS_UPDATE(s->orders_placed++);
    char evtext[48];
    snprintf(evtext, sizeof evtext, "%d line(s), Rs %lld", n, total / 100);
    ipc_event_send(&req->cfg, EV_ORDER_PLACED, oid, evtext);
    req->id = oid;
    return write_order(req, 201);
}

static int list_orders(Req *req)
{
    if (!require_login(req))
        return 1;
    int admin = is_admin(req);
    const char *status = param_s(req, "status");
    const char *q = param_s(req, "q");
    long long qid = atoll(q);
    char pat[210];
    snprintf(pat, sizeof pat, "%%%s%%", q);

    MYSQL_RES *res = db_query(&req->db,
        "SELECT o.id, o.status, o.total_cents, o.created_at, o.paid_at, o.tracking_number, "
        "u.name AS customer_name, u.email AS customer_email, "
        "(SELECT SUM(qty) FROM order_items WHERE order_id = o.id) AS items "
        "FROM orders o JOIN users u ON u.id = o.user_id "
        "WHERE (? = 1 OR o.user_id = ?) AND (? = '' OR o.status = ?) "
        "AND (? = '' OR o.id = ? OR u.email LIKE ? OR u.name LIKE ?) "
        "ORDER BY o.id DESC LIMIT 300", "dlsssls" "s",
        admin, req->user.id, status, status, q, qid, pat, pat);
    if (!res)
        return db_fail(req);
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "orders");
    jw_rows(&w, res);
    jw_end_obj(&w);
    send_json(req, 200, &w);
    jw_free(&w);
    mysql_free_result(res);
    return 1;
}

/* Locks the order row and checks the caller may act on it. On failure a response
 * has been sent and the transaction rolled back; returns 0. */
static int lock_order(Req *req, char status_out[32], long long *total_out)
{
    if (db_begin(&req->db) != 0) {
        db_fail(req);
        return 0;
    }
    MYSQL_RES *res = db_query(&req->db,
        "SELECT status, total_cents, user_id FROM orders WHERE id=? FOR UPDATE", "l", req->id);
    if (!res) {
        db_rollback(&req->db);
        db_fail(req);
        return 0;
    }
    MYSQL_ROW row = mysql_fetch_row(res);
    if (!row || (!is_admin(req) && atoll(row[2]) != req->user.id)) {
        mysql_free_result(res);
        db_rollback(&req->db);
        send_error(req, 404, "Order not found");
        return 0;
    }
    snprintf(status_out, 32, "%s", row[0]);
    if (total_out)
        *total_out = atoll(row[1]);
    mysql_free_result(res);
    return 1;
}

static int pay_order(Req *req)
{
    if (!require_login(req))
        return 1;
    char status[32];
    long long total;
    if (!lock_order(req, status, &total))
        return 1;
    if (strcmp(status, "PENDING_PAYMENT") != 0) {
        db_rollback(&req->db);
        return send_error(req, 409, strcmp(status, "CANCELLED") == 0
                          ? "This order was cancelled (payment window expired?)"
                          : "This order is already paid"), 1;
    }

    PaymentRequest pr = {
        .method = strcmp(param_s(req, "method"), "UPI") == 0 ? "UPI" : "CARD",
        .card_number = param_s(req, "card_number"),
        .exp_month = param_s(req, "exp_month"),
        .exp_year = param_s(req, "exp_year"),
        .cvv = param_s(req, "cvv"),
        .holder = param_s(req, "card_holder"),
        .upi_id = param_s(req, "upi_id"),
        .amount_cents = total,
    };
    PaymentResult r;
    payment_charge(&pr, &r);
    if (r.invalid) {
        db_rollback(&req->db);
        return send_error(req, 400, r.message), 1;
    }

    if (db_exec(&req->db,
            "INSERT INTO payments (order_id, method, amount_cents, status, txn_ref, card_brand, "
            "card_last4, upi_id, message) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)", "lslssssss",
            req->id, pr.method, total, r.approved ? "SUCCESS" : "FAILED", r.txn_ref,
            r.brand[0] ? r.brand : NULL, r.last4[0] ? r.last4 : NULL,
            strcmp(pr.method, "UPI") == 0 ? pr.upi_id : NULL, r.message) < 0) {
        db_rollback(&req->db);
        return db_fail(req);
    }
    if (r.approved) {
        char note[128];
        snprintf(note, sizeof note, "Payment received (%s %s)", pr.method, r.txn_ref);
        if (db_exec(&req->db, "UPDATE orders SET status='PAID', paid_at=NOW() WHERE id=?", "l", req->id) < 0 ||
            db_exec(&req->db, "INSERT INTO order_events (order_id, status, note, actor) "
                              "VALUES (?, 'PAID', ?, 'customer')", "ls", req->id, note) < 0) {
            db_rollback(&req->db);
            return db_fail(req);
        }
    }
    if (db_commit(&req->db) != 0)
        return db_fail(req);
    audit(req, "PAYMENT_%s order=%lld amount=%lld method=%s txn=%s",
          r.approved ? "OK" : "DECLINED", req->id, total, pr.method, r.txn_ref);
    if (r.approved) {
        STATS_UPDATE(s->payments_ok++);
        ipc_event_send(&req->cfg, EV_ORDER_PAID, req->id, r.txn_ref);
    } else {
        STATS_UPDATE(s->payments_declined++);
    }
    if (!r.approved)
        return send_error(req, 402, r.message), 1;
    return write_order(req, 200);
}

static int cancel_order(Req *req)
{
    if (!require_login(req))
        return 1;
    char status[32];
    if (!lock_order(req, status, NULL))
        return 1;
    int allowed = strcmp(status, "PENDING_PAYMENT") == 0 || strcmp(status, "PAID") == 0 ||
                  (is_admin(req) && strcmp(status, "PROCESSING") == 0);
    if (!allowed) {
        db_rollback(&req->db);
        return send_error(req, 409, "This order can no longer be cancelled"), 1;
    }
    const char *reason = param_s(req, "reason");
    char note[256];
    snprintf(note, sizeof note, "Cancelled by %s%s%.200s", is_admin(req) ? "store" : "customer",
             *reason ? ": " : "", reason);
    if (order_cancel_locked(&req->db, req->id, req->user.id,
                            is_admin(req) ? "admin" : "customer", note) != 0 ||
        db_commit(&req->db) != 0) {
        db_rollback(&req->db);
        return db_fail(req);
    }
    audit(req, "ORDER_CANCEL id=%lld was=%s", req->id, status);
    ipc_event_send(&req->cfg, EV_ORDER_CANCELLED, req->id, status);
    return write_order(req, 200);
}

static int update_status(Req *req)
{
    if (!require_admin(req))
        return 1;
    const char *next = param_s(req, "status");
    static const char *flow[][2] = {
        { "PAID", "PROCESSING" }, { "PROCESSING", "SHIPPED" }, { "SHIPPED", "DELIVERED" },
    };
    char cur[32];
    if (!lock_order(req, cur, NULL))
        return 1;
    int ok = 0;
    for (size_t i = 0; i < sizeof flow / sizeof flow[0]; i++)
        if (strcmp(flow[i][0], cur) == 0 && strcmp(flow[i][1], next) == 0)
            ok = 1;
    if (!ok) {
        db_rollback(&req->db);
        char msg[128];
        snprintf(msg, sizeof msg, "Cannot move an order from %s to %s", cur, *next ? next : "(none)");
        return send_error(req, 409, msg), 1;
    }

    char tracking[61] = "";
    if (strcmp(next, "SHIPPED") == 0) {
        snprintf(tracking, sizeof tracking, "%s", param_s(req, "tracking_number"));
        if (!*tracking) {
            char hx[11];
            random_hex(hx, 5);
            for (char *c = hx; *c; c++)
                *c = (char)toupper((unsigned char)*c);
            snprintf(tracking, sizeof tracking, "RS%s", hx);
        }
    }
    const char *note = param_s(req, "note");
    char ev[256];
    if (*tracking)
        snprintf(ev, sizeof ev, "Shipped, tracking %s%s%.150s", tracking, *note ? ". " : "", note);
    else
        snprintf(ev, sizeof ev, "%.250s", *note ? note : (strcmp(next, "PROCESSING") == 0
                 ? "Order is being packed" : "Delivered to customer"));

    if (db_exec(&req->db, "UPDATE orders SET status=?, tracking_number=COALESCE(?, tracking_number) "
                          "WHERE id=?", "ssl", next, *tracking ? tracking : NULL, req->id) < 0 ||
        db_exec(&req->db, "INSERT INTO order_events (order_id, status, note, actor) "
                          "VALUES (?, ?, ?, 'admin')", "lss", req->id, next, ev) < 0 ||
        db_commit(&req->db) != 0) {
        db_rollback(&req->db);
        return db_fail(req);
    }
    audit(req, "ORDER_STATUS id=%lld %s->%s", req->id, cur, next);
    char evtext[48];
    snprintf(evtext, sizeof evtext, "%s -> %s", cur, next);
    ipc_event_send(&req->cfg, EV_ORDER_STATUS, req->id, evtext);
    return write_order(req, 200);
}

int handle_orders(Req *req)
{
    if (route(req, "GET", "/orders"))              return list_orders(req);
    if (route(req, "POST", "/orders"))             return place_order(req);
    if (route(req, "GET", "/orders/:id"))          return require_login(req) ? write_order(req, 200) : 1;
    if (route(req, "POST", "/orders/:id/pay"))     return pay_order(req);
    if (route(req, "POST", "/orders/:id/cancel"))  return cancel_order(req);
    if (route(req, "POST", "/orders/:id/status"))  return update_status(req);
    return 0;
}
