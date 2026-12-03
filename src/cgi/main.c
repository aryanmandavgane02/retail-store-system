/* api.cgi - JSON API of the Online Retail Store, run by Apache via mod_cgi(d).
 *
 * Request lifecycle (one process per request):
 *   1. load configuration, parse the CGI environment and body
 *   2. connect to MySQL
 *   3. resolve the session cookie to a user (if any)
 *   4. reject state-changing requests without the anti-CSRF header
 *   5. dispatch to a handler, which prints the HTTP response
 */
#include "handlers.h"
#include "../common/ipc.h"
#include "../common/logger.h"
#include "../common/security.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int require_login(Req *req)
{
    if (!req->logged_in) {
        send_error(req, 401, "Please log in first");
        return 0;
    }
    return 1;
}

int require_admin(Req *req)
{
    if (!require_login(req))
        return 0;
    if (strcmp(req->user.role, "admin") != 0) {
        send_error(req, 403, "Administrator access required");
        return 0;
    }
    return 1;
}

int db_fail(Req *req)
{
    log_line(req->cfg.log_dir, "error.log", "%s %s db error: %s",
             req->method, req->path, req->db.err);
    send_error(req, 500, "Database error, please try again");
    return 1;
}

void audit(Req *req, const char *fmt, ...)
{
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    log_line(req->cfg.log_dir, "audit.log", "ip=%s user=%s(%lld) %s",
             req->remote_ip, req->logged_in ? req->user.email : "-",
             req->logged_in ? req->user.id : 0LL, msg);
}

long long parse_money(const char *s)
{
    if (!s || !*s)
        return -1;
    long long whole = 0, frac = 0;
    int fdigits = 0;
    const char *p = s;
    if (*p < '0' || *p > '9')
        return -1;
    while (*p >= '0' && *p <= '9') {
        whole = whole * 10 + (*p++ - '0');
        if (whole > 10000000)   /* ₹1 crore cap per item */
            return -1;
    }
    if (*p == '.') {
        p++;
        while (*p >= '0' && *p <= '9' && fdigits < 2) {
            frac = frac * 10 + (*p++ - '0');
            fdigits++;
        }
        if (fdigits == 1)
            frac *= 10;
    }
    if (*p != '\0')
        return -1;
    return whole * 100 + frac;
}

int heavy_begin(Req *req)
{
    heavy_acquire(&req->cfg);
    return 1;
}

/* Shared-memory bookkeeping around every request: in-flight count (and its peak),
 * status classes, timing, and a ring buffer of the most recent requests. */
static void stats_begin(void)
{
    STATS_UPDATE({
        s->in_flight++;
        if (s->in_flight > s->peak_in_flight) s->peak_in_flight = s->in_flight;
    });
}

static void stats_end(Req *req, long long started)
{
    int ms = (int)(now_ms() - started);
    STATS_UPDATE({
        if (s->in_flight > 0) s->in_flight--;
        s->requests++;
        s->total_ms += ms;
        if (req->status < 400) s->status_2xx++;
        else if (req->status < 500) s->status_4xx++;
        else s->status_5xx++;
        RecentRequest *r = &s->recent[s->recent_next];
        s->recent_next = (s->recent_next + 1) % STATS_RECENT;
        r->at_ms = now_ms();
        r->pid = (int)getpid();
        r->status = req->status;
        r->ms = ms;
        snprintf(r->method, sizeof r->method, "%s", req->method);
        snprintf(r->path, sizeof r->path, "%s", req->path);
    });
}

int start_session(Req *req, long long user_id)
{
    char token[65], hash[65];
    if (random_hex(token, 32) != 0)
        return -1;
    sha256_hex(token, hash);
    db_exec(&req->db, "DELETE FROM sessions WHERE user_id=? AND expires_at < NOW()", "l", user_id);
    if (db_exec(&req->db,
            "INSERT INTO sessions (token_hash, user_id, expires_at, ip) "
            "VALUES (?, ?, NOW() + INTERVAL ? HOUR, ?)",
            "slds", hash, user_id, req->cfg.session_hours, req->remote_ip) < 0)
        return -1;
    add_header(req, "Set-Cookie: rs_session=%s; Path=/; Max-Age=%d; HttpOnly; SameSite=Strict%s",
               token, req->cfg.session_hours * 3600, req->cfg.cookie_secure ? "; Secure" : "");
    return 0;
}

static void load_session(Req *req)
{
    if (strlen(req->session_token) != 64)
        return;
    char hash[65];
    sha256_hex(req->session_token, hash);
    MYSQL_RES *res = db_query(&req->db,
        "SELECT u.id, u.role, u.name, u.email FROM sessions s "
        "JOIN users u ON u.id = s.user_id "
        "WHERE s.token_hash=? AND s.expires_at > NOW() AND u.active=1", "s", hash);
    if (!res)
        return;
    MYSQL_ROW row = mysql_fetch_row(res);
    if (row) {
        req->logged_in = 1;
        req->user.id = atoll(row[0]);
        snprintf(req->user.role, sizeof req->user.role, "%s", row[1]);
        snprintf(req->user.name, sizeof req->user.name, "%s", row[2]);
        snprintf(req->user.email, sizeof req->user.email, "%s", row[3]);
        snprintf(req->user.token_hash, sizeof req->user.token_hash, "%s", hash);
    }
    mysql_free_result(res);
}

int main(void)
{
    static Req req;   /* static: large struct, keep it off the stack */
    int perr = cgi_parse(&req);

    if (config_load(&req.cfg) != 0) {
        send_error(&req, 500, "Server configuration file is unreadable");
        return 0;
    }
    log_set_max_bytes((long long)req.cfg.log_max_kb * 1024);
    long long started = now_ms();
    stats_begin();
    if (perr) {
        send_error(&req, perr, perr == 413 ? "Request too large" : "Unsupported request body");
        stats_end(&req, started);
        return 0;
    }

    /* Anti-CSRF: browsers cannot add custom headers to cross-site form posts. */
    if (strcmp(req.method, "GET") != 0) {
        const char *xrw = getenv("HTTP_X_REQUESTED_WITH");
        if (!xrw || strcmp(xrw, "RetailStore") != 0) {
            send_error(&req, 403, "Missing X-Requested-With header");
            stats_end(&req, started);
            return 0;
        }
    }

    if (db_connect(&req.db, &req.cfg) != 0) {
        log_line(req.cfg.log_dir, "error.log", "cannot connect to MySQL: %s", req.db.err);
        send_error(&req, 503, "Store is temporarily unavailable (database offline)");
        stats_end(&req, started);
        return 0;
    }
    load_session(&req);

    if (!(handle_auth(&req) || handle_products(&req) ||
          handle_orders(&req) || handle_admin(&req)))
        send_error(&req, 404, "No such API endpoint");

    heavy_release();   /* no-op unless a handler still holds a slot */
    db_close(&req.db);
    stats_end(&req, started);
    return 0;
}
