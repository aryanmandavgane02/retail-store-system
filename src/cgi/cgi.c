#include "cgi.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* In-place application/x-www-form-urlencoded decoding. */
static void url_decode(char *s)
{
    char *o = s;
    for (char *p = s; *p; p++) {
        if (*p == '+') {
            *o++ = ' ';
        } else if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
            *o++ = (char)(hexval(p[1]) * 16 + hexval(p[2]));
            p += 2;
        } else {
            *o++ = *p;
        }
    }
    *o = '\0';
}

static void parse_pairs(Req *req, char *s)
{
    char *save = NULL;
    for (char *tok = strtok_r(s, "&", &save); tok; tok = strtok_r(NULL, "&", &save)) {
        if (req->nparams >= MAX_PARAMS)
            return;
        char *eq = strchr(tok, '=');
        char *v = "";
        if (eq) {
            *eq = '\0';
            v = eq + 1;
        }
        url_decode(tok);
        url_decode(v);
        /* Reject embedded NULs / control chars other than newline & tab in values. */
        for (char *c = v; *c; c++)
            if ((unsigned char)*c < 0x20 && *c != '\n' && *c != '\t' && *c != '\r')
                *c = ' ';
        req->params[req->nparams].key = tok;
        req->params[req->nparams].val = v;
        req->nparams++;
    }
}

static void parse_cookie(Req *req)
{
    const char *c = getenv("HTTP_COOKIE");
    if (!c)
        return;
    const char *p = strstr(c, "rs_session=");
    while (p && p != c && p[-1] != ' ' && p[-1] != ';')
        p = strstr(p + 1, "rs_session=");
    if (!p)
        return;
    p += strlen("rs_session=");
    size_t n = 0;
    while (p[n] && isxdigit((unsigned char)p[n]) && n < sizeof req->session_token - 1)
        n++;
    memcpy(req->session_token, p, n);
    req->session_token[n] = '\0';
}

int cgi_parse(Req *req)
{
    memset(req, 0, sizeof *req);
    req->method = getenv("REQUEST_METHOD");
    req->path = getenv("PATH_INFO");
    req->remote_ip = getenv("REMOTE_ADDR");
    if (!req->method) req->method = "GET";
    if (!req->path || !*req->path) req->path = "/";
    if (!req->remote_ip) req->remote_ip = "-";

    const char *qs = getenv("QUERY_STRING");
    if (qs && *qs) {
        char *copy = strdup(qs);
        if (copy)
            parse_pairs(req, copy);
    }

    const char *cl = getenv("CONTENT_LENGTH");
    long len = cl ? atol(cl) : 0;
    if (len > MAX_BODY)
        return 413;
    if (len > 0) {
        const char *ct = getenv("CONTENT_TYPE");
        if (!ct || strncmp(ct, "application/x-www-form-urlencoded", 33) != 0)
            return 415;
        char *body = malloc((size_t)len + 1);
        if (!body)
            return 500;
        size_t got = 0;
        while (got < (size_t)len) {
            ssize_t r = read(STDIN_FILENO, body + got, (size_t)len - got);
            if (r <= 0)
                break;
            got += (size_t)r;
        }
        body[got] = '\0';
        parse_pairs(req, body);
    }
    parse_cookie(req);
    return 0;
}

const char *param(Req *req, const char *key)
{
    /* Last occurrence wins, so body params override the query string. */
    for (int i = req->nparams - 1; i >= 0; i--)
        if (strcmp(req->params[i].key, key) == 0)
            return req->params[i].val;
    return NULL;
}

const char *param_s(Req *req, const char *key)
{
    char *v = (char *)param(req, key);
    if (!v)
        return "";
    while (isspace((unsigned char)*v))
        v++;
    char *e = v + strlen(v);
    while (e > v && isspace((unsigned char)e[-1]))
        *--e = '\0';
    return v;
}

long long param_int(Req *req, const char *key, long long def)
{
    const char *v = param(req, key);
    if (!v || !*v)
        return def;
    char *end;
    long long n = strtoll(v, &end, 10);
    return *end == '\0' ? n : def;
}

int route(Req *req, const char *method, const char *pattern)
{
    if (strcmp(req->method, method) != 0)
        return 0;
    const char *p = req->path, *q = pattern;
    long long id = 0;
    while (*q) {
        if (*q == ':') {
            /* Capture a positive integer segment. */
            if (!isdigit((unsigned char)*p))
                return 0;
            id = 0;
            while (isdigit((unsigned char)*p)) {
                id = id * 10 + (*p - '0');
                if (id > 4000000000LL)
                    return 0;
                p++;
            }
            while (*q && *q != '/')
                q++;
            continue;
        }
        if (*p != *q)
            return 0;
        p++;
        q++;
    }
    /* Allow one optional trailing slash. */
    if (*p == '/' && p[1] == '\0')
        p++;
    if (*p != '\0')
        return 0;
    req->id = id;
    return 1;
}

void add_header(Req *req, const char *fmt, ...)
{
    size_t used = strlen(req->extra_headers);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(req->extra_headers + used, sizeof req->extra_headers - used, fmt, ap);
    va_end(ap);
    used = strlen(req->extra_headers);
    snprintf(req->extra_headers + used, sizeof req->extra_headers - used, "\r\n");
}

static const char *reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 402: return "Payment Required";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 415: return "Unsupported Media Type";
    case 423: return "Locked";
    case 429: return "Too Many Requests";
    default:  return status >= 500 ? "Internal Server Error" : "Error";
    }
}

void send_raw(Req *req, int status, const char *content_type, const char *body, size_t len)
{
    req->status = status;
    printf("Status: %d %s\r\n", status, reason(status));
    printf("Content-Type: %s\r\n", content_type);
    printf("Cache-Control: no-store\r\n");
    printf("X-Content-Type-Options: nosniff\r\n");
    fputs(req->extra_headers, stdout);
    printf("\r\n");
    fwrite(body, 1, len, stdout);
    fflush(stdout);
}

void send_json(Req *req, int status, JW *w)
{
    if (w && w->b.len)
        send_raw(req, status, "application/json; charset=utf-8", w->b.s, w->b.len);
    else
        send_raw(req, status, "application/json; charset=utf-8", "{}", 2);
}

void send_error(Req *req, int status, const char *msg)
{
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "error", msg);
    jw_end_obj(&w);
    send_json(req, status, &w);
    jw_free(&w);
}

void send_ok(Req *req, const char *msg)
{
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_kbool(&w, "ok", 1);
    jw_kstr(&w, "message", msg);
    jw_end_obj(&w);
    send_json(req, 200, &w);
    jw_free(&w);
}
