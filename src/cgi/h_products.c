/* Catalogue browsing (public) and inventory management (admin). */
#include "handlers.h"
#include "../common/ipc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ADMIN_COLS \
    "id, sku, name, description, category, price_cents, stock, reorder_level, active, " \
    "(stock <= reorder_level) AS low_stock, created_at, updated_at"
#define PUBLIC_COLS \
    "id, sku, name, description, category, price_cents, stock"

static int is_admin(Req *req)
{
    return req->logged_in && strcmp(req->user.role, "admin") == 0;
}

/* Escapes LIKE wildcards so a search for "50%" means the literal text. */
static void like_pattern(char *out, size_t n, const char *q)
{
    size_t k = 0;
    out[k++] = '%';
    for (; *q && k < n - 3; q++) {
        if (*q == '%' || *q == '_' || *q == '\\')
            out[k++] = '\\';
        out[k++] = *q;
    }
    out[k++] = '%';
    out[k] = '\0';
}

static int list_products(Req *req)
{
    int admin = is_admin(req);
    const char *q = param_s(req, "q");
    const char *cat = param_s(req, "category");
    const char *sort = param_s(req, "sort");
    int show_all = admin && param_int(req, "all", 0);
    int low_only = admin && param_int(req, "low", 0);

    char pat[260];
    like_pattern(pat, sizeof pat, q);

    const char *order = "name ASC";
    if (strcmp(sort, "price_asc") == 0) order = "price_cents ASC";
    else if (strcmp(sort, "price_desc") == 0) order = "price_cents DESC";
    else if (strcmp(sort, "newest") == 0) order = "created_at DESC";
    else if (strcmp(sort, "stock") == 0) order = "stock ASC";

    char sql[1024];
    snprintf(sql, sizeof sql,
        "SELECT %s FROM products WHERE (? = 1 OR active = 1) "
        "AND (? = '' OR name LIKE ? OR sku LIKE ? OR description LIKE ?) "
        "AND (? = '' OR category = ?) AND (? = 0 OR stock <= reorder_level) "
        "ORDER BY %s LIMIT 500",
        admin ? ADMIN_COLS : PUBLIC_COLS, order);   /* order comes from a fixed whitelist */

    MYSQL_RES *res = db_query(&req->db, sql, "dssssssd",
                              show_all, q, pat, pat, pat, cat, cat, low_only);
    if (!res)
        return db_fail(req);
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "products");
    jw_rows(&w, res);
    jw_end_obj(&w);
    send_json(req, 200, &w);
    jw_free(&w);
    mysql_free_result(res);
    return 1;
}

static int get_product(Req *req)
{
    char sql[512];
    snprintf(sql, sizeof sql, "SELECT %s FROM products WHERE id=? AND (? = 1 OR active = 1)",
             is_admin(req) ? ADMIN_COLS : PUBLIC_COLS);
    MYSQL_RES *res = db_query(&req->db, sql, "ld", req->id, is_admin(req));
    if (!res)
        return db_fail(req);
    MYSQL_ROW row = mysql_fetch_row(res);
    if (!row) {
        mysql_free_result(res);
        return send_error(req, 404, "Product not found"), 1;
    }
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "product");
    jw_row(&w, res, row);
    jw_end_obj(&w);
    send_json(req, 200, &w);
    jw_free(&w);
    mysql_free_result(res);
    return 1;
}

static int list_categories(Req *req)
{
    MYSQL_RES *res = db_query(&req->db,
        "SELECT category, COUNT(*) AS products FROM products WHERE active=1 "
        "GROUP BY category ORDER BY category", "");
    if (!res)
        return db_fail(req);
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_key(&w, "categories");
    jw_rows(&w, res);
    jw_end_obj(&w);
    send_json(req, 200, &w);
    jw_free(&w);
    mysql_free_result(res);
    return 1;
}

/* Shared validation for create/update. Returns NULL if OK, else an error message. */
static const char *validate(Req *req, long long *price, int require_all)
{
    const char *sku = param_s(req, "sku");
    const char *name = param_s(req, "name");
    const char *cat = param_s(req, "category");
    const char *desc = param_s(req, "description");
    if (require_all || param(req, "sku"))
        if (strlen(sku) < 2 || strlen(sku) > 40) return "SKU must be 2 to 40 characters";
    if (strlen(name) < 2 || strlen(name) > 150) return "Name must be 2 to 150 characters";
    if (strlen(cat) < 2 || strlen(cat) > 60) return "Category must be 2 to 60 characters";
    if (strlen(desc) > 5000) return "Description is too long";
    *price = parse_money(param_s(req, "price"));
    if (*price <= 0) return "Enter a valid price, e.g. 799 or 799.50";
    long long reorder = param_int(req, "reorder_level", 5);
    if (reorder < 0 || reorder > 100000) return "Reorder level must be 0 to 100000";
    return NULL;
}

static int create_product(Req *req)
{
    if (!require_admin(req))
        return 1;
    long long price;
    const char *err = validate(req, &price, 1);
    if (err)
        return send_error(req, 400, err), 1;
    long long stock = param_int(req, "stock", 0);
    if (stock < 0 || stock > 1000000)
        return send_error(req, 400, "Opening stock must be 0 to 1000000"), 1;

    if (db_begin(&req->db) != 0)
        return db_fail(req);
    if (db_exec(&req->db,
            "INSERT INTO products (sku, name, description, category, price_cents, stock, reorder_level) "
            "VALUES (?, ?, ?, ?, ?, ?, ?)", "sssslll",
            param_s(req, "sku"), param_s(req, "name"), param_s(req, "description"),
            param_s(req, "category"), price, stock, param_int(req, "reorder_level", 5)) < 0) {
        unsigned e = mysql_errno(req->db.conn);
        db_rollback(&req->db);
        if (e == 1062)
            return send_error(req, 409, "A product with this SKU already exists"), 1;
        return db_fail(req);
    }
    long long id = db_last_id(&req->db);
    if (db_exec(&req->db,
            "INSERT INTO inventory_log (product_id, delta, stock_after, reason, user_id, note) "
            "VALUES (?, ?, ?, 'INITIAL', ?, 'Opening stock')", "llll",
            id, stock, stock, req->user.id) < 0 || db_commit(&req->db) != 0) {
        db_rollback(&req->db);
        return db_fail(req);
    }
    audit(req, "PRODUCT_CREATE id=%lld sku=%s price=%lld stock=%lld",
          id, param_s(req, "sku"), price, stock);
    ipc_event_send(&req->cfg, EV_PRODUCT_SAVED, id, "created");
    req->id = id;
    return get_product(req);
}

static int update_product(Req *req)
{
    if (!require_admin(req))
        return 1;
    long long price;
    const char *err = validate(req, &price, 1);
    if (err)
        return send_error(req, 400, err), 1;
    long long n = db_exec(&req->db,
        "UPDATE products SET sku=?, name=?, description=?, category=?, price_cents=?, "
        "reorder_level=?, active=? WHERE id=?", "ssssllll",
        param_s(req, "sku"), param_s(req, "name"), param_s(req, "description"),
        param_s(req, "category"), price, param_int(req, "reorder_level", 5),
        param_int(req, "active", 1) ? 1LL : 0LL, req->id);
    if (n < 0) {
        if (mysql_errno(req->db.conn) == 1062)
            return send_error(req, 409, "Another product already uses this SKU"), 1;
        return db_fail(req);
    }
    if (db_scalar(&req->db, 0, "SELECT COUNT(*) FROM products WHERE id=?", "l", req->id) == 0)
        return send_error(req, 404, "Product not found"), 1;
    audit(req, "PRODUCT_UPDATE id=%lld price=%lld active=%lld", req->id, price,
          param_int(req, "active", 1));
    ipc_event_send(&req->cfg, EV_PRODUCT_SAVED, req->id, "updated");
    return get_product(req);
}

static int delete_product(Req *req)
{
    if (!require_admin(req))
        return 1;
    long long exists = db_scalar(&req->db, -1, "SELECT COUNT(*) FROM products WHERE id=?", "l", req->id);
    if (exists < 0)
        return db_fail(req);
    if (exists == 0)
        return send_error(req, 404, "Product not found"), 1;

    /* Products that appear in past orders are archived, not erased, so order history stays intact. */
    long long used = db_scalar(&req->db, 0, "SELECT COUNT(*) FROM order_items WHERE product_id=?", "l", req->id);
    if (used > 0) {
        if (db_exec(&req->db, "UPDATE products SET active=0 WHERE id=?", "l", req->id) < 0)
            return db_fail(req);
        audit(req, "PRODUCT_ARCHIVE id=%lld", req->id);
        ipc_event_send(&req->cfg, EV_PRODUCT_SAVED, req->id, "archived");
        send_ok(req, "Product has past orders, so it was archived (hidden from the store) instead of erased");
        return 1;
    }
    if (db_exec(&req->db, "DELETE FROM products WHERE id=?", "l", req->id) < 0)
        return db_fail(req);
    audit(req, "PRODUCT_DELETE id=%lld", req->id);
    send_ok(req, "Product deleted");
    return 1;
}

static int adjust_stock(Req *req)
{
    if (!require_admin(req))
        return 1;
    long long delta = param_int(req, "delta", 0);
    const char *reason = param_s(req, "reason");
    const char *note = param_s(req, "note");
    if (delta == 0 || delta > 1000000 || delta < -1000000)
        return send_error(req, 400, "Quantity change must be a non-zero whole number"), 1;
    if (strcmp(reason, "RESTOCK") != 0 && strcmp(reason, "ADJUST") != 0)
        reason = delta > 0 ? "RESTOCK" : "ADJUST";
    if (strlen(note) > 255)
        return send_error(req, 400, "Note is too long"), 1;

    if (db_begin(&req->db) != 0)
        return db_fail(req);
    /* Row lock: concurrent checkouts wait until this adjustment commits. */
    long long stock = db_scalar(&req->db, -1, "SELECT stock FROM products WHERE id=? FOR UPDATE", "l", req->id);
    if (stock < 0) {
        db_rollback(&req->db);
        return send_error(req, 404, "Product not found"), 1;
    }
    if (stock + delta < 0) {
        db_rollback(&req->db);
        return send_error(req, 409, "Stock cannot go below zero"), 1;
    }
    if (db_exec(&req->db, "UPDATE products SET stock=? WHERE id=?", "ll", stock + delta, req->id) < 0 ||
        db_exec(&req->db,
            "INSERT INTO inventory_log (product_id, delta, stock_after, reason, user_id, note) "
            "VALUES (?, ?, ?, ?, ?, ?)", "lllsls",
            req->id, delta, stock + delta, reason, req->user.id, *note ? note : NULL) < 0 ||
        db_commit(&req->db) != 0) {
        db_rollback(&req->db);
        return db_fail(req);
    }
    audit(req, "STOCK_%s id=%lld delta=%lld now=%lld", reason, req->id, delta, stock + delta);
    char evtext[48];
    snprintf(evtext, sizeof evtext, "%s %+lld -> %lld", reason, delta, stock + delta);
    ipc_event_send(&req->cfg, EV_STOCK_CHANGED, req->id, evtext);
    return get_product(req);
}

int handle_products(Req *req)
{
    if (route(req, "GET", "/categories"))          return list_categories(req);
    if (route(req, "GET", "/products"))            return list_products(req);
    if (route(req, "POST", "/products"))           return create_product(req);
    if (route(req, "GET", "/products/:id"))        return get_product(req);
    if (route(req, "PUT", "/products/:id"))        return update_product(req);
    if (route(req, "DELETE", "/products/:id"))     return delete_product(req);
    if (route(req, "POST", "/products/:id/stock")) return adjust_stock(req);
    return 0;
}
