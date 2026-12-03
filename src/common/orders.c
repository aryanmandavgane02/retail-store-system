#include "orders.h"

#include <stdlib.h>

int order_cancel_locked(DB *db, long long order_id, long long actor_user_id,
                        const char *actor, const char *note)
{
    /* Lock the affected product rows in id order (same order as checkout) to avoid deadlocks. */
    MYSQL_RES *res = db_query(db,
        "SELECT oi.product_id, oi.qty FROM order_items oi "
        "JOIN products p ON p.id = oi.product_id "
        "WHERE oi.order_id=? ORDER BY oi.product_id FOR UPDATE", "l", order_id);
    if (!res)
        return -1;

    MYSQL_ROW row;
    int rc = 0;
    while ((row = mysql_fetch_row(res))) {
        long long pid = atoll(row[0]);
        long long qty = atoll(row[1]);
        if (db_exec(db, "UPDATE products SET stock = stock + ? WHERE id=?", "ll", qty, pid) < 0 ||
            db_exec(db,
                "INSERT INTO inventory_log (product_id, delta, stock_after, reason, order_id, user_id, note) "
                "SELECT id, ?, stock, 'CANCEL', ?, NULLIF(?, 0), 'Order cancelled' FROM products WHERE id=?",
                "llll", qty, order_id, actor_user_id, pid) < 0) {
            rc = -1;
            break;
        }
    }
    mysql_free_result(res);
    if (rc != 0)
        return rc;

    if (db_exec(db, "UPDATE payments SET status='REFUNDED', message='Refunded on cancellation' "
                    "WHERE order_id=? AND status='SUCCESS'", "l", order_id) < 0)
        return -1;
    if (db_exec(db, "UPDATE orders SET status='CANCELLED' WHERE id=?", "l", order_id) < 0)
        return -1;
    if (db_exec(db, "INSERT INTO order_events (order_id, status, note, actor) VALUES (?, 'CANCELLED', ?, ?)",
                "lss", order_id, note, actor) < 0)
        return -1;
    return 0;
}
