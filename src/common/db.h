/* db.h - thin wrapper around the MySQL C API (libmysqlclient).
 *
 * Queries are written with '?' placeholders and a type string, e.g.
 *
 *     db_exec(db, "UPDATE products SET stock=? WHERE id=?", "dl", qty, id);
 *
 * Type letters:  s = const char* (escaped and quoted; NULL becomes SQL NULL)
 *                d = int
 *                l = long long
 *
 * Every string goes through mysql_real_escape_string() on a utf8mb4
 * connection, so user input can never change the shape of a query.
 */
#ifndef RS_DB_H
#define RS_DB_H

#include <mysql.h>
#include "config.h"

typedef struct {
    MYSQL *conn;
    char   err[256];
} DB;

int  db_connect(DB *db, const Config *cfg);
void db_close(DB *db);

/* Runs a statement that returns no rows. Returns affected rows, or -1. */
long long db_exec(DB *db, const char *sql, const char *types, ...);

/* Runs a SELECT. Returns a result set the caller must mysql_free_result(), or NULL. */
MYSQL_RES *db_query(DB *db, const char *sql, const char *types, ...);

/* SELECT that returns a single integer (first column of first row). def if no row. */
long long db_scalar(DB *db, long long def, const char *sql, const char *types, ...);

long long db_last_id(DB *db);

int db_begin(DB *db);
int db_commit(DB *db);
void db_rollback(DB *db);

#endif
