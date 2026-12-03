/* Registration, login/logout and the customer's own account. */
#include "handlers.h"
#include "../common/ipc.h"
#include "../common/security.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FAILED_LOGINS 5
#define LOCKOUT_MINUTES   15

static int email_valid(const char *e)
{
    size_t n = strlen(e);
    const char *at = strchr(e, '@');
    if (n < 5 || n > 190 || !at || at == e || strchr(at + 1, '@'))
        return 0;
    const char *dot = strrchr(at, '.');
    if (!dot || dot == at + 1 || !dot[1])
        return 0;
    for (const char *p = e; *p; p++)
        if (isspace((unsigned char)*p) || *p == '<' || *p == '>' || *p == '"')
            return 0;
    return 1;
}

static void lower(char *s)
{
    for (; *s; s++)
        *s = (char)tolower((unsigned char)*s);
}

static void write_user(Req *req, long long id)
{
    MYSQL_RES *res = db_query(&req->db,
        "SELECT id, role, name, email, phone, address, created_at, last_login_at "
        "FROM users WHERE id=?", "l", id);
    if (!res) {
        db_fail(req);
        return;
    }
    MYSQL_ROW row = mysql_fetch_row(res);
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "user");
    if (row)
        jw_row(&w, res, row);
    else
        jw_null(&w);
    jw_end_obj(&w);
    send_json(req, 200, &w);
    jw_free(&w);
    mysql_free_result(res);
}

static int do_register(Req *req)
{
    const char *name = param_s(req, "name");
    char email[200];
    snprintf(email, sizeof email, "%s", param_s(req, "email"));
    lower(email);
    const char *pw = param_s(req, "password");
    const char *phone = param_s(req, "phone");
    const char *address = param_s(req, "address");

    if (strlen(name) < 2 || strlen(name) > 100)
        return send_error(req, 400, "Name must be 2 to 100 characters"), 1;
    if (!email_valid(email))
        return send_error(req, 400, "Enter a valid email address"), 1;
    if (!password_acceptable(pw))
        return send_error(req, 400, "Password needs 8+ characters with a letter and a digit"), 1;
    if (strlen(phone) > 30 || strlen(address) > 500)
        return send_error(req, 400, "Phone or address too long"), 1;

    char hash[RS_HASH_MAX];
    if (!heavy_begin(req))
        return 1;
    int hrc = password_hash(pw, hash);
    heavy_release();
    if (hrc != 0)
        return send_error(req, 500, "Could not secure password"), 1;

    if (db_exec(&req->db,
            "INSERT INTO users (role, name, email, password_hash, phone, address) "
            "VALUES ('customer', ?, ?, ?, ?, ?)",
            "sssss", name, email, hash, *phone ? phone : NULL, *address ? address : NULL) < 0) {
        if (mysql_errno(req->db.conn) == 1062)
            return send_error(req, 409, "An account with this email already exists"), 1;
        return db_fail(req);
    }
    long long id = db_last_id(&req->db);
    if (start_session(req, id) != 0)
        return db_fail(req);
    snprintf(req->user.email, sizeof req->user.email, "%.190s", email);
    req->user.id = id;
    req->logged_in = 1;
    audit(req, "REGISTER customer id=%lld", id);
    write_user(req, id);
    return 1;
}

static int do_login(Req *req)
{
    char email[200];
    snprintf(email, sizeof email, "%s", param_s(req, "email"));
    lower(email);
    const char *pw = param_s(req, "password");

    MYSQL_RES *res = db_query(&req->db,
        "SELECT id, password_hash, active, (locked_until IS NOT NULL AND locked_until > NOW()) "
        "FROM users WHERE email=?", "s", email);
    if (!res)
        return db_fail(req);
    MYSQL_ROW row = mysql_fetch_row(res);
    if (!row) {
        mysql_free_result(res);
        if (!heavy_begin(req))
            return 1;
        /* Burn the same CPU time as a real check so response timing doesn't reveal valid emails. */
        password_verify(pw, "pbkdf2_sha256$120000$00000000000000000000000000000000$"
                            "0000000000000000000000000000000000000000000000000000000000000000");
        heavy_release();
        STATS_UPDATE(s->logins_failed++);
        audit(req, "LOGIN_FAIL unknown email=%s", email);
        return send_error(req, 401, "Invalid email or password"), 1;
    }
    long long id = atoll(row[0]);
    char stored[RS_HASH_MAX];
    snprintf(stored, sizeof stored, "%s", row[1]);
    int active = atoi(row[2]);
    int locked = atoi(row[3]);
    mysql_free_result(res);

    if (locked) {
        audit(req, "LOGIN_LOCKED id=%lld", id);
        return send_error(req, 423, "Too many failed attempts. Try again in 15 minutes."), 1;
    }
    if (!heavy_begin(req))
        return 1;
    int good = password_verify(pw, stored);
    heavy_release();
    if (!good) {
        STATS_UPDATE(s->logins_failed++);
        db_exec(&req->db,
            "UPDATE users SET failed_logins = failed_logins + 1, "
            "locked_until = IF(failed_logins >= ?, NOW() + INTERVAL ? MINUTE, NULL), "
            "failed_logins = IF(failed_logins >= ?, 0, failed_logins) WHERE id=?",
            "dddl", MAX_FAILED_LOGINS, LOCKOUT_MINUTES, MAX_FAILED_LOGINS, id);
        audit(req, "LOGIN_FAIL id=%lld", id);
        if (db_scalar(&req->db, 0, "SELECT locked_until IS NOT NULL FROM users WHERE id=?", "l", id) == 1)
            ipc_event_send(&req->cfg, EV_ACCOUNT_LOCKED, id, "5 failed logins");
        return send_error(req, 401, "Invalid email or password"), 1;
    }
    if (!active) {
        audit(req, "LOGIN_DISABLED id=%lld", id);
        return send_error(req, 403, "This account has been disabled. Contact the store."), 1;
    }
    db_exec(&req->db, "UPDATE users SET failed_logins=0, locked_until=NULL, last_login_at=NOW() "
                      "WHERE id=?", "l", id);
    if (start_session(req, id) != 0)
        return db_fail(req);
    snprintf(req->user.email, sizeof req->user.email, "%.190s", email);
    req->user.id = id;
    req->logged_in = 1;
    STATS_UPDATE(s->logins_ok++);
    audit(req, "LOGIN_OK id=%lld", id);
    write_user(req, id);
    return 1;
}

static int do_logout(Req *req)
{
    if (req->logged_in) {
        db_exec(&req->db, "DELETE FROM sessions WHERE token_hash=?", "s", req->user.token_hash);
        audit(req, "LOGOUT");
    }
    add_header(req, "Set-Cookie: rs_session=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    send_ok(req, "Logged out");
    return 1;
}

static int do_update_account(Req *req)
{
    if (!require_login(req))
        return 1;
    const char *name = param_s(req, "name");
    const char *phone = param_s(req, "phone");
    const char *address = param_s(req, "address");
    if (strlen(name) < 2 || strlen(name) > 100)
        return send_error(req, 400, "Name must be 2 to 100 characters"), 1;
    if (strlen(phone) > 30 || strlen(address) > 500)
        return send_error(req, 400, "Phone or address too long"), 1;
    if (db_exec(&req->db, "UPDATE users SET name=?, phone=?, address=? WHERE id=?", "sssl",
                name, *phone ? phone : NULL, *address ? address : NULL, req->user.id) < 0)
        return db_fail(req);
    audit(req, "ACCOUNT_UPDATE");
    write_user(req, req->user.id);
    return 1;
}

static int do_change_password(Req *req)
{
    if (!require_login(req))
        return 1;
    const char *cur = param_s(req, "current_password");
    const char *nw = param_s(req, "new_password");
    if (!heavy_begin(req))   /* two PBKDF2 runs below; main() releases the slot */
        return 1;
    MYSQL_RES *res = db_query(&req->db, "SELECT password_hash FROM users WHERE id=?", "l", req->user.id);
    if (!res)
        return db_fail(req);
    MYSQL_ROW row = mysql_fetch_row(res);
    int ok = row && password_verify(cur, row[0]);
    mysql_free_result(res);
    if (!ok)
        return send_error(req, 400, "Current password is incorrect"), 1;
    if (!password_acceptable(nw))
        return send_error(req, 400, "Password needs 8+ characters with a letter and a digit"), 1;
    char hash[RS_HASH_MAX];
    if (password_hash(nw, hash) != 0)
        return send_error(req, 500, "Could not secure password"), 1;
    if (db_exec(&req->db, "UPDATE users SET password_hash=? WHERE id=?", "sl", hash, req->user.id) < 0)
        return db_fail(req);
    /* Sign out every other device. */
    db_exec(&req->db, "DELETE FROM sessions WHERE user_id=? AND token_hash<>?", "ls",
            req->user.id, req->user.token_hash);
    audit(req, "PASSWORD_CHANGE");
    send_ok(req, "Password changed");
    return 1;
}

int handle_auth(Req *req)
{
    if (route(req, "POST", "/auth/register")) return do_register(req);
    if (route(req, "POST", "/auth/login"))    return do_login(req);
    if (route(req, "POST", "/auth/logout"))   return do_logout(req);
    if (route(req, "GET", "/auth/me")) {
        if (req->logged_in) {
            write_user(req, req->user.id);
        } else {
            JW w;
            jw_init(&w);
            jw_obj(&w);
            jw_key(&w, "user");
            jw_null(&w);
            jw_end_obj(&w);
            send_json(req, 200, &w);
            jw_free(&w);
        }
        return 1;
    }
    if (route(req, "PUT", "/account"))          return do_update_account(req);
    if (route(req, "PUT", "/account/password")) return do_change_password(req);
    return 0;
}
