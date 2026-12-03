/* handlers.h - route groups of the JSON API. Each returns 1 if it handled the request. */
#ifndef RS_HANDLERS_H
#define RS_HANDLERS_H

#include "cgi.h"

/* Order states that count as revenue. */
#define PAID_STATES "('PAID','PROCESSING','SHIPPED','DELIVERED')"

int handle_auth(Req *req);       /* auth and account routes */
int handle_products(Req *req);   /* products and categories  */
int handle_orders(Req *req);     /* orders                    */
int handle_admin(Req *req);      /* customers and reports    */

/* Send 401/403 and return 0 if the caller lacks access. */
int require_login(Req *req);
int require_admin(Req *req);

/* Logs the DB error, sends a generic 500, returns 1 (so handlers can `return db_fail(req);`). */
int db_fail(Req *req);

/* Appends a line to audit.log including who did it and from where. */
void audit(Req *req, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* Parses "799", "799.5" or "799.50" (rupees) into paise. -1 if invalid. */
long long parse_money(const char *s);

/* Takes a slot of the HEAVY_SLOTS counting semaphore before CPU-heavy work
 * (blocks until one is free). Always returns 1. */
int heavy_begin(Req *req);

/* Creates a session for user_id and queues its Set-Cookie header. 0 on success. */
int start_session(Req *req, long long user_id);

#endif
