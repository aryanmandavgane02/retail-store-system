/* json.h - minimal streaming JSON writer (no parsing needed: requests are form-encoded). */
#ifndef RS_JSON_H
#define RS_JSON_H

#include <mysql.h>
#include "buf.h"

#define JW_MAX_DEPTH 32

typedef struct {
    Buf  b;
    int  depth;
    int  after_key;
    int  count[JW_MAX_DEPTH];
} JW;

void jw_init(JW *w);
void jw_free(JW *w);

void jw_obj(JW *w);
void jw_end_obj(JW *w);
void jw_arr(JW *w);
void jw_end_arr(JW *w);
void jw_key(JW *w, const char *k);

void jw_str(JW *w, const char *s);          /* NULL writes null */
void jw_int(JW *w, long long v);
void jw_bool(JW *w, int v);
void jw_null(JW *w);

/* Convenience: key + value in one call. */
void jw_kstr(JW *w, const char *k, const char *s);
void jw_kint(JW *w, const char *k, long long v);
void jw_kbool(JW *w, const char *k, int v);

/* Writes the current row of res as an object, using column names as keys.
 * Numeric columns become JSON numbers, NULL becomes null. */
void jw_row(JW *w, MYSQL_RES *res, MYSQL_ROW row);

/* Writes every remaining row of res as an array of objects. */
void jw_rows(JW *w, MYSQL_RES *res);

/* Escapes s into b as a quoted JSON string. */
void json_escape(Buf *b, const char *s);

#endif
