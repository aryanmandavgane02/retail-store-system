/* buf.h - growable byte buffer used for building SQL, JSON and CSV. */
#ifndef RS_BUF_H
#define RS_BUF_H

#include <stddef.h>
#include <stdarg.h>

typedef struct {
    char  *s;      /* always NUL-terminated once anything is appended */
    size_t len;
    size_t cap;
} Buf;

void buf_init(Buf *b);
void buf_free(Buf *b);
void buf_reset(Buf *b);
void buf_putn(Buf *b, const char *s, size_t n);
void buf_puts(Buf *b, const char *s);
void buf_putc(Buf *b, char c);
void buf_printf(Buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void buf_vprintf(Buf *b, const char *fmt, va_list ap);
const char *buf_str(Buf *b);   /* never NULL */

#endif
