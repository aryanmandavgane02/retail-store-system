#include "buf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void buf_grow(Buf *b, size_t extra)
{
    size_t need = b->len + extra + 1;
    if (need <= b->cap)
        return;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < need)
        cap *= 2;
    char *p = realloc(b->s, cap);
    if (!p) {
        /* Out of memory in a short-lived CGI process: nothing sensible to recover. */
        fputs("Status: 500 Internal Server Error\r\n\r\n", stdout);
        abort();
    }
    b->s = p;
    b->cap = cap;
}

void buf_init(Buf *b) { b->s = NULL; b->len = 0; b->cap = 0; }

void buf_free(Buf *b)
{
    free(b->s);
    buf_init(b);
}

void buf_reset(Buf *b)
{
    b->len = 0;
    if (b->s)
        b->s[0] = '\0';
}

void buf_putn(Buf *b, const char *s, size_t n)
{
    buf_grow(b, n);
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = '\0';
}

void buf_puts(Buf *b, const char *s) { buf_putn(b, s, strlen(s)); }

void buf_putc(Buf *b, char c) { buf_putn(b, &c, 1); }

void buf_vprintf(Buf *b, const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    if (n < 0)
        return;
    buf_grow(b, (size_t)n);
    vsnprintf(b->s + b->len, (size_t)n + 1, fmt, ap);
    b->len += (size_t)n;
}

void buf_printf(Buf *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    buf_vprintf(b, fmt, ap);
    va_end(ap);
}

const char *buf_str(Buf *b) { return b->s ? b->s : ""; }
