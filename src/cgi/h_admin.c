/* Customer management and reporting (admin only). */
#include "handlers.h"
#include "../common/ipc.h"
#include "../common/logger.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Runs sql and sends {"<key>": [rows]}. */
static int send_rows(Req *req, const char *key, MYSQL_RES *res)
{
    if (!res)
        return db_fail(req);
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, key);
    jw_rows(&w, res);
    jw_end_obj(&w);
    send_json(req, 200, &w);
    jw_free(&w);
    mysql_free_result(res);
    return 1;
}

/* ---------- customers ---------- */

static int list_customers(Req *req)
{
    const char *q = param_s(req, "q");
    char pat[210];
    snprintf(pat, sizeof pat, "%%%s%%", q);
    return send_rows(req, "customers", db_query(&req->db,
        "SELECT u.id, u.name, u.email, u.phone, u.active, u.created_at, u.last_login_at, "
        "COUNT(o.id) AS orders, "
        "COALESCE(SUM(CASE WHEN o.status IN " PAID_STATES " THEN o.total_cents END), 0) AS spent_cents "
        "FROM users u LEFT JOIN orders o ON o.user_id = u.id "
        "WHERE u.role='customer' AND (? = '' OR u.name LIKE ? OR u.email LIKE ? OR u.phone LIKE ?) "
        "GROUP BY u.id ORDER BY spent_cents DESC, u.id DESC LIMIT 500",
        "ssss", q, pat, pat, pat));
}

static int get_customer(Req *req)
{
    MYSQL_RES *res = db_query(&req->db,
        "SELECT id, name, email, phone, address, active, created_at, last_login_at "
        "FROM users WHERE id=? AND role='customer'", "l", req->id);
    if (!res)
        return db_fail(req);
    MYSQL_ROW row = mysql_fetch_row(res);
    if (!row) {
        mysql_free_result(res);
        return send_error(req, 404, "Customer not found"), 1;
    }
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "customer");
    jw_row(&w, res, row);
    mysql_free_result(res);

    res = db_query(&req->db,
        "SELECT id, status, total_cents, created_at, paid_at FROM orders "
        "WHERE user_id=? ORDER BY id DESC", "l", req->id);
    if (!res) {
        jw_free(&w);
        return db_fail(req);
    }
    jw_key(&w, "orders");
    jw_rows(&w, res);
    mysql_free_result(res);
    jw_end_obj(&w);
    send_json(req, 200, &w);
    jw_free(&w);
    return 1;
}

static int set_customer_active(Req *req)
{
    int active = param_int(req, "active", 1) ? 1 : 0;
    long long n = db_exec(&req->db, "UPDATE users SET active=? WHERE id=? AND role='customer'",
                          "dl", active, req->id);
    if (n < 0)
        return db_fail(req);
    if (db_scalar(&req->db, 0, "SELECT COUNT(*) FROM users WHERE id=? AND role='customer'", "l", req->id) == 0)
        return send_error(req, 404, "Customer not found"), 1;
    if (!active)   /* force logout everywhere */
        db_exec(&req->db, "DELETE FROM sessions WHERE user_id=?", "l", req->id);
    audit(req, "CUSTOMER_%s id=%lld", active ? "ENABLE" : "DISABLE", req->id);
    send_ok(req, active ? "Customer account enabled" : "Customer account disabled");
    return 1;
}

/* ---------- reports ---------- */

static int report_summary(Req *req)
{
    DB *db = &req->db;
    struct { const char *key, *sql; } q[] = {
        { "revenue_cents",       "SELECT COALESCE(SUM(total_cents),0) FROM orders WHERE status IN " PAID_STATES },
        { "revenue_today_cents", "SELECT COALESCE(SUM(total_cents),0) FROM orders WHERE status IN " PAID_STATES
                                 " AND paid_at >= CURDATE()" },
        { "revenue_30d_cents",   "SELECT COALESCE(SUM(total_cents),0) FROM orders WHERE status IN " PAID_STATES
                                 " AND paid_at >= CURDATE() - INTERVAL 29 DAY" },
        { "orders_total",        "SELECT COUNT(*) FROM orders" },
        { "orders_paid",         "SELECT COUNT(*) FROM orders WHERE status IN " PAID_STATES },
        { "orders_to_fulfil",    "SELECT COUNT(*) FROM orders WHERE status IN ('PAID','PROCESSING')" },
        { "customers",           "SELECT COUNT(*) FROM users WHERE role='customer'" },
        { "products_active",     "SELECT COUNT(*) FROM products WHERE active=1" },
        { "units_in_stock",      "SELECT COALESCE(SUM(stock),0) FROM products WHERE active=1" },
        { "stock_value_cents",   "SELECT COALESCE(SUM(stock * price_cents),0) FROM products WHERE active=1" },
        { "low_stock_products",  "SELECT COUNT(*) FROM products WHERE active=1 AND stock <= reorder_level" },
        { "out_of_stock",        "SELECT COUNT(*) FROM products WHERE active=1 AND stock = 0" },
        { "open_alerts",         "SELECT COUNT(*) FROM stock_alerts WHERE resolved_at IS NULL" },
    };
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "summary");
    jw_obj(&w);
    for (size_t i = 0; i < sizeof q / sizeof q[0]; i++) {
        long long v = db_scalar(db, -1, q[i].sql, "");
        if (v < 0) {
            jw_free(&w);
            return db_fail(req);
        }
        jw_kint(&w, q[i].key, v);
    }
    jw_end_obj(&w);

    MYSQL_RES *res = db_query(db, "SELECT status, COUNT(*) AS orders FROM orders GROUP BY status", "");
    if (!res) {
        jw_free(&w);
        return db_fail(req);
    }
    jw_key(&w, "by_status");
    jw_rows(&w, res);
    mysql_free_result(res);
    jw_end_obj(&w);
    send_json(req, 200, &w);
    jw_free(&w);
    return 1;
}

static int clamp_days(Req *req)
{
    long long d = param_int(req, "days", 30);
    return d < 1 ? 1 : d > 365 ? 365 : (int)d;
}

static int report_sales(Req *req)
{
    return send_rows(req, "sales", db_query(&req->db,
        "SELECT DATE(paid_at) AS day, COUNT(*) AS orders, SUM(total_cents) AS revenue_cents "
        "FROM orders WHERE status IN " PAID_STATES " AND paid_at >= CURDATE() - INTERVAL ? DAY "
        "GROUP BY DATE(paid_at) ORDER BY day", "d", clamp_days(req) - 1));
}

static int report_top_products(Req *req)
{
    long long limit = param_int(req, "limit", 10);
    if (limit < 1 || limit > 100)
        limit = 10;
    return send_rows(req, "products", db_query(&req->db,
        "SELECT oi.product_id, oi.product_name, SUM(oi.qty) AS units, "
        "SUM(oi.qty * oi.unit_price_cents) AS revenue_cents "
        "FROM order_items oi JOIN orders o ON o.id = oi.order_id "
        "WHERE o.status IN " PAID_STATES " AND o.paid_at >= CURDATE() - INTERVAL ? DAY "
        "GROUP BY oi.product_id, oi.product_name ORDER BY revenue_cents DESC LIMIT ?",
        "dl", clamp_days(req) - 1, limit));
}

static int report_categories(Req *req)
{
    return send_rows(req, "categories", db_query(&req->db,
        "SELECT p.category, SUM(oi.qty) AS units, SUM(oi.qty * oi.unit_price_cents) AS revenue_cents "
        "FROM order_items oi JOIN orders o ON o.id = oi.order_id JOIN products p ON p.id = oi.product_id "
        "WHERE o.status IN " PAID_STATES " AND o.paid_at >= CURDATE() - INTERVAL ? DAY "
        "GROUP BY p.category ORDER BY revenue_cents DESC", "d", clamp_days(req) - 1));
}

static int report_inventory(Req *req)
{
    return send_rows(req, "inventory", db_query(&req->db,
        "SELECT p.id, p.sku, p.name, p.category, p.stock, p.reorder_level, p.price_cents, "
        "p.stock * p.price_cents AS stock_value_cents, (p.stock <= p.reorder_level) AS low_stock, "
        "COALESCE((SELECT SUM(oi.qty) FROM order_items oi JOIN orders o ON o.id = oi.order_id "
        "  WHERE oi.product_id = p.id AND o.status IN " PAID_STATES
        "  AND o.paid_at >= CURDATE() - INTERVAL 29 DAY), 0) AS sold_30d "
        "FROM products p WHERE p.active=1 ORDER BY low_stock DESC, p.stock ASC", ""));
}

static int report_inventory_log(Req *req)
{
    long long pid = param_int(req, "product_id", 0);
    return send_rows(req, "log", db_query(&req->db,
        "SELECT l.id, l.product_id, p.name AS product_name, l.delta, l.stock_after, l.reason, "
        "l.order_id, u.email AS by_user, l.note, l.created_at "
        "FROM inventory_log l JOIN products p ON p.id = l.product_id "
        "LEFT JOIN users u ON u.id = l.user_id "
        "WHERE (? = 0 OR l.product_id = ?) ORDER BY l.id DESC LIMIT 200", "ll", pid, pid));
}

static int report_alerts(Req *req)
{
    return send_rows(req, "alerts", db_query(&req->db,
        "SELECT a.id, a.product_id, p.sku, p.name, a.stock AS stock_when_raised, p.stock AS stock_now, "
        "p.reorder_level, a.created_at FROM stock_alerts a JOIN products p ON p.id = a.product_id "
        "WHERE a.resolved_at IS NULL ORDER BY a.created_at DESC", ""));
}

static void csv_field(Buf *b, const char *s)
{
    if (!s)
        return;
    /* Prefix values Excel would treat as formulas (CSV injection). */
    int formula = (*s == '=' || *s == '+' || *s == '-' || *s == '@');
    buf_putc(b, '"');
    if (formula)
        buf_putc(b, '\'');
    for (; *s; s++) {
        if (*s == '"')
            buf_putc(b, '"');
        buf_putc(b, *s);
    }
    buf_putc(b, '"');
}

static int report_orders_csv(Req *req)
{
    if (!heavy_begin(req))   /* exports are expensive: share the CPU-heavy slots */
        return 1;
    MYSQL_RES *res = db_query(&req->db,
        "SELECT o.id, o.created_at, o.paid_at, o.status, u.name, u.email, "
        "(SELECT SUM(qty) FROM order_items WHERE order_id=o.id), "
        "FORMAT(o.total_cents / 100, 2, 'en_IN'), o.tracking_number "
        "FROM orders o JOIN users u ON u.id = o.user_id "
        "WHERE o.created_at >= CURDATE() - INTERVAL ? DAY ORDER BY o.id", "d", clamp_days(req) - 1);
    if (!res)
        return db_fail(req);
    Buf b;
    buf_init(&b);
    buf_puts(&b, "order_id,created_at,paid_at,status,customer,email,items,total_inr,tracking\r\n");
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(res))) {
        for (int i = 0; i < 9; i++) {
            if (i)
                buf_putc(&b, ',');
            csv_field(&b, row[i]);
        }
        buf_puts(&b, "\r\n");
    }
    mysql_free_result(res);
    add_header(req, "Content-Disposition: attachment; filename=\"orders-last-%dd.csv\"", clamp_days(req));
    send_raw(req, 200, "text/csv; charset=utf-8", buf_str(&b), b.len);
    buf_free(&b);
    audit(req, "EXPORT orders.csv days=%d", clamp_days(req));
    return 1;
}

/* ---------- system (IPC) ---------- */

static int all_digits(const char *s)
{
    if (*s == '-')
        s++;
    if (!*s)
        return 0;
    for (; *s; s++)
        if (*s < '0' || *s > '9')
            return 0;
    return 1;
}

/* Live server view: shared-memory counters written by every CGI process, plus the
 * daemon's own status fetched over its Unix domain socket. */
static int report_system(Req *req)
{
    JW w;
    jw_init(&w);
    jw_obj(&w);

    jw_key(&w, "live");
    LiveStats *s = stats_attach(1);
    if (s && stats_lock() == 0) {
        LiveStats c = *s;   /* copy inside the critical section, format outside it */
        stats_unlock();
        jw_obj(&w);
        jw_kint(&w, "since_ms", c.created_at);
        jw_kint(&w, "requests", c.requests);
        jw_kint(&w, "status_2xx", c.status_2xx);
        jw_kint(&w, "status_4xx", c.status_4xx);
        jw_kint(&w, "status_5xx", c.status_5xx);
        jw_kint(&w, "avg_ms", c.requests ? c.total_ms / c.requests : 0);
        jw_kint(&w, "in_flight", c.in_flight);
        jw_kint(&w, "peak_in_flight", c.peak_in_flight);
        jw_kint(&w, "logins_ok", c.logins_ok);
        jw_kint(&w, "logins_failed", c.logins_failed);
        jw_kint(&w, "orders_placed", c.orders_placed);
        jw_kint(&w, "payments_ok", c.payments_ok);
        jw_kint(&w, "payments_declined", c.payments_declined);
        jw_kint(&w, "events_sent", c.events_sent);
        jw_kint(&w, "events_dropped", c.events_dropped);
        jw_kint(&w, "heavy_slots", req->cfg.heavy_slots);
        jw_kint(&w, "heavy_in_use", c.heavy_in_use);
        jw_kint(&w, "heavy_peak", c.heavy_peak);
        jw_kint(&w, "heavy_waits", c.heavy_waits);
        jw_kint(&w, "my_pid", getpid());
        jw_key(&w, "recent");
        jw_arr(&w);
        for (int i = 1; i <= STATS_RECENT; i++) {   /* newest first */
            RecentRequest *r = &c.recent[(c.recent_next - i + STATS_RECENT) % STATS_RECENT];
            if (!r->at_ms)
                continue;
            jw_obj(&w);
            jw_kint(&w, "at_ms", r->at_ms);
            jw_kint(&w, "pid", r->pid);
            jw_kstr(&w, "method", r->method);
            jw_kstr(&w, "path", r->path);
            jw_kint(&w, "status", r->status);
            jw_kint(&w, "ms", r->ms);
            jw_end_obj(&w);
        }
        jw_end_arr(&w);
        jw_end_obj(&w);
    } else {
        jw_null(&w);
    }

    static char reply[8192];
    jw_key(&w, "daemon");
    if (daemon_request(&req->cfg, "STATUS", reply, sizeof reply) == 0) {
        jw_obj(&w);
        char *save = NULL;
        for (char *line = strtok_r(reply, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *eq = strchr(line, '=');
            if (!eq)
                continue;
            *eq = '\0';
            if (all_digits(eq + 1))
                jw_kint(&w, line, atoll(eq + 1));
            else
                jw_kstr(&w, line, eq + 1);
        }
        jw_end_obj(&w);
    } else {
        jw_null(&w);
    }

    jw_key(&w, "daemon_events");
    jw_arr(&w);
    if (daemon_request(&req->cfg, "EVENTS", reply, sizeof reply) == 0) {
        char *save = NULL;
        for (char *line = strtok_r(reply, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *f[5];
            int k = 0;
            char *fs = NULL;
            for (char *t = strtok_r(line, "|", &fs); t && k < 5; t = strtok_r(NULL, "|", &fs))
                f[k++] = t;
            if (k < 4)
                continue;
            jw_obj(&w);
            jw_kint(&w, "at_ms", atoll(f[0]));
            jw_kstr(&w, "kind", f[1]);
            jw_kint(&w, "id", atoll(f[2]));
            jw_kint(&w, "latency_ms", atoll(f[3]));
            jw_kstr(&w, "text", k > 4 ? f[4] : "");
            jw_end_obj(&w);
        }
    }
    jw_end_arr(&w);
    jw_end_obj(&w);
    send_json(req, 200, &w);
    jw_free(&w);
    return 1;
}

/* Last N lines of the audit log, read backwards from the end of the file with lseek(). */
static int report_activity(Req *req)
{
    long long n = param_int(req, "lines", 40);
    if (n < 1 || n > 500)
        n = 40;
    char path[512];
    snprintf(path, sizeof path, "%s/audit.log", req->cfg.log_dir);
    Buf b;
    buf_init(&b);
    tail_lines(path, (int)n, &b);
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "lines");
    jw_arr(&w);
    char *save = NULL;
    for (char *line = strtok_r(b.s ? b.s : (char *)"", "\n", &save); line; line = strtok_r(NULL, "\n", &save))
        jw_str(&w, line);
    jw_end_arr(&w);
    jw_end_obj(&w);
    send_json(req, 200, &w);
    jw_free(&w);
    buf_free(&b);
    return 1;
}

int handle_admin(Req *req)
{
    if (strncmp(req->path, "/customers", 10) != 0 && strncmp(req->path, "/reports", 8) != 0 &&
        strncmp(req->path, "/system", 7) != 0)
        return 0;
    if (!require_admin(req))
        return 1;
    if (route(req, "GET", "/customers"))                 return list_customers(req);
    if (route(req, "GET", "/customers/:id"))             return get_customer(req);
    if (route(req, "POST", "/customers/:id/active"))     return set_customer_active(req);
    if (route(req, "GET", "/reports/summary"))           return report_summary(req);
    if (route(req, "GET", "/reports/sales"))             return report_sales(req);
    if (route(req, "GET", "/reports/top-products"))      return report_top_products(req);
    if (route(req, "GET", "/reports/categories"))        return report_categories(req);
    if (route(req, "GET", "/reports/inventory"))         return report_inventory(req);
    if (route(req, "GET", "/reports/inventory-log"))     return report_inventory_log(req);
    if (route(req, "GET", "/reports/alerts"))            return report_alerts(req);
    if (route(req, "GET", "/reports/orders.csv"))        return report_orders_csv(req);
    if (route(req, "GET", "/reports/system"))            return report_system(req);
    if (route(req, "GET", "/reports/activity"))          return report_activity(req);
    if (route(req, "POST", "/system/run")) {
        char reply[128];
        if (daemon_request(&req->cfg, "RUN", reply, sizeof reply) != 0)
            return send_error(req, 503, "The retailstored daemon is not running"), 1;
        audit(req, "DAEMON_RUN requested");
        send_ok(req, "Maintenance cycle started");
        return 1;
    }
    return 0;
}
