#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy(char *dst, size_t n, const char *src)
{
    snprintf(dst, n, "%s", src);
}

static void set_key(Config *c, const char *k, const char *v)
{
#define S(name, field) if (strcmp(k, name) == 0) { copy(c->field, sizeof c->field, v); return; }
#define I(name, field) if (strcmp(k, name) == 0) { c->field = atoi(v); return; }
    S("DB_HOST", db_host)
    I("DB_PORT", db_port)
    S("DB_USER", db_user)
    S("DB_PASS", db_pass)
    S("DB_NAME", db_name)
    S("DB_SOCKET", db_socket)
    S("LOG_DIR", log_dir)
    S("REPORT_DIR", report_dir)
    S("RUN_DIR", run_dir)
    I("SESSION_HOURS", session_hours)
    I("PAYMENT_TIMEOUT_MIN", payment_timeout_min)
    I("DAEMON_INTERVAL_SEC", daemon_interval_sec)
    I("COOKIE_SECURE", cookie_secure)
    I("WORKERS", workers)
    I("HEAVY_SLOTS", heavy_slots)
    I("REPORT_KEEP_DAYS", report_keep_days)
    I("LOG_MAX_KB", log_max_kb)
#undef S
#undef I
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        *--e = '\0';
    return s;
}

static const char *KEYS[] = {
    "DB_HOST", "DB_PORT", "DB_USER", "DB_PASS", "DB_NAME", "DB_SOCKET",
    "LOG_DIR", "REPORT_DIR", "RUN_DIR", "SESSION_HOURS",
    "PAYMENT_TIMEOUT_MIN", "DAEMON_INTERVAL_SEC", "COOKIE_SECURE",
    "WORKERS", "HEAVY_SLOTS", "REPORT_KEEP_DAYS", "LOG_MAX_KB", NULL
};

int config_load(Config *c)
{
    memset(c, 0, sizeof *c);
    copy(c->db_host, sizeof c->db_host, "localhost");
    c->db_port = 3306;
    copy(c->db_user, sizeof c->db_user, "retailstore");
    copy(c->db_name, sizeof c->db_name, "retailstore");
    copy(c->log_dir, sizeof c->log_dir, "/var/log/retailstore");
    copy(c->report_dir, sizeof c->report_dir, "/var/lib/retailstore/reports");
    copy(c->run_dir, sizeof c->run_dir, "/var/lib/retailstore");
    c->session_hours = 8;
    c->payment_timeout_min = 30;
    c->daemon_interval_sec = 60;
    c->workers = 3;
    c->heavy_slots = 4;
    c->report_keep_days = 30;
    c->log_max_kb = 1024;

    const char *path = getenv("RS_CONFIG");
    if (!path || !*path)
        path = RS_DEFAULT_CONFIG;

    int rc = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            char *p = trim(line);
            if (*p == '\0' || *p == '#')
                continue;
            char *eq = strchr(p, '=');
            if (!eq)
                continue;
            *eq = '\0';
            char *v = trim(eq + 1);
            size_t vl = strlen(v);
            if (vl >= 2 && (v[0] == '"' || v[0] == '\'') && v[vl - 1] == v[0]) {
                v[vl - 1] = '\0';
                v++;
            }
            set_key(c, trim(p), v);
        }
        fclose(f);
    } else if (errno != ENOENT) {
        rc = -1;   /* exists but unreadable (usually a permissions problem) */
    }

    for (int i = 0; KEYS[i]; i++) {
        char env[64];
        snprintf(env, sizeof env, "RS_%s", KEYS[i]);
        const char *v = getenv(env);
        if (v)
            set_key(c, KEYS[i], v);
    }
    if (c->session_hours <= 0) c->session_hours = 8;
    if (c->payment_timeout_min <= 0) c->payment_timeout_min = 30;
    if (c->daemon_interval_sec <= 0) c->daemon_interval_sec = 60;
    if (c->workers < 1 || c->workers > 16) c->workers = 3;
    if (c->heavy_slots < 1 || c->heavy_slots > 64) c->heavy_slots = 4;
    if (c->report_keep_days < 1) c->report_keep_days = 30;
    if (c->log_max_kb < 16) c->log_max_kb = 1024;
    return rc;
}
