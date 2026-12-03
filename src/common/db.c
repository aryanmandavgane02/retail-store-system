#include "db.h"
#include "buf.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int db_connect(DB *db, const Config *cfg)
{
    db->err[0] = '\0';
    db->conn = mysql_init(NULL);
    if (!db->conn) {
        snprintf(db->err, sizeof db->err, "mysql_init failed");
        return -1;
    }
    unsigned int timeout = 5;
    mysql_options(db->conn, MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
    mysql_options(db->conn, MYSQL_SET_CHARSET_NAME, "utf8mb4");

    const char *sock = cfg->db_socket[0] ? cfg->db_socket : NULL;
    if (!mysql_real_connect(db->conn, cfg->db_host, cfg->db_user, cfg->db_pass,
                            cfg->db_name, (unsigned)cfg->db_port, sock, 0)) {
        snprintf(db->err, sizeof db->err, "%s", mysql_error(db->conn));
        mysql_close(db->conn);
        db->conn = NULL;
        return -1;
    }
    /* Store times consistently and keep strict mode on (rejects bad data instead of truncating). */
    mysql_query(db->conn, "SET SESSION sql_mode='STRICT_TRANS_TABLES,NO_ZERO_DATE,ERROR_FOR_DIVISION_BY_ZERO'");
    return 0;
}

void db_close(DB *db)
{
    if (db->conn)
        mysql_close(db->conn);
    db->conn = NULL;
}

/* Expands '?' placeholders into sb. Returns 0 on success. */
static int build(DB *db, Buf *sb, const char *sql, const char *types, va_list ap)
{
    const char *t = types ? types : "";
    for (const char *p = sql; *p; p++) {
        if (*p != '?') {
            buf_putc(sb, *p);
            continue;
        }
        char ty = *t ? *t++ : '\0';
        switch (ty) {
        case 's': {
            const char *v = va_arg(ap, const char *);
            if (!v) {
                buf_puts(sb, "NULL");
                break;
            }
            size_t n = strlen(v);
            char *esc = malloc(n * 2 + 1);
            if (!esc)
                return -1;
            unsigned long r = mysql_real_escape_string(db->conn, esc, v, (unsigned long)n);
            if (r == (unsigned long)-1) {
                free(esc);
                snprintf(db->err, sizeof db->err, "escape failed");
                return -1;
            }
            buf_putc(sb, '\'');
            buf_putn(sb, esc, r);
            buf_putc(sb, '\'');
            free(esc);
            break;
        }
        case 'd':
            buf_printf(sb, "%d", va_arg(ap, int));
            break;
        case 'l':
            buf_printf(sb, "%lld", va_arg(ap, long long));
            break;
        default:
            snprintf(db->err, sizeof db->err, "placeholder/type mismatch in: %.120s", sql);
            return -1;
        }
    }
    if (*t) {
        snprintf(db->err, sizeof db->err, "too many types for: %.120s", sql);
        return -1;
    }
    return 0;
}

static int run(DB *db, const char *sql, const char *types, va_list ap)
{
    Buf sb;
    buf_init(&sb);
    int rc = build(db, &sb, sql, types, ap);
    if (rc == 0 && mysql_real_query(db->conn, sb.s, (unsigned long)sb.len) != 0) {
        snprintf(db->err, sizeof db->err, "%s", mysql_error(db->conn));
        rc = -1;
    }
    buf_free(&sb);
    return rc;
}

long long db_exec(DB *db, const char *sql, const char *types, ...)
{
    va_list ap;
    va_start(ap, types);
    int rc = run(db, sql, types, ap);
    va_end(ap);
    if (rc != 0)
        return -1;
    return (long long)mysql_affected_rows(db->conn);
}

MYSQL_RES *db_query(DB *db, const char *sql, const char *types, ...)
{
    va_list ap;
    va_start(ap, types);
    int rc = run(db, sql, types, ap);
    va_end(ap);
    if (rc != 0)
        return NULL;
    MYSQL_RES *res = mysql_store_result(db->conn);
    if (!res)
        snprintf(db->err, sizeof db->err, "%s", mysql_error(db->conn));
    return res;
}

long long db_scalar(DB *db, long long def, const char *sql, const char *types, ...)
{
    va_list ap;
    va_start(ap, types);
    int rc = run(db, sql, types, ap);
    va_end(ap);
    if (rc != 0)
        return def;
    MYSQL_RES *res = mysql_store_result(db->conn);
    if (!res)
        return def;
    MYSQL_ROW row = mysql_fetch_row(res);
    long long v = (row && row[0]) ? atoll(row[0]) : def;
    mysql_free_result(res);
    return v;
}

long long db_last_id(DB *db) { return (long long)mysql_insert_id(db->conn); }

int db_begin(DB *db)
{
    return mysql_query(db->conn, "START TRANSACTION") == 0 ? 0 : -1;
}

int db_commit(DB *db)
{
    if (mysql_query(db->conn, "COMMIT") != 0) {
        snprintf(db->err, sizeof db->err, "%s", mysql_error(db->conn));
        return -1;
    }
    return 0;
}

void db_rollback(DB *db) { mysql_query(db->conn, "ROLLBACK"); }
