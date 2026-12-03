/* retailstored - background daemon of the Online Retail Store.
 *
 * Process and thread layout
 * -------------------------
 *
 *   CGI processes ──msgsnd──► [SysV message queue] ──msgrcv──► receiver thread (PRODUCER)
 *                                                                   │ bb_put
 *                                                         [bounded buffer: empty_slot /
 *                                                          filled_slot semaphores + mutex]
 *                                                                   │ bb_get
 *                                         worker thread 1..N (CONSUMERS, own MySQL connection)
 *                                           - real-time low-stock alerts
 *                                           - customer notifications (notifications.log)
 *                                           - publish to the events FIFO
 *                                           - update daemon statistics (readers-writers lock)
 *
 *   main thread         blocks SIGTERM/SIGINT/SIGHUP/SIGUSR1 in every thread and takes
 *                       them synchronously with sigwait(): no async handlers needed
 *   maintenance thread  every DAEMON_INTERVAL_SEC (or when woken by SIGUSR1 / "RUN"):
 *                       expire unpaid orders, sweep stock alerts, purge sessions, then
 *                       fork()+exec() a report worker whose stdout is a pipe()
 *   control thread      Unix domain socket server (poll + accept) for `store-admin status`
 *                       and the admin dashboard; a self-pipe wakes it for shutdown
 *
 *   report worker       separate process (`retailstored -R`): CSV snapshots, a hard-link
 *                       daily archive, a gzip pipeline (pipe + fork + dup2 + execvp),
 *                       a symlink to the latest report, O_CREAT|O_EXCL lock file, and
 *                       retention clean-up with opendir/readdir/stat/unlink
 *
 * Usage: retailstored [-f] [-1] [-c config]
 *   -f  stay in the foreground (systemd, debugging; logs also go to stderr)
 *   -1  run one maintenance cycle + report and exit
 *   -c  configuration file (default /etc/retailstore/retailstore.conf)
 *   -R  (internal) run as the report worker
 */
#include "../common/config.h"
#include "../common/db.h"
#include "../common/ipc.h"
#include "../common/logger.h"
#include "../common/orders.h"
#include "sync.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/msg.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BUFFER_SLOTS  64
#define RECENT_EVENTS 20

/* ---------------- shared daemon state ---------------- */

static Config          g_cfg;
static pthread_mutex_t g_cfg_lock = PTHREAD_MUTEX_INITIALIZER;
static int             g_foreground;
static char            g_self[PATH_MAX] = "/opt/retailstore/bin/retailstored";
static volatile int    g_stop;

static BoundedBuffer   g_buf;
static Barrier         g_ready;
static pthread_mutex_t g_alert_lock = PTHREAD_MUTEX_INITIALIZER;   /* check-then-insert */
static pthread_mutex_t g_wake_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_wake_c = PTHREAD_COND_INITIALIZER;
static int             g_wake_flag;
static pthread_mutex_t g_fifo_lock = PTHREAD_MUTEX_INITIALIZER;
static int             g_fifo_fd = -1;
static int             g_queue = -1;
static int             g_listen_fd = -1;
static int             g_selfpipe[2] = { -1, -1 };
static int             g_nworkers;

typedef struct {
    long long at_ms;
    int       kind;
    long long id;
    int       latency_ms;
    char      text[48];
} RecentEvent;

/* Read by the control thread, written by workers and the maintenance thread. */
static struct {
    long long started_ms, cycles, last_cycle_at, last_cycle_ms;
    long long orders_expired, alerts_raised, alerts_resolved, sessions_purged;
    long long events_processed, events_by_kind[EV__COUNT], notifications, latency_total_ms;
    long long report_runs, report_failures;
    char      last_report[256];
    int       recent_next;
    RecentEvent recent[RECENT_EVENTS];
} g_ds;
static RWLock g_ds_lock;

static int stopping(void) { return __atomic_load_n(&g_stop, __ATOMIC_SEQ_CST); }

static void cfg_snapshot(Config *out)
{
    pthread_mutex_lock(&g_cfg_lock);
    *out = g_cfg;
    pthread_mutex_unlock(&g_cfg_lock);
}

static void logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logmsg(const char *fmt, ...)
{
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    Config c;
    cfg_snapshot(&c);
    log_line(c.log_dir, "retailstored.log", "%s", msg);
    if (g_foreground)
        fprintf(stderr, "retailstored: %s\n", msg);
}

/* ---------------- process setup ---------------- */

static void daemonize(void)
{
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); exit(1); }
    if (pid > 0) _exit(0);              /* parent returns to the shell */

    if (setsid() < 0) { perror("setsid"); exit(1); }   /* new session, no controlling tty */

    pid = fork();                        /* session leader exits: can never reacquire a tty */
    if (pid < 0) { perror("fork"); exit(1); }
    if (pid > 0) _exit(0);

    umask(007);
    if (chdir("/") != 0) { /* not fatal */ }
    int fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        dup2(fd, STDIN_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO)
            close(fd);
    }
}

/* Single-instance guard: an exclusive flock() on the PID file, taken with LOCK_NB so a
 * second copy fails at once instead of waiting. The kernel drops the lock if we die,
 * so a stale file is harmless. */
static int acquire_pidfile(const char *path)
{
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        fprintf(stderr, "retailstored: cannot open pid file %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        char buf[32] = {0};
        ssize_t r = pread(fd, buf, sizeof buf - 1, 0);   /* the running daemon wrote its PID */
        if (r > 0)
            buf[strcspn(buf, "\n")] = '\0';
        fprintf(stderr, "retailstored: already running (pid %s)\n", r > 0 ? buf : "?");
        close(fd);
        return -1;
    }
    char buf[32];
    int n = snprintf(buf, sizeof buf, "%d\n", (int)getpid());
    if (ftruncate(fd, 0) != 0 || pwrite(fd, buf, (size_t)n, 0) != n) {
        close(fd);
        return -1;
    }
    return fd;
}

static int make_fifo(const char *path)
{
    struct stat st;
    if (lstat(path, &st) == 0 && !S_ISFIFO(st.st_mode))
        unlink(path);
    if (mkfifo(path, 0640) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

/* Publishes one line to the FIFO if `store-admin watch` is reading it.
 * O_NONBLOCK: open fails with ENXIO when nobody reads, and a full pipe gives EAGAIN,
 * so a missing or slow watcher can never stall the daemon. Lines are shorter than
 * PIPE_BUF, so each write() is atomic even with several workers publishing. */
static void fifo_publish(const char *line)
{
    Config c;
    cfg_snapshot(&c);
    char path[512];
    ipc_path(&c, RS_FIFO, path, sizeof path);

    pthread_mutex_lock(&g_fifo_lock);
    if (g_fifo_fd < 0)
        g_fifo_fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (g_fifo_fd >= 0) {
        size_t len = strlen(line);
        if (write(g_fifo_fd, line, len) < 0 && errno == EPIPE) {
            close(g_fifo_fd);   /* watcher went away */
            g_fifo_fd = -1;
        }
    }
    pthread_mutex_unlock(&g_fifo_lock);
}

/* ---------------- database tasks ---------------- */

/* Raises or resolves the low-stock alert of one product. The check-then-insert is a
 * critical section: without the mutex two workers could both see "no open alert"
 * and insert two. Returns +1 raised, -1 resolved, 0 unchanged. */
static int alert_check(DB *db, long long pid, const char *source)
{
    int result = 0;
    pthread_mutex_lock(&g_alert_lock);
    MYSQL_RES *res = db_query(db,
        "SELECT p.sku, p.name, p.stock, p.reorder_level, p.active, "
        "(SELECT COUNT(*) FROM stock_alerts a WHERE a.product_id=p.id AND a.resolved_at IS NULL) "
        "FROM products p WHERE p.id=?", "l", pid);
    MYSQL_ROW r = res ? mysql_fetch_row(res) : NULL;
    if (r) {
        long long stock = atoll(r[2]), reorder = atoll(r[3]);
        int active = atoi(r[4]), open_alerts = atoi(r[5]);
        if (active && stock <= reorder && open_alerts == 0) {
            if (db_exec(db, "INSERT INTO stock_alerts (product_id, stock) VALUES (?, ?)", "ll",
                        pid, stock) > 0) {
                result = 1;
                logmsg("LOW STOCK (%s): %s \"%s\" has %lld left (reorder level %lld)",
                       source, r[0], r[1], stock, reorder);
            }
        } else if ((!active || stock > reorder) && open_alerts > 0) {
            if (db_exec(db, "UPDATE stock_alerts SET resolved_at=NOW() "
                            "WHERE product_id=? AND resolved_at IS NULL", "l", pid) > 0) {
                result = -1;
                logmsg("stock alert resolved (%s): %s now %lld", source, r[0], stock);
            }
        }
    }
    if (res)
        mysql_free_result(res);
    pthread_mutex_unlock(&g_alert_lock);

    if (result) {
        rw_write_lock(&g_ds_lock);
        if (result > 0) g_ds.alerts_raised++; else g_ds.alerts_resolved++;
        rw_write_unlock(&g_ds_lock);
    }
    return result;
}

static void expire_unpaid_orders(DB *db, int timeout_min)
{
    MYSQL_RES *res = db_query(db,
        "SELECT id FROM orders WHERE status='PENDING_PAYMENT' "
        "AND created_at < NOW() - INTERVAL ? MINUTE ORDER BY id LIMIT 200", "d", timeout_min);
    if (!res) {
        logmsg("expire: query failed: %s", db->err);
        return;
    }
    long long ids[200];
    int n = 0;
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(res)) && n < 200)
        ids[n++] = atoll(row[0]);
    mysql_free_result(res);

    for (int i = 0; i < n && !stopping(); i++) {
        if (db_begin(db) != 0)
            return;
        /* Re-check under a row lock: the customer may have paid a moment ago. */
        MYSQL_RES *r = db_query(db, "SELECT status FROM orders WHERE id=? FOR UPDATE", "l", ids[i]);
        MYSQL_ROW rw = r ? mysql_fetch_row(r) : NULL;
        int still_pending = rw && strcmp(rw[0], "PENDING_PAYMENT") == 0;
        if (r)
            mysql_free_result(r);
        if (!still_pending) {
            db_rollback(db);
            continue;
        }
        char note[96];
        snprintf(note, sizeof note, "Payment not received within %d minutes; stock released", timeout_min);
        if (order_cancel_locked(db, ids[i], 0, "daemon", note) == 0 && db_commit(db) == 0) {
            logmsg("expired unpaid order #%lld, stock returned", ids[i]);
            rw_write_lock(&g_ds_lock);
            g_ds.orders_expired++;
            rw_write_unlock(&g_ds_lock);
            /* Its products got stock back: alerts may resolve. */
            MYSQL_RES *items = db_query(db, "SELECT product_id FROM order_items WHERE order_id=?", "l", ids[i]);
            MYSQL_ROW ir;
            while (items && (ir = mysql_fetch_row(items)))
                alert_check(db, atoll(ir[0]), "expiry");
            if (items)
                mysql_free_result(items);
        } else {
            db_rollback(db);
            logmsg("failed to expire order #%lld: %s", ids[i], db->err);
        }
    }
}

/* Safety net for changes made outside the API (e.g. directly in MySQL). */
static void sweep_alerts(DB *db)
{
    MYSQL_RES *res = db_query(db,
        "SELECT p.id FROM products p WHERE "
        "(p.active=1 AND p.stock <= p.reorder_level AND NOT EXISTS "
        "  (SELECT 1 FROM stock_alerts a WHERE a.product_id=p.id AND a.resolved_at IS NULL)) "
        "OR ((p.active=0 OR p.stock > p.reorder_level) AND EXISTS "
        "  (SELECT 1 FROM stock_alerts a WHERE a.product_id=p.id AND a.resolved_at IS NULL))", "");
    if (!res) {
        logmsg("alerts: query failed: %s", db->err);
        return;
    }
    long long ids[500];
    int n = 0;
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(res)) && n < 500)
        ids[n++] = atoll(row[0]);
    mysql_free_result(res);
    for (int i = 0; i < n; i++)
        alert_check(db, ids[i], "sweep");
}

static void purge_sessions(DB *db)
{
    long long n = db_exec(db, "DELETE FROM sessions WHERE expires_at < NOW()", "");
    if (n > 0) {
        logmsg("purged %lld expired session(s)", n);
        rw_write_lock(&g_ds_lock);
        g_ds.sessions_purged += n;
        rw_write_unlock(&g_ds_lock);
    }
}

/* ---------------- report worker process (retailstored -R) ---------------- */

/* Writes the rows of a query as CSV to f. Returns the number of rows or -1. */
static long long dump_csv(DB *db, FILE *f, const char *header, const char *sql,
                          const char *types, const char *arg)
{
    MYSQL_RES *res = arg ? db_query(db, sql, types, arg) : db_query(db, sql, "");
    if (!res)
        return -1;
    fprintf(f, "%s\r\n", header);
    unsigned nf = mysql_num_fields(res);
    long long rows = 0;
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(res))) {
        for (unsigned i = 0; i < nf; i++) {
            if (i)
                fputc(',', f);
            fputc('"', f);
            for (const char *s = row[i] ? row[i] : ""; *s; s++) {
                if (*s == '"')
                    fputc('"', f);
                fputc(*s, f);
            }
            fputc('"', f);
        }
        fputs("\r\n", f);
        rows++;
    }
    mysql_free_result(res);
    return rows;
}

#define INVENTORY_SQL \
    "SELECT sku, name, category, stock, reorder_level, CAST(price_cents/100 AS DECIMAL(12,2)), " \
    "CAST(stock*price_cents/100 AS DECIMAL(14,2)), IF(stock <= reorder_level, 'YES', 'no') " \
    "FROM products WHERE active=1 ORDER BY category, name"
#define INVENTORY_HDR "sku,name,category,stock,reorder_level,price_inr,stock_value_inr,low_stock"
#define SALES_SQL \
    "SELECT o.id, o.paid_at, u.email, o.status, " \
    "(SELECT SUM(qty) FROM order_items WHERE order_id=o.id), CAST(o.total_cents/100 AS DECIMAL(12,2)) " \
    "FROM orders o JOIN users u ON u.id=o.user_id " \
    "WHERE DATE(o.paid_at) = ? AND o.status IN ('PAID','PROCESSING','SHIPPED','DELIVERED') ORDER BY o.id"
#define SALES_HDR "order_id,paid_at,customer_email,status,items,total_inr"

/* Crash-safe replace: write <path>.tmp, fsync, then rename() over the old file. */
static long long write_inventory(DB *db, const char *dir)
{
    char path[600], tmp[620];
    snprintf(path, sizeof path, "%s/inventory-latest.csv", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f)
        return -1;
    long long rows = dump_csv(db, f, INVENTORY_HDR, INVENTORY_SQL, NULL, NULL);
    int ok = rows >= 0 && fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = (fclose(f) == 0) && ok;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return rows;
}

/* Streams the day's sales CSV through `gzip -c` (a two-process pipeline, like a shell
 * running `report | gzip > file`): pipe(), fork(), dup2() the pipe onto gzip's stdin
 * and the output file onto its stdout, then execvp(). Returns rows, or -1. */
static long long write_sales_gz(DB *db, const char *day, const char *final_path)
{
    char tmp[700];
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", final_path, (int)getpid());
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0640);
    if (out < 0)
        return -1;
    int p[2];
    if (pipe(p) != 0) {
        close(out);
        return -1;
    }
    pid_t pid = fork();
    if (pid == 0) {                              /* child: becomes gzip */
        dup2(p[0], STDIN_FILENO);
        dup2(out, STDOUT_FILENO);
        close(p[0]);
        close(p[1]);
        close(out);
        char *argv[] = { "gzip", "-c", "-9", NULL };
        execvp("gzip", argv);                    /* only returns on failure */
        _exit(127);
    }
    close(p[0]);                                 /* parent writes into the pipe */
    close(out);
    if (pid < 0) {
        close(p[1]);
        unlink(tmp);
        return -1;
    }
    FILE *w = fdopen(p[1], "w");
    long long rows = w ? dump_csv(db, w, SALES_HDR, SALES_SQL, "s", day) : -1;
    if (w)
        fclose(w);                               /* EOF on gzip's stdin: it finishes */
    else
        close(p[1]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)   /* reap: no zombie */
        ;
    int fd = open(tmp, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
    if (rows < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0 || rename(tmp, final_path) != 0) {
        unlink(tmp);
        return -1;
    }
    return rows;
}

/* Points <dir>/<link> at target atomically: create a temporary symlink, rename() it over. */
static int swap_symlink(const char *dir, const char *target, const char *link)
{
    char tmp[600], final[600];
    snprintf(tmp, sizeof tmp, "%s/.%s.tmp", dir, link);
    snprintf(final, sizeof final, "%s/%s", dir, link);
    unlink(tmp);
    if (symlink(target, tmp) != 0)
        return -1;
    return rename(tmp, final);
}

/* Deletes dated reports (inventory-YYYY-MM-DD.csv, sales-YYYY-MM-DD.csv.gz) older than keep_days. */
static int cleanup_reports(const char *dir, int keep_days)
{
    DIR *d = opendir(dir);
    if (!d)
        return -1;
    int removed = 0;
    time_t cutoff = time(NULL) - (time_t)keep_days * 86400;
    struct dirent *e;
    while ((e = readdir(d))) {
        int y, m, dd;
        if (sscanf(e->d_name, "inventory-%4d-%2d-%2d.csv", &y, &m, &dd) != 3 &&
            sscanf(e->d_name, "sales-%4d-%2d-%2d.csv.gz", &y, &m, &dd) != 3)
            continue;
        char path[600];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        /* lstat: look at the directory entry itself, never follow a symlink */
        if (lstat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_mtime < cutoff &&
            unlink(path) == 0)
            removed++;
    }
    closedir(d);
    return removed;
}

static int report_worker_main(void)
{
    Config c;
    config_load(&c);
    log_set_max_bytes((long long)c.log_max_kb * 1024);
    signal(SIGPIPE, SIG_IGN);
    /* Lower our scheduling priority: reports must not slow down the web requests. */
    if (nice(10) == -1 && errno != 0) { /* not fatal */ }

    DB db;
    if (db_connect(&db, &c) != 0) {
        printf("error=cannot connect: %s\n", db.err);
        return 2;
    }
    int rc = 0;
    mkdir(c.report_dir, 0750);

    long long rows = write_inventory(&db, c.report_dir);
    printf("inventory_rows=%lld\n", rows);
    if (rows < 0)
        rc = 1;

    /* Daily archive as a HARD LINK: a second directory entry for the same inode, so it
     * costs no copy. Tomorrow inventory-latest.csv is replaced (rename gives it a new
     * inode) but this name keeps pointing at today's data. */
    time_t now = time(NULL);
    struct tm tm;
    char today[16], yesterday[16], name[64], path[600], latest[600];
    localtime_r(&now, &tm);
    strftime(today, sizeof today, "%Y-%m-%d", &tm);
    snprintf(name, sizeof name, "inventory-%s.csv", today);
    snprintf(path, sizeof path, "%s/%s", c.report_dir, name);
    snprintf(latest, sizeof latest, "%s/inventory-latest.csv", c.report_dir);
    if (rows >= 0 && access(path, F_OK) != 0 && link(latest, path) == 0) {
        struct stat st;
        stat(path, &st);
        printf("snapshot=%s inode=%llu links=%u\n", name, (unsigned long long)st.st_ino,
               (unsigned)st.st_nlink);
    }

    /* Yesterday's sales, compressed, written once. An O_CREAT|O_EXCL lock file makes
     * sure only one process generates it (creation is atomic: everyone else gets EEXIST). */
    time_t y = now - 86400;
    localtime_r(&y, &tm);
    strftime(yesterday, sizeof yesterday, "%Y-%m-%d", &tm);
    char gz[600], lock[600];
    snprintf(name, sizeof name, "sales-%s.csv.gz", yesterday);
    snprintf(gz, sizeof gz, "%s/%s", c.report_dir, name);
    snprintf(lock, sizeof lock, "%s/.sales-%s.lock", c.report_dir, yesterday);
    if (access(gz, F_OK) != 0) {
        int lfd = open(lock, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
        struct stat ls;
        if (lfd < 0 && errno == EEXIST && stat(lock, &ls) == 0 && ls.st_mtime < now - 600) {
            unlink(lock);   /* left behind by a crashed worker */
            lfd = open(lock, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
        }
        if (lfd >= 0) {
            long long n = write_sales_gz(&db, yesterday, gz);
            struct stat st;
            if (n >= 0 && stat(gz, &st) == 0) {
                printf("sales_report=%s rows=%lld bytes=%lld\n", name, n, (long long)st.st_size);
                swap_symlink(c.report_dir, name, "sales-latest.csv.gz");
            } else {
                printf("error=sales report failed\n");
                rc = 1;
            }
            close(lfd);
            unlink(lock);
        } else {
            printf("sales_report=skipped (another worker holds the lock)\n");
        }
    }
    printf("removed_old=%d\n", cleanup_reports(c.report_dir, c.report_keep_days));
    db_close(&db);
    fflush(stdout);
    return rc;
}

/* Runs the report worker as a separate program and collects its output through a pipe.
 * We are multithreaded, so between fork() and exec() the child calls only
 * async-signal-safe functions (dup2, close, sigprocmask, execv, _exit). */
static void spawn_report_worker(void)
{
    int p[2];
    if (pipe(p) != 0) {
        logmsg("pipe failed: %s", strerror(errno));
        return;
    }
    fcntl(p[0], F_SETFD, FD_CLOEXEC);   /* read end must not leak into the worker */
    pid_t pid = fork();
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);   /* the signal mask survives exec: reset it */
        dup2(p[1], STDOUT_FILENO);               /* worker's printf() goes into the pipe */
        close(p[0]);
        close(p[1]);
        execl(g_self, "retailstored", "-R", (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    if (pid < 0) {
        close(p[0]);
        logmsg("fork failed: %s", strerror(errno));
        return;
    }
    char out[1024];
    size_t got = 0;
    ssize_t r;
    while (got < sizeof out - 1 && (r = read(p[0], out + got, sizeof out - 1 - got)) != 0) {
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        got += (size_t)r;
    }
    out[got] = '\0';
    close(p[0]);

    int status;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)   /* reap the child */
        ;
    int failed = !WIFEXITED(status) || WEXITSTATUS(status) != 0;
    for (char *c = out; *c; c++)
        if (*c == '\n') *c = ' ';
    if (failed) {
        if (WIFSIGNALED(status))
            logmsg("report worker %d killed by signal %d", (int)pid, WTERMSIG(status));
        else
            logmsg("report worker %d exited with status %d: %s", (int)pid, WEXITSTATUS(status), out);
    } else if (strstr(out, "sales_report=sales") || strstr(out, "snapshot=")) {
        logmsg("report worker %d: %s", (int)pid, out);
    }
    rw_write_lock(&g_ds_lock);
    g_ds.report_runs++;
    if (failed) g_ds.report_failures++;
    snprintf(g_ds.last_report, sizeof g_ds.last_report, "pid=%d exit=%d %.220s", (int)pid,
             WIFEXITED(status) ? WEXITSTATUS(status) : -1, out);
    rw_write_unlock(&g_ds_lock);
}

static void run_cycle(void)
{
    Config c;
    cfg_snapshot(&c);
    long long t0 = now_ms();
    DB db;
    if (db_connect(&db, &c) != 0) {
        logmsg("cannot connect to MySQL (%s); will retry next cycle", db.err);
        return;
    }
    expire_unpaid_orders(&db, c.payment_timeout_min);
    sweep_alerts(&db);
    purge_sessions(&db);
    db_close(&db);
    spawn_report_worker();

    rw_write_lock(&g_ds_lock);
    g_ds.cycles++;
    g_ds.last_cycle_at = now_ms();
    g_ds.last_cycle_ms = g_ds.last_cycle_at - t0;
    rw_write_unlock(&g_ds_lock);
}

/* ---------------- threads ---------------- */

static void *maintenance_thread(void *arg)
{
    (void)arg;
    mysql_thread_init();
    while (!stopping()) {
        run_cycle();
        Config c;
        cfg_snapshot(&c);
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += c.daemon_interval_sec;

        pthread_mutex_lock(&g_wake_m);
        while (!g_wake_flag && !stopping())
            if (pthread_cond_timedwait(&g_wake_c, &g_wake_m, &deadline) == ETIMEDOUT)
                break;
        g_wake_flag = 0;
        pthread_mutex_unlock(&g_wake_m);
    }
    mysql_thread_end();
    return NULL;
}

static void wake_maintenance(void)
{
    pthread_mutex_lock(&g_wake_m);
    g_wake_flag = 1;
    pthread_cond_signal(&g_wake_c);
    pthread_mutex_unlock(&g_wake_m);
}

/* PRODUCER: kernel message queue -> bounded buffer. */
static void *receiver_thread(void *arg)
{
    (void)arg;
    EventMsg m;
    for (;;) {
        /* Blocks until a message of type 1 arrives (all our messages are type 1). */
        ssize_t n = msgrcv(g_queue, &m, EVENT_PAYLOAD, MSG_TYPE_EVENT, 0);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            logmsg("message queue closed (%s)", strerror(errno));
            break;
        }
        if (m.kind == EV_SHUTDOWN && m.sender_pid == (int)getpid())
            break;
        if (m.kind <= 0 || m.kind >= EV__COUNT || m.kind == EV_SHUTDOWN)
            continue;   /* ignore malformed or forged messages */
        bb_put(&g_buf, &m);
    }
    /* One "poison pill" per consumer so every worker wakes up and exits. */
    EventMsg pill = { .mtype = MSG_TYPE_EVENT, .kind = EV_SHUTDOWN };
    for (int i = 0; i < g_nworkers; i++)
        bb_put(&g_buf, &pill);
    return NULL;
}

static void notify_customer(DB *db, long long order_id, const char *what)
{
    MYSQL_RES *res = db_query(db,
        "SELECT u.name, u.email, o.status, o.tracking_number, o.total_cents FROM orders o "
        "JOIN users u ON u.id=o.user_id WHERE o.id=?", "l", order_id);
    MYSQL_ROW r = res ? mysql_fetch_row(res) : NULL;
    if (r) {
        Config c;
        cfg_snapshot(&c);
        long long total = atoll(r[4]);
        log_line(c.log_dir, "notifications.log",
                 "To: %s <%s> | Order #%lld %s | status=%s total=Rs %lld.%02lld%s%s",
                 r[0], r[1], order_id, what, r[2], total / 100, total % 100,
                 r[3] ? " tracking=" : "", r[3] ? r[3] : "");
        rw_write_lock(&g_ds_lock);
        g_ds.notifications++;
        rw_write_unlock(&g_ds_lock);
    }
    if (res)
        mysql_free_result(res);
}

static void handle_event(DB *db, const EventMsg *m)
{
    switch (m->kind) {
    case EV_ORDER_PLACED:
    case EV_ORDER_CANCELLED: {
        /* Stock moved for every product in the order: check each one now (real time). */
        MYSQL_RES *res = db_query(db, "SELECT product_id FROM order_items WHERE order_id=?", "l", m->id);
        MYSQL_ROW r;
        while (res && (r = mysql_fetch_row(res)))
            alert_check(db, atoll(r[0]), "real-time");
        if (res)
            mysql_free_result(res);
        if (m->kind == EV_ORDER_CANCELLED)
            notify_customer(db, m->id, "was cancelled");
        break;
    }
    case EV_STOCK_CHANGED:
    case EV_PRODUCT_SAVED:
        alert_check(db, m->id, "real-time");
        break;
    case EV_ORDER_PAID:
        notify_customer(db, m->id, "payment received, thank you");
        break;
    case EV_ORDER_STATUS:
        notify_customer(db, m->id, "has a new status");
        break;
    case EV_ACCOUNT_LOCKED:
        logmsg("SECURITY: account %lld locked after repeated failed logins", m->id);
        break;
    }
}

/* CONSUMER: bounded buffer -> database work. */
static void *worker_thread(void *arg)
{
    long idx = (long)arg;
    mysql_thread_init();   /* per-thread state for the MySQL client library */
    Config c;
    cfg_snapshot(&c);
    DB db;
    int connected = db_connect(&db, &c) == 0;
    barrier_wait(&g_ready);   /* nobody starts until every worker has tried to connect */

    EventMsg m;
    for (;;) {
        bb_get(&g_buf, &m);
        if (m.kind == EV_SHUTDOWN)
            break;
        if (!connected) {
            cfg_snapshot(&c);
            connected = db_connect(&db, &c) == 0;
        }
        if (connected)
            handle_event(&db, &m);
        if (connected && mysql_ping(db.conn) != 0) {
            db_close(&db);
            connected = 0;
        }

        long long done = now_ms();
        int latency = (int)(done - m.sent_at_ms);
        char line[200];
        snprintf(line, sizeof line, "%lld %-15s id=%-6lld %s (worker %ld, %d ms)\n",
                 done, event_name(m.kind), m.id, m.text, idx, latency);
        fifo_publish(line);

        rw_write_lock(&g_ds_lock);
        g_ds.events_processed++;
        g_ds.events_by_kind[m.kind]++;
        g_ds.latency_total_ms += latency;
        RecentEvent *e = &g_ds.recent[g_ds.recent_next];
        g_ds.recent_next = (g_ds.recent_next + 1) % RECENT_EVENTS;
        e->at_ms = done;
        e->kind = m.kind;
        e->id = m.id;
        e->latency_ms = latency;
        snprintf(e->text, sizeof e->text, "%s", m.text);
        rw_write_unlock(&g_ds_lock);
    }
    if (connected)
        db_close(&db);
    mysql_thread_end();
    return NULL;
}

static void status_report(char *out, size_t n)
{
    struct msqid_ds q;
    long qnum = -1, qbytes = -1;
    if (msgctl(g_queue, IPC_STAT, &q) == 0) {
        qnum = (long)q.msg_qnum;
        qbytes = (long)q.msg_qbytes;
    }
    int buffered = bb_count(&g_buf);

    rw_read_lock(&g_ds_lock);   /* many clients may read at once */
    long long now = now_ms();
    int k = snprintf(out, n,
        "pid=%d\nuptime_sec=%lld\nworkers=%d\nqueue_messages=%ld\nqueue_bytes_max=%ld\n"
        "buffer_items=%d\nbuffer_capacity=%d\ncycles=%lld\nlast_cycle_ms=%lld\n"
        "last_cycle_ago_sec=%lld\norders_expired=%lld\nalerts_raised=%lld\nalerts_resolved=%lld\n"
        "sessions_purged=%lld\nevents_processed=%lld\nnotifications=%lld\navg_event_latency_ms=%lld\n"
        "report_runs=%lld\nreport_failures=%lld\nlast_report=%s\n",
        (int)getpid(), (now - g_ds.started_ms) / 1000, g_nworkers, qnum, qbytes,
        buffered, BUFFER_SLOTS, g_ds.cycles, g_ds.last_cycle_ms,
        g_ds.last_cycle_at ? (now - g_ds.last_cycle_at) / 1000 : -1,
        g_ds.orders_expired, g_ds.alerts_raised, g_ds.alerts_resolved, g_ds.sessions_purged,
        g_ds.events_processed, g_ds.notifications,
        g_ds.events_processed ? g_ds.latency_total_ms / g_ds.events_processed : 0,
        g_ds.report_runs, g_ds.report_failures, g_ds.last_report);
    for (int i = 1; i < EV__COUNT && k > 0 && (size_t)k < n; i++)
        if (i != EV_SHUTDOWN)
            k += snprintf(out + k, n - (size_t)k, "events_%s=%lld\n", event_name(i), g_ds.events_by_kind[i]);
    rw_read_unlock(&g_ds_lock);
}

static void events_report(char *out, size_t n)
{
    size_t k = 0;
    rw_read_lock(&g_ds_lock);
    for (int i = 0; i < RECENT_EVENTS && k < n; i++) {
        /* oldest first */
        RecentEvent *e = &g_ds.recent[(g_ds.recent_next + i) % RECENT_EVENTS];
        if (!e->at_ms)
            continue;
        k += (size_t)snprintf(out + k, n - k, "%lld|%s|%lld|%d|%s\n",
                              e->at_ms, event_name(e->kind), e->id, e->latency_ms, e->text);
    }
    rw_read_unlock(&g_ds_lock);
    if (k == 0)
        snprintf(out, n, "\n");
}

static void serve_client(int fd)
{
    struct timeval tv = { 1, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char cmd[64] = {0};
    ssize_t r = read(fd, cmd, sizeof cmd - 1);
    if (r <= 0)
        return;
    cmd[strcspn(cmd, "\r\n")] = '\0';

    static char reply[8192];   /* only the control thread uses it */
    if (strcmp(cmd, "PING") == 0)
        snprintf(reply, sizeof reply, "PONG\n");
    else if (strcmp(cmd, "STATUS") == 0)
        status_report(reply, sizeof reply);
    else if (strcmp(cmd, "EVENTS") == 0)
        events_report(reply, sizeof reply);
    else if (strcmp(cmd, "RUN") == 0) {
        wake_maintenance();
        snprintf(reply, sizeof reply, "OK maintenance cycle started\n");
    } else
        snprintf(reply, sizeof reply, "ERR unknown command (PING, STATUS, EVENTS, RUN)\n");
    size_t len = strlen(reply), off = 0;
    while (off < len) {
        ssize_t w = write(fd, reply + off, len - off);
        if (w <= 0)
            break;
        off += (size_t)w;
    }
}

static void *control_thread(void *arg)
{
    (void)arg;
    struct pollfd fds[2] = {
        { .fd = g_listen_fd, .events = POLLIN },
        { .fd = g_selfpipe[0], .events = POLLIN },   /* written to on shutdown */
    };
    while (!stopping()) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[1].revents)
            break;
        if (fds[0].revents & POLLIN) {
            int c = accept(g_listen_fd, NULL, NULL);
            if (c >= 0) {
                serve_client(c);
                close(c);
            }
        }
    }
    return NULL;
}

/* ---------------- main ---------------- */

static void resolve_self(const char *argv0)
{
    char buf[PATH_MAX];
    if (strchr(argv0, '/') && realpath(argv0, buf))
        snprintf(g_self, sizeof g_self, "%s", buf);
}

static int run_once(void)
{
    char pidpath[512];
    ipc_path(&g_cfg, RS_PIDFILE, pidpath, sizeof pidpath);
    int pidfd = acquire_pidfile(pidpath);   /* never run alongside the real daemon */
    if (pidfd < 0)
        return 1;
    g_ds.started_ms = now_ms();
    rw_init(&g_ds_lock);
    run_cycle();
    printf("%s\n", g_ds.last_report);
    unlink(pidpath);
    close(pidfd);
    return 0;
}

int main(int argc, char **argv)
{
    int once = 0, report = 0, opt;
    while ((opt = getopt(argc, argv, "f1Rc:h")) != -1) {
        switch (opt) {
        case 'f': g_foreground = 1; break;
        case '1': once = 1; g_foreground = 1; break;
        case 'R': report = 1; break;
        case 'c': setenv("RS_CONFIG", optarg, 1); break;
        default:
            fprintf(stderr, "usage: %s [-f] [-1] [-c config]\n", argv[0]);
            return opt == 'h' ? 0 : 2;
        }
    }
    if (report)
        return report_worker_main();

    resolve_self(argv[0]);
    if (config_load(&g_cfg) != 0) {
        fprintf(stderr, "retailstored: cannot read configuration file\n");
        return 1;
    }
    log_set_max_bytes((long long)g_cfg.log_max_kb * 1024);
    mkdir(g_cfg.run_dir, 0750);
    mkdir(g_cfg.report_dir, 0750);
    signal(SIGPIPE, SIG_IGN);   /* a vanished FIFO reader or socket client gives EPIPE instead */
    if (mysql_library_init(0, NULL, NULL) != 0) {
        fprintf(stderr, "retailstored: mysql_library_init failed\n");
        return 1;
    }
    if (once) {
        int rc = run_once();
        mysql_library_end();
        return rc;
    }

    if (!g_foreground)
        daemonize();
    char pidpath[512], sockpath[512], fifopath[512];
    ipc_path(&g_cfg, RS_PIDFILE, pidpath, sizeof pidpath);
    ipc_path(&g_cfg, RS_SOCKET, sockpath, sizeof sockpath);
    ipc_path(&g_cfg, RS_FIFO, fifopath, sizeof fifopath);
    int pidfd = acquire_pidfile(pidpath);
    if (pidfd < 0)
        return 1;

    /* Kernel objects shared with other processes. */
    g_queue = ipc_queue_open(&g_cfg, 1);
    g_listen_fd = unix_listen(sockpath, 16);
    stats_attach(1);
    if (g_queue < 0 || g_listen_fd < 0 || make_fifo(fifopath) != 0 || pipe(g_selfpipe) != 0) {
        logmsg("startup failed: queue=%d socket=%d (%s)", g_queue, g_listen_fd, strerror(errno));
        return 1;
    }
    fcntl(g_listen_fd, F_SETFD, FD_CLOEXEC);
    fcntl(g_selfpipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(g_selfpipe[1], F_SETFD, FD_CLOEXEC);

    g_nworkers = g_cfg.workers;
    g_ds.started_ms = now_ms();
    rw_init(&g_ds_lock);
    barrier_init(&g_ready, g_nworkers + 1);
    if (bb_init(&g_buf, BUFFER_SLOTS) != 0) {
        logmsg("cannot create bounded buffer semaphores: %s", strerror(errno));
        return 1;
    }

    /* Block the control signals BEFORE creating threads: threads inherit the mask, so
     * the signals stay pending until the main thread collects them with sigwait(). */
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGHUP);
    sigaddset(&set, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &set, NULL);

    pthread_t workers[16], receiver, maint, control;
    for (long i = 0; i < g_nworkers; i++)
        pthread_create(&workers[i], NULL, worker_thread, (void *)(i + 1));
    barrier_wait(&g_ready);
    pthread_create(&receiver, NULL, receiver_thread, NULL);
    pthread_create(&control, NULL, control_thread, NULL);
    pthread_create(&maint, NULL, maintenance_thread, NULL);
    logmsg("started (pid %d, %d workers, interval %ds, payment timeout %d min)",
           (int)getpid(), g_nworkers, g_cfg.daemon_interval_sec, g_cfg.payment_timeout_min);

    for (;;) {
        int sig;
        if (sigwait(&set, &sig) != 0)
            continue;
        if (sig == SIGHUP) {
            Config fresh;
            if (config_load(&fresh) == 0) {
                pthread_mutex_lock(&g_cfg_lock);
                fresh.workers = g_cfg.workers;   /* thread count is fixed at start-up */
                g_cfg = fresh;
                pthread_mutex_unlock(&g_cfg_lock);
                log_set_max_bytes((long long)fresh.log_max_kb * 1024);
                logmsg("configuration reloaded (SIGHUP)");
            } else {
                logmsg("SIGHUP: config unreadable, keeping old settings");
            }
        } else if (sig == SIGUSR1) {
            logmsg("SIGUSR1: running maintenance now");
            wake_maintenance();
        } else {
            break;   /* SIGTERM / SIGINT */
        }
    }

    logmsg("stopping (signal received), draining threads");
    __atomic_store_n(&g_stop, 1, __ATOMIC_SEQ_CST);
    wake_maintenance();
    EventMsg bye = { .mtype = MSG_TYPE_EVENT, .kind = EV_SHUTDOWN, .sender_pid = (int)getpid() };
    msgsnd(g_queue, &bye, EVENT_PAYLOAD, 0);       /* wakes the receiver out of msgrcv() */
    if (write(g_selfpipe[1], "x", 1) != 1) { /* control thread also exits on poll error */ }

    pthread_join(receiver, NULL);
    for (int i = 0; i < g_nworkers; i++)
        pthread_join(workers[i], NULL);
    pthread_join(control, NULL);
    pthread_join(maint, NULL);

    msgctl(g_queue, IPC_RMID, NULL);   /* remove the queue: senders now fail fast */
    close(g_listen_fd);
    unlink(sockpath);
    unlink(fifopath);
    if (g_fifo_fd >= 0)
        close(g_fifo_fd);
    bb_destroy(&g_buf);
    logmsg("stopped cleanly");
    unlink(pidpath);
    close(pidfd);
    mysql_library_end();
    return 0;
}
