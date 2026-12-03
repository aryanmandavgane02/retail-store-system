#include "json.h"

#include <stdio.h>
#include <string.h>

void jw_init(JW *w)
{
    memset(w, 0, sizeof *w);
    buf_init(&w->b);
}

void jw_free(JW *w) { buf_free(&w->b); }

/* Emits a comma between siblings (but not right after a key). */
static void pre_value(JW *w)
{
    if (w->after_key) {
        w->after_key = 0;
        return;
    }
    if (w->count[w->depth]++ > 0)
        buf_putc(&w->b, ',');
}

static void open_container(JW *w, char c)
{
    pre_value(w);
    buf_putc(&w->b, c);
    if (w->depth < JW_MAX_DEPTH - 1)
        w->depth++;
    w->count[w->depth] = 0;
}

static void close_container(JW *w, char c)
{
    buf_putc(&w->b, c);
    if (w->depth > 0)
        w->depth--;
}

void jw_obj(JW *w) { open_container(w, '{'); }
void jw_end_obj(JW *w) { close_container(w, '}'); }
void jw_arr(JW *w) { open_container(w, '['); }
void jw_end_arr(JW *w) { close_container(w, ']'); }

void json_escape(Buf *b, const char *s)
{
    buf_putc(b, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"':  buf_puts(b, "\\\""); break;
        case '\\': buf_puts(b, "\\\\"); break;
        case '\n': buf_puts(b, "\\n"); break;
        case '\r': buf_puts(b, "\\r"); break;
        case '\t': buf_puts(b, "\\t"); break;
        case '<':  buf_puts(b, "\\u003c"); break;   /* safe to embed in HTML */
        case '>':  buf_puts(b, "\\u003e"); break;
        case '&':  buf_puts(b, "\\u0026"); break;
        default:
            if (*p < 0x20)
                buf_printf(b, "\\u%04x", *p);
            else
                buf_putc(b, (char)*p);
        }
    }
    buf_putc(b, '"');
}

void jw_key(JW *w, const char *k)
{
    pre_value(w);
    json_escape(&w->b, k);
    buf_putc(&w->b, ':');
    w->after_key = 1;
}

void jw_str(JW *w, const char *s)
{
    pre_value(w);
    if (s)
        json_escape(&w->b, s);
    else
        buf_puts(&w->b, "null");
}

void jw_int(JW *w, long long v)
{
    pre_value(w);
    buf_printf(&w->b, "%lld", v);
}

void jw_bool(JW *w, int v)
{
    pre_value(w);
    buf_puts(&w->b, v ? "true" : "false");
}

void jw_null(JW *w)
{
    pre_value(w);
    buf_puts(&w->b, "null");
}

void jw_kstr(JW *w, const char *k, const char *s) { jw_key(w, k); jw_str(w, s); }
void jw_kint(JW *w, const char *k, long long v) { jw_key(w, k); jw_int(w, v); }
void jw_kbool(JW *w, const char *k, int v) { jw_key(w, k); jw_bool(w, v); }

static int is_numeric(enum enum_field_types t)
{
    switch (t) {
    case MYSQL_TYPE_TINY: case MYSQL_TYPE_SHORT: case MYSQL_TYPE_LONG:
    case MYSQL_TYPE_INT24: case MYSQL_TYPE_LONGLONG: case MYSQL_TYPE_DECIMAL:
    case MYSQL_TYPE_NEWDECIMAL: case MYSQL_TYPE_FLOAT: case MYSQL_TYPE_DOUBLE:
        return 1;
    default:
        return 0;
    }
}

void jw_row(JW *w, MYSQL_RES *res, MYSQL_ROW row)
{
    unsigned n = mysql_num_fields(res);
    MYSQL_FIELD *f = mysql_fetch_fields(res);
    jw_obj(w);
    for (unsigned i = 0; i < n; i++) {
        jw_key(w, f[i].name);
        if (!row[i]) {
            jw_null(w);
        } else if (is_numeric(f[i].type)) {
            pre_value(w);
            buf_puts(&w->b, row[i]);
        } else {
            jw_str(w, row[i]);
        }
    }
    jw_end_obj(w);
}

void jw_rows(JW *w, MYSQL_RES *res)
{
    jw_arr(w);
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(res)))
        jw_row(w, res, row);
    jw_end_arr(w);
}
