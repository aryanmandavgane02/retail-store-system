#include "ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/msg.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void ipc_path(const Config *c, const char *name, char *out, size_t n)
{
    snprintf(out, n, "%s/%s", c->run_dir, name);
}

/* ======================= SysV message queue ======================= */

const char *event_name(int kind)
{
    static const char *names[EV__COUNT] = {
        "?", "ORDER_PLACED", "ORDER_PAID", "ORDER_CANCELLED", "ORDER_STATUS",
        "STOCK_CHANGED", "PRODUCT_SAVED", "ACCOUNT_LOCKED", "SHUTDOWN",
    };
    return (kind > 0 && kind < EV__COUNT) ? names[kind] : "?";
}

int ipc_queue_open(const Config *c, int create)
{
    /* ftok() turns a path + project id into a System V IPC key; every process that
     * uses the same RUN_DIR therefore finds the same queue. */
    key_t key = ftok(c->run_dir, 'Q');
    if (key == (key_t)-1)
        return -1;
    return msgget(key, create ? (IPC_CREAT | 0660) : 0);
}

int ipc_event_send(const Config *c, int kind, long long id, const char *text)
{
    int q = ipc_queue_open(c, 0);
    EventMsg m;
    memset(&m, 0, sizeof m);
    m.mtype = MSG_TYPE_EVENT;
    m.kind = kind;
    m.sender_pid = (int)getpid();
    m.id = id;
    m.sent_at_ms = now_ms();
    snprintf(m.text, sizeof m.text, "%s", text ? text : "");

    /* IPC_NOWAIT: if the queue is full, fail with EAGAIN instead of blocking the request. */
    int rc = (q >= 0 && msgsnd(q, &m, EVENT_PAYLOAD, IPC_NOWAIT) == 0) ? 0 : -1;
    if (rc == 0)
        STATS_UPDATE(s->events_sent++);
    else
        STATS_UPDATE(s->events_dropped++);
    return rc;
}

/* ======================= POSIX shared memory ======================= */

static LiveStats *g_stats;
static sem_t *g_stats_sem = SEM_FAILED;
static sem_t *g_heavy_sem = SEM_FAILED;
static int g_heavy_held;

static sem_t *stats_sem(void)
{
    if (g_stats_sem == SEM_FAILED)   /* binary semaphore: initial value 1 */
        g_stats_sem = sem_open(RS_SEM_STATS, O_CREAT, 0660, 1);
    return g_stats_sem;
}

int stats_lock(void)
{
    sem_t *s = stats_sem();
    if (s == SEM_FAILED)
        return -1;
    while (sem_wait(s) != 0)   /* P(): enter the critical section */
        if (errno != EINTR)
            return -1;
    return 0;
}

void stats_unlock(void)
{
    if (g_stats_sem != SEM_FAILED)
        sem_post(g_stats_sem);
}

LiveStats *stats_attach(int writable)
{
    if (g_stats)
        return g_stats;
    /* 1. create/open  2. set size  3. map into our address space (as in the lecture) */
    int fd = shm_open(RS_SHM_NAME, writable ? (O_RDWR | O_CREAT) : O_RDONLY, 0660);
    if (fd < 0)
        return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return NULL;
    }
    if (st.st_size == 0 && writable) {
        /* Two processes may race to size a new segment; macOS only allows one
         * ftruncate, so re-check the size if ours fails. */
        if (ftruncate(fd, sizeof(LiveStats)) != 0 && (fstat(fd, &st) != 0 || st.st_size == 0)) {
            close(fd);
            return NULL;
        }
        fstat(fd, &st);
    }
    if ((size_t)st.st_size < sizeof(LiveStats)) {   /* left over from an older version */
        close(fd);
        return NULL;
    }
    void *p = mmap(NULL, sizeof(LiveStats), writable ? (PROT_READ | PROT_WRITE) : PROT_READ,
                   MAP_SHARED, fd, 0);
    close(fd);   /* the mapping stays valid after the descriptor is closed */
    if (p == MAP_FAILED)
        return NULL;
    g_stats = p;
    if (writable && g_stats->magic != STATS_MAGIC && stats_lock() == 0) {
        if (g_stats->magic != STATS_MAGIC) {   /* fresh, zero-filled segment */
            g_stats->magic = STATS_MAGIC;
            g_stats->size = sizeof(LiveStats);
            g_stats->created_at = now_ms();
        }
        stats_unlock();
    }
    return g_stats;
}

/* ======================= counting semaphore ======================= */

void heavy_acquire(const Config *c)
{
    if (g_heavy_held)
        return;
    if (g_heavy_sem == SEM_FAILED)
        g_heavy_sem = sem_open(RS_SEM_HEAVY, O_CREAT, 0660, (unsigned)c->heavy_slots);
    if (g_heavy_sem == SEM_FAILED)
        return;   /* semaphores unavailable: do not block the store */

    long long t0 = now_ms();
    while (sem_wait(g_heavy_sem) != 0)   /* P(): sleeps while all slots are taken */
        if (errno != EINTR)
            return;
    int waited = now_ms() - t0 > 5;      /* we were put to sleep: all slots were busy */
    g_heavy_held = 1;
    STATS_UPDATE({
        s->heavy_in_use++;
        if (s->heavy_in_use > s->heavy_peak) s->heavy_peak = s->heavy_in_use;
        if (waited) s->heavy_waits++;
    });
}

void heavy_release(void)
{
    if (!g_heavy_held)
        return;
    g_heavy_held = 0;
    STATS_UPDATE(if (s->heavy_in_use > 0) s->heavy_in_use--);
    sem_post(g_heavy_sem);   /* V(): give the slot back */
}

void ipc_unlink_all(const Config *c)
{
    shm_unlink(RS_SHM_NAME);
    sem_unlink(RS_SEM_STATS);
    sem_unlink(RS_SEM_HEAVY);
    int q = ipc_queue_open(c, 0);
    if (q >= 0)
        msgctl(q, IPC_RMID, NULL);
}

/* ======================= Unix domain sockets ======================= */

/* Fills addr; if the path does not fit in sun_path, chdir()s into its directory first
 * and stores *saved_cwd so the caller can return. */
static int prepare_addr(const char *path, struct sockaddr_un *addr, int *saved_cwd)
{
    memset(addr, 0, sizeof *addr);
    addr->sun_family = AF_UNIX;
    *saved_cwd = -1;
    if (strlen(path) < sizeof addr->sun_path) {
        snprintf(addr->sun_path, sizeof addr->sun_path, "%s", path);
        return 0;
    }
    char dir[512], base[512];
    snprintf(dir, sizeof dir, "%s", path);
    snprintf(base, sizeof base, "%s", path);
    *saved_cwd = open(".", O_RDONLY | O_CLOEXEC);
    if (*saved_cwd < 0 || chdir(dirname(dir)) != 0)
        return -1;
    snprintf(addr->sun_path, sizeof addr->sun_path, "%s", basename(base));
    return 0;
}

static void restore_cwd(int saved)
{
    if (saved >= 0) {
        if (fchdir(saved) != 0) { /* nothing sensible to do */ }
        close(saved);
    }
}

int unix_listen(const char *path, int backlog)
{
    struct sockaddr_un addr;
    int saved;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    if (prepare_addr(path, &addr, &saved) != 0) {
        restore_cwd(saved);
        close(fd);
        return -1;
    }
    unlink(addr.sun_path);   /* stale socket from a crashed run */
    int rc = bind(fd, (struct sockaddr *)&addr, sizeof addr);
    if (rc == 0)
        chmod(addr.sun_path, 0660);
    restore_cwd(saved);
    if (rc != 0 || listen(fd, backlog) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int unix_connect(const char *path, int timeout_ms)
{
    struct sockaddr_un addr;
    int saved;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    int rc = prepare_addr(path, &addr, &saved);
    if (rc == 0)
        rc = connect(fd, (struct sockaddr *)&addr, sizeof addr);
    restore_cwd(saved);
    if (rc != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int daemon_request(const Config *c, const char *cmd, char *out, size_t n)
{
    char path[512];
    ipc_path(c, RS_SOCKET, path, sizeof path);
    int fd = unix_connect(path, 2000);
    if (fd < 0)
        return -1;
    char line[128];
    int len = snprintf(line, sizeof line, "%s\n", cmd);
    if (write(fd, line, (size_t)len) != len) {
        close(fd);
        return -1;
    }
    size_t got = 0;
    ssize_t r;
    while (got < n - 1 && (r = read(fd, out + got, n - 1 - got)) > 0)
        got += (size_t)r;
    out[got] = '\0';
    close(fd);
    return got > 0 ? 0 : -1;
}
