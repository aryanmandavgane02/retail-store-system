/* config.h - runtime configuration shared by the CGI, the daemon and the CLI.
 *
 * Read from a KEY=VALUE file (default /etc/retailstore/retailstore.conf, or the
 * path in $RS_CONFIG). Any key can be overridden by an environment variable
 * named RS_<KEY>, e.g. RS_DB_PASS.
 */
#ifndef RS_CONFIG_H
#define RS_CONFIG_H

#define RS_DEFAULT_CONFIG "/etc/retailstore/retailstore.conf"

typedef struct {
    char db_host[128];
    int  db_port;
    char db_user[64];
    char db_pass[128];
    char db_name[64];
    char db_socket[256];        /* optional unix socket path */
    char log_dir[256];          /* audit.log and retailstored.log go here */
    char report_dir[256];       /* CSV snapshots written by the daemon */
    char run_dir[256];          /* pid file, control socket, event FIFO; also the SysV IPC key path */
    int  session_hours;         /* login lifetime */
    int  payment_timeout_min;   /* unpaid orders are auto-cancelled after this */
    int  daemon_interval_sec;   /* how often the daemon runs its checks */
    int  cookie_secure;         /* 1 = add the Secure flag (when served over HTTPS) */
    int  workers;               /* daemon consumer threads */
    int  heavy_slots;           /* counting semaphore: concurrent CPU-heavy requests allowed */
    int  report_keep_days;      /* daemon deletes dated reports older than this */
    int  log_max_kb;            /* log files are rotated (renamed to .1) above this size */
} Config;

/* Loads defaults, then the file, then environment overrides.
 * Returns 0 on success, -1 if the file exists but could not be read. */
int config_load(Config *c);

#endif
