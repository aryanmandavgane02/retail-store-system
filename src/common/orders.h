/* orders.h - order operations shared by the web API and the daemon. */
#ifndef RS_ORDERS_H
#define RS_ORDERS_H

#include "db.h"

/* Cancels an order and returns its items to stock, inside the caller's
 * transaction. The order row must already be locked (SELECT ... FOR UPDATE)
 * and in a cancellable state. If the order was paid, its payment is marked
 * REFUNDED. Returns 0 on success, -1 on a database error. */
int order_cancel_locked(DB *db, long long order_id, long long actor_user_id,
                        const char *actor, const char *note);

#endif
