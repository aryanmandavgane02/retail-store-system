/* ipc.h - inter-process communication between the CGI processes, the daemon and the CLI.
 *
 *   Mechanism (lecture: IPC)            Used for
 *   ---------------------------------   -----------------------------------------------------
 *   SysV message queue  msgget/msgsnd   CGI -> daemon business events (order placed, stock
 *                       msgrcv          changed, ...)
 *   POSIX shared memory shm_open +      live server statistics that every CGI process updates
 *                       ftruncate+mmap  and the admin dashboard / CLI read
 *   POSIX named semaphore  (binary)     mutual exclusion on that shared memory
 *   POSIX named semaphore  (counting)   at most HEAVY_SLOTS CPU-heavy requests at once
 *   Unix domain socket  socket/bind/    request/response control channel to the daemon
 *                       listen/accept   (status, run-now) used by the CLI and the API
 *   FIFO (named pipe)   mkfifo          one-way live event feed: daemon -> `store-admin watch`
 *
 * CGI processes are short-lived and are separate processes, not threads, so all of
 * these are kernel objects that outlive any single process.
 */
#ifndef RS_IPC_H
#define RS_IPC_H

#include <stddef.h>
#include <stdint.h>
#include "config.h"

/* ---------------- run-directory paths ---------------- */
void ipc_path(const Config *c, const char *name, char *out, size_t n);
#define RS_PIDFILE   "retailstored.pid"
#define RS_SOCKET    "retailstored.sock"
#define RS_FIFO      "events.fifo"

/* ---------------- message queue (CGI -> daemon) ---------------- */
enum {
    EV_ORDER_PLACED = 1, EV_ORDER_PAID, EV_ORDER_CANCELLED, EV_ORDER_STATUS,
    EV_STOCK_CHANGED, EV_PRODUCT_SAVED, EV_ACCOUNT_LOCKED, EV_SHUTDOWN, EV__COUNT
};
#define MSG_TYPE_EVENT  1L   /* every message has type 1; the daemon does msgrcv(..., 1, 0) */

typedef struct {
    long      mtype;         /* required first field: message type (always 1) */
    int       kind;          /* EV_* */
    int       sender_pid;
    long long id;            /* order id or product id */
    long long sent_at_ms;
    char      text[48];
} EventMsg;
#define EVENT_PAYLOAD (sizeof(EventMsg) - sizeof(long))

const char *event_name(int kind);
/* Key derived with ftok(RUN_DIR, 'Q'); create=1 only in the daemon. -1 if absent. */
int  ipc_queue_open(const Config *c, int create);
/* Non-blocking send (IPC_NOWAIT) so a web request never waits for the daemon.
 * Returns 0 if queued, -1 if the daemon is not running or the queue is full. */
int  ipc_event_send(const Config *c, int kind, long long id, const char *text);

/* ---------------- shared memory statistics ---------------- */
#define RS_SHM_NAME     "/rs.stats"
#define RS_SEM_STATS    "/rs.statslock"
#define RS_SEM_HEAVY    "/rs.heavy"
#define STATS_MAGIC     0x52535354u
#define STATS_RECENT    16

typedef struct {
    long long at_ms;
    int       pid;
    int       status;
    int       ms;
    char      method[8];
    char      path[48];
} RecentRequest;

typedef struct {
    uint32_t  magic;
    uint32_t  size;
    long long created_at;
    long long requests, status_2xx, status_4xx, status_5xx, total_ms;
    long long logins_ok, logins_failed, orders_placed, payments_ok, payments_declined;
    long long events_sent, events_dropped;
    long long heavy_waits;
    int       in_flight, peak_in_flight;
    int       heavy_in_use, heavy_peak;
    int       recent_next;
    RecentRequest recent[STATS_RECENT];
} LiveStats;

/* Maps the segment (creating and sizing it if needed). NULL if unavailable. */
LiveStats *stats_attach(int writable);
/* Binary semaphore around the segment (sem_wait / sem_post). The critical section is
 * only a few memory writes, so holders release it almost immediately. */
int  stats_lock(void);
void stats_unlock(void);
/* Runs `stmt` with `s` bound to the locked segment. */
#define STATS_UPDATE(stmt) do { LiveStats *s = stats_attach(1); \
    if (s && stats_lock() == 0) { stmt; stats_unlock(); } } while (0)

/* Counting semaphore for CPU-heavy work (PBKDF2, CSV export): sem_wait() blocks
 * until one of the HEAVY_SLOTS slots is free. */
void heavy_acquire(const Config *c);
void heavy_release(void);

/* Removes the shared memory and semaphores (store-admin ipc-reset). */
void ipc_unlink_all(const Config *c);

/* ---------------- Unix domain sockets ---------------- */
/* sun_path is ~104 bytes; longer paths are handled by binding/connecting relative
 * to the socket's directory. Not thread-safe (uses chdir); call before starting threads. */
int  unix_listen(const char *path, int backlog);
int  unix_connect(const char *path, int timeout_ms);
/* Connects to the daemon, sends cmd, reads the whole reply into out. 0 on success. */
int  daemon_request(const Config *c, const char *cmd, char *out, size_t n);

long long now_ms(void);

#endif
