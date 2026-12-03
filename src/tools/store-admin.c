/* store-admin - command-line administration for the Online Retail Store.
 *
 *   store-admin create-admin <email> <name>   create an administrator account
 *   store-admin reset-password <email>        set a new password for any user
 *   store-admin list-users                    list all accounts
 *   store-admin summary                       print a sales / inventory summary
 *   store-admin low-stock                     list products at or below reorder level
 *
 *   Talking to the running daemon and the other processes (no database needed):
 *   store-admin status                        daemon status over its Unix domain socket
 *   store-admin run                           ask the daemon (socket) to run maintenance now
 *   store-admin signal <reload|run|stop>      send SIGHUP / SIGUSR1 / SIGTERM with kill(2)
 *   store-admin watch                         live event feed read from the daemon's FIFO
 *   store-admin live                          web-server counters from POSIX shared memory
 *   store-admin reports                       report files with inode, link count, size (stat)
 *   store-admin ipc-reset                     remove shared memory, semaphores, message queue
 *
 * Passwords are read from the terminal with echo disabled (termios), or from
 * $RS_NEW_PASSWORD for scripted installs. Admin accounts can only be created
 * here, never through the web API.
 */
#include "../common/config.h"
#include "../common/db.h"
#include "../common/ipc.h"
#include "../common/security.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static DB db;

static int read_secret(const char *prompt, char *out, size_t n)
{
    struct termios old, quiet;
    int tty = isatty(STDIN_FILENO);
    fputs(prompt, stderr);
    if (tty) {
        tcgetattr(STDIN_FILENO, &old);
        quiet = old;
        quiet.c_lflag &= (tcflag_t)~ECHO;
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
    }
    char *r = fgets(out, (int)n, stdin);
    if (tty) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &old);
        fputc('\n', stderr);
    }
    if (!r)
        return -1;
    out[strcspn(out, "\r\n")] = '\0';
    return 0;
}

static int get_new_password(char *pw, size_t n)
{
    const char *env = getenv("RS_NEW_PASSWORD");
    if (env) {
        snprintf(pw, n, "%s", env);
    } else {
        char again[256];
        if (read_secret("New password: ", pw, n) != 0 ||
            read_secret("Repeat password: ", again, sizeof again) != 0)
            return -1;
        if (strcmp(pw, again) != 0) {
            fprintf(stderr, "Passwords do not match.\n");
            return -1;
        }
    }
    if (!password_acceptable(pw)) {
        fprintf(stderr, "Password needs 8+ characters with at least one letter and one digit.\n");
        return -1;
    }
    return 0;
}

static void lower(char *s)
{
    for (; *s; s++)
        *s = (char)tolower((unsigned char)*s);
}

static int create_admin(const char *email_in, const char *name)
{
    char email[200], pw[256], hash[RS_HASH_MAX];
    snprintf(email, sizeof email, "%s", email_in);
    lower(email);
    if (!strchr(email, '@') || strlen(name) < 2) {
        fprintf(stderr, "Give a valid email and a name.\n");
        return 1;
    }
    if (get_new_password(pw, sizeof pw) != 0 || password_hash(pw, hash) != 0)
        return 1;
    if (db_exec(&db, "INSERT INTO users (role, name, email, password_hash) VALUES ('admin', ?, ?, ?)",
                "sss", name, email, hash) < 0) {
        if (mysql_errno(db.conn) == 1062)
            fprintf(stderr, "A user with email %s already exists.\n", email);
        else
            fprintf(stderr, "Database error: %s\n", db.err);
        return 1;
    }
    printf("Admin account created: %s (id %lld)\n", email, db_last_id(&db));
    return 0;
}

static int reset_password(const char *email_in)
{
    char email[200], pw[256], hash[RS_HASH_MAX];
    snprintf(email, sizeof email, "%s", email_in);
    lower(email);
    if (db_scalar(&db, 0, "SELECT COUNT(*) FROM users WHERE email=?", "s", email) == 0) {
        fprintf(stderr, "No user with email %s.\n", email);
        return 1;
    }
    if (get_new_password(pw, sizeof pw) != 0 || password_hash(pw, hash) != 0)
        return 1;
    long long uid = db_scalar(&db, 0, "SELECT id FROM users WHERE email=?", "s", email);
    if (db_exec(&db, "UPDATE users SET password_hash=?, failed_logins=0, locked_until=NULL WHERE id=?",
                "sl", hash, uid) < 0 ||
        db_exec(&db, "DELETE FROM sessions WHERE user_id=?", "l", uid) < 0) {
        fprintf(stderr, "Database error: %s\n", db.err);
        return 1;
    }
    printf("Password updated for %s; all their sessions were signed out.\n", email);
    return 0;
}

static int print_table(const char *sql)
{
    MYSQL_RES *res = db_query(&db, sql, "");
    if (!res) {
        fprintf(stderr, "Database error: %s\n", db.err);
        return 1;
    }
    unsigned n = mysql_num_fields(res);
    MYSQL_FIELD *f = mysql_fetch_fields(res);
    for (unsigned i = 0; i < n; i++)
        printf("%-22s", f[i].name);
    putchar('\n');
    for (unsigned i = 0; i < n; i++)
        printf("%-22s", "--------------------");
    putchar('\n');
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(res))) {
        for (unsigned i = 0; i < n; i++)
            printf("%-22.21s", row[i] ? row[i] : "NULL");
        putchar('\n');
    }
    mysql_free_result(res);
    return 0;
}

static int summary(void)
{
    struct { const char *label, *sql; int money; } q[] = {
        { "Revenue (all time)", "SELECT COALESCE(SUM(total_cents),0) FROM orders WHERE status IN ('PAID','PROCESSING','SHIPPED','DELIVERED')", 1 },
        { "Revenue (today)",    "SELECT COALESCE(SUM(total_cents),0) FROM orders WHERE status IN ('PAID','PROCESSING','SHIPPED','DELIVERED') AND paid_at >= CURDATE()", 1 },
        { "Orders (all)",       "SELECT COUNT(*) FROM orders", 0 },
        { "Awaiting payment",   "SELECT COUNT(*) FROM orders WHERE status='PENDING_PAYMENT'", 0 },
        { "To fulfil",          "SELECT COUNT(*) FROM orders WHERE status IN ('PAID','PROCESSING')", 0 },
        { "Customers",          "SELECT COUNT(*) FROM users WHERE role='customer'", 0 },
        { "Active products",    "SELECT COUNT(*) FROM products WHERE active=1", 0 },
        { "Low-stock products", "SELECT COUNT(*) FROM products WHERE active=1 AND stock <= reorder_level", 0 },
        { "Stock value",        "SELECT COALESCE(SUM(stock*price_cents),0) FROM products WHERE active=1", 1 },
    };
    puts("Online Retail Store - summary\n");
    for (size_t i = 0; i < sizeof q / sizeof q[0]; i++) {
        long long v = db_scalar(&db, -1, q[i].sql, "");
        if (q[i].money)
            printf("  %-20s Rs %lld.%02lld\n", q[i].label, v / 100, v % 100);
        else
            printf("  %-20s %lld\n", q[i].label, v);
    }
    return 0;
}

/* ---------------- process / IPC commands ---------------- */

/* Reads the daemon's PID from its pid file and checks it is alive with kill(pid, 0). */
static pid_t daemon_pid(const Config *c)
{
    char path[512], buf[32] = {0};
    ipc_path(c, RS_PIDFILE, path, sizeof path);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    ssize_t r = read(fd, buf, sizeof buf - 1);
    close(fd);
    pid_t pid = r > 0 ? (pid_t)atoi(buf) : -1;
    if (pid <= 0 || kill(pid, 0) != 0)   /* signal 0: permission/existence check only */
        return -1;
    return pid;
}

static int cmd_signal(const Config *c, const char *what)
{
    int sig = strcmp(what, "reload") == 0 ? SIGHUP : strcmp(what, "run") == 0 ? SIGUSR1
            : strcmp(what, "stop") == 0 ? SIGTERM : 0;
    if (!sig) {
        fprintf(stderr, "signal must be reload, run or stop\n");
        return 2;
    }
    pid_t pid = daemon_pid(c);
    if (pid < 0) {
        fprintf(stderr, "retailstored is not running\n");
        return 1;
    }
    if (kill(pid, sig) != 0) {
        fprintf(stderr, "kill(%d): %s\n", (int)pid, strerror(errno));
        return 1;
    }
    printf("sent %s to retailstored (pid %d)\n", strsignal(sig), (int)pid);
    return 0;
}

static int cmd_socket(const Config *c, const char *cmd)
{
    static char reply[8192];
    if (daemon_request(c, cmd, reply, sizeof reply) != 0) {
        fprintf(stderr, "cannot reach retailstored on its socket (is it running?)\n");
        return 1;
    }
    fputs(reply, stdout);
    return 0;
}

/* Reads the daemon's event FIFO. Opening a FIFO for reading normally blocks until a
 * writer appears, and read() returns EOF whenever the last writer closes. So: open
 * non-blocking, also open a write end ourselves (so EOF never happens), then switch the
 * read end back to blocking with fcntl(F_SETFL). */
static int cmd_watch(const Config *c)
{
    char path[512];
    ipc_path(c, RS_FIFO, path, sizeof path);
    int rfd = open(path, O_RDONLY | O_NONBLOCK);
    if (rfd < 0) {
        fprintf(stderr, "cannot open %s: %s (is retailstored running?)\n", path, strerror(errno));
        return 1;
    }
    int keep_open = open(path, O_WRONLY);
    int fl = fcntl(rfd, F_GETFL);
    fcntl(rfd, F_SETFL, fl & ~O_NONBLOCK);
    fprintf(stderr, "Watching store events (Ctrl-C to stop)...\n");
    char buf[4096];
    ssize_t n;
    while ((n = read(rfd, buf, sizeof buf - 1)) > 0) {
        /* lines start with a millisecond timestamp: show it as a clock time */
        buf[n] = '\0';
        char *save = NULL;
        for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            long long ms = atoll(line);
            time_t t = (time_t)(ms / 1000);
            struct tm tm;
            localtime_r(&t, &tm);
            char hms[16];
            strftime(hms, sizeof hms, "%H:%M:%S", &tm);
            const char *rest = strchr(line, ' ');
            printf("%s  %s\n", hms, rest ? rest + 1 : line);
            fflush(stdout);
        }
    }
    close(keep_open);
    close(rfd);
    return 0;
}

static int cmd_live(void)
{
    LiveStats *s = stats_attach(0);   /* read-only mapping */
    if (!s || s->magic != STATS_MAGIC) {
        fprintf(stderr, "no shared statistics yet (no request has been served)\n");
        return 1;
    }
    printf("Web server (all api.cgi processes, from shared memory %s)\n", RS_SHM_NAME);
    printf("  requests          %lld  (2xx %lld, 4xx %lld, 5xx %lld), avg %lld ms\n", s->requests,
           s->status_2xx, s->status_4xx, s->status_5xx, s->requests ? s->total_ms / s->requests : 0);
    printf("  in flight         %d now, peak %d\n", s->in_flight, s->peak_in_flight);
    printf("  logins            %lld ok, %lld failed\n", s->logins_ok, s->logins_failed);
    printf("  orders / payments %lld placed, %lld paid, %lld declined\n", s->orders_placed,
           s->payments_ok, s->payments_declined);
    printf("  events to daemon  %lld sent, %lld dropped\n", s->events_sent, s->events_dropped);
    printf("  heavy semaphore   %d in use, peak %d, %lld had to wait\n", s->heavy_in_use,
           s->heavy_peak, s->heavy_waits);
    puts("  recent requests:");
    for (int i = 1; i <= STATS_RECENT; i++) {
        RecentRequest *r = &s->recent[(s->recent_next - i + STATS_RECENT) % STATS_RECENT];
        if (r->at_ms)
            printf("    pid %-6d %-6s %-32s %d  %d ms\n", r->pid, r->method, r->path, r->status, r->ms);
    }
    return 0;
}

static int cmd_reports(const Config *c)
{
    DIR *d = opendir(c->report_dir);
    if (!d) {
        fprintf(stderr, "%s: %s\n", c->report_dir, strerror(errno));
        return 1;
    }
    printf("%-30s %-10s %5s %10s  %-16s %s\n", "name", "inode", "links", "bytes", "modified", "type");
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char path[600], when[32], target[300] = "";
        snprintf(path, sizeof path, "%s/%s", c->report_dir, e->d_name);
        struct stat st;
        if (lstat(path, &st) != 0)   /* lstat: describe a symlink itself, not its target */
            continue;
        strftime(when, sizeof when, "%Y-%m-%d %H:%M", localtime(&st.st_mtime));
        const char *type = S_ISLNK(st.st_mode) ? "symlink" : S_ISREG(st.st_mode) ? "file" : "other";
        if (S_ISLNK(st.st_mode)) {
            ssize_t n = readlink(path, target, sizeof target - 1);
            if (n > 0) target[n] = '\0';
        }
        printf("%-30s %-10llu %5u %10lld  %-16s %s%s%s\n", e->d_name, (unsigned long long)st.st_ino,
               (unsigned)st.st_nlink, (long long)st.st_size, when, type, *target ? " -> " : "", target);
    }
    closedir(d);
    return 0;
}

static void usage(void)
{
    fputs("usage: store-admin <command> [args]\n"
          "  create-admin <email> <name>   create an administrator\n"
          "  reset-password <email>        set a new password for a user\n"
          "  list-users                    list all accounts\n"
          "  summary                       sales and inventory summary\n"
          "  low-stock                     products at or below reorder level\n"
          "  status | run                  daemon status / run maintenance now (Unix socket)\n"
          "  signal <reload|run|stop>      send a signal to the daemon (kill)\n"
          "  watch                         live event feed from the daemon (FIFO)\n"
          "  live                          web-server counters (POSIX shared memory)\n"
          "  reports                       report files: inode, links, size (stat/readdir)\n"
          "  ipc-reset                     delete shared memory, semaphores and the message queue\n"
          "Password can be supplied via RS_NEW_PASSWORD for scripts.\n", stderr);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage();
        return 2;
    }
    Config cfg;
    if (config_load(&cfg) != 0) {
        fprintf(stderr, "Cannot read configuration file (try sudo, or set RS_CONFIG).\n");
        return 1;
    }
    const char *c0 = argv[1];
    if (strcmp(c0, "status") == 0)  return cmd_socket(&cfg, "STATUS");
    if (strcmp(c0, "run") == 0)     return cmd_socket(&cfg, "RUN");
    if (strcmp(c0, "watch") == 0)   return cmd_watch(&cfg);
    if (strcmp(c0, "live") == 0)    return cmd_live();
    if (strcmp(c0, "reports") == 0) return cmd_reports(&cfg);
    if (strcmp(c0, "signal") == 0 && argc == 3) return cmd_signal(&cfg, argv[2]);
    if (strcmp(c0, "ipc-reset") == 0) {
        if (daemon_pid(&cfg) > 0) {
            fprintf(stderr, "stop retailstored first\n");
            return 1;
        }
        ipc_unlink_all(&cfg);
        puts("removed shared memory, semaphores and message queue");
        return 0;
    }

    if (db_connect(&db, &cfg) != 0) {
        fprintf(stderr, "Cannot connect to MySQL: %s\n", db.err);
        return 1;
    }
    const char *cmd = argv[1];
    int rc;
    if (strcmp(cmd, "create-admin") == 0 && argc == 4)
        rc = create_admin(argv[2], argv[3]);
    else if (strcmp(cmd, "reset-password") == 0 && argc == 3)
        rc = reset_password(argv[2]);
    else if (strcmp(cmd, "list-users") == 0)
        rc = print_table("SELECT id, role, name, email, IF(active,'yes','no') AS active, "
                         "created_at, last_login_at FROM users ORDER BY id");
    else if (strcmp(cmd, "summary") == 0)
        rc = summary();
    else if (strcmp(cmd, "low-stock") == 0)
        rc = print_table("SELECT sku, name, stock, reorder_level FROM products "
                         "WHERE active=1 AND stock <= reorder_level ORDER BY stock");
    else {
        usage();
        rc = 2;
    }
    db_close(&db);
    return rc;
}
