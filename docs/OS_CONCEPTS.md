# Operating-System Concepts in This Project

This document maps the topics of the four OS lectures (**Processes**, **Memory**, **Files, Directories
& Filesystems**, **IPC, Concurrency, Coordination & Communication**) to the code. Each concept has a real
job in the store. For each one it says **what** is used, **where** (file and function), **why** it is
needed, and **how to see it** running.

## The big picture

```
                          ┌──────────────────────── Apache ────────────────────────┐
  browser ──HTTP──►       │  fork() + exec("api.cgi") for every request            │
                          │  request = environment variables + stdin               │
                          └──────┬──────────────────────────┬──────────────────────┘
                                 │ many short-lived api.cgi processes
       ┌─────────────────────────┼─────────────────────────┼──────────────────────────┐
       │ POSIX shared memory     │ SysV message queue      │ counting semaphore       │
       │ /rs.stats (mmap)        │ msgsnd(IPC_NOWAIT)      │ /rs.heavy (HEAVY_SLOTS)  │
       │ + binary semaphore      │ (all messages type 1)   │ limits PBKDF2 + exports  │
       └─────────────────────────┼─────────────────────────┴──────────────────────────┘
                                 ▼
  retailstored (daemon: double fork + setsid; flock-ed PID file)
  ├── main thread ........ sigwait(): SIGTERM/SIGINT stop, SIGHUP reload, SIGUSR1 run now
  ├── receiver thread .... msgrcv()  ──PRODUCER──►  bounded buffer (empty_slot / filled_slot
  ├── worker threads ×N .. CONSUMERS ◄──────────────  semaphores + mutex)
  │                          real-time stock alerts (mutex-protected critical section),
  │                          notifications, FIFO publish, stats (readers-writers lock)
  ├── control thread ..... Unix domain socket server (poll + accept), self-pipe for shutdown
  └── maintenance thread . pthread_cond_timedwait() timer; pipe() + fork() + exec() report worker
                              └── report worker process: nice(10); hard link, symlink,
                                  O_CREAT|O_EXCL lock file, opendir/readdir/stat/unlink,
                                  pipe + fork + dup2 + execvp("gzip") pipeline

  store-admin (CLI): kill() signals, socket client, FIFO reader, shared-memory reader,
                     stat()/readdir() report listing, termios password input
```

---

## 1. Processes (lecture: Processes)

| Concept | Where | What it does here |
|---|---|---|
| **fork() + exec()** (by Apache) | `src/cgi/main.c`, `src/cgi/cgi.c cgi_parse` | Apache forks and execs `api.cgi` for each HTTP request. The request arrives as **environment variables** (`REQUEST_METHOD`, `PATH_INFO`, `HTTP_COOKIE`, …) and **stdin** (`read()` loop in `cgi_parse`); the response is whatever the process writes to **stdout**. One crashing request cannot affect another. |
| **fork() + exec() (ours)** | `src/daemon/retailstored.c spawn_report_worker` | The daemon forks and `execl()`s itself as `retailstored -R` to build reports in a separate process. Because the daemon is **multithreaded**, the child only calls async-signal-safe functions between `fork()` and `exec()` (`dup2`, `close`, `sigprocmask`, `execl`, `_exit`). |
| **exec family: execvp** | `retailstored.c write_sales_gz` | Runs `gzip` found through `$PATH`, like a shell does. |
| **wait / waitpid, exit status, zombies** | `spawn_report_worker`, `write_sales_gz` | Every child is reaped with `waitpid()` (retried on `EINTR`), so no **zombie** is left. `WIFEXITED` / `WEXITSTATUS` / `WIFSIGNALED` / `WTERMSIG` decode how it ended, and failures are logged. |
| **A shell pipeline** | `write_sales_gz` | `report | gzip -c > sales-DATE.csv.gz` built by hand: `pipe()`, `fork()`, `dup2()` the read end onto gzip's stdin and the file onto its stdout, `execvp()`. The parent writes rows into the pipe, then `fclose()` gives gzip its EOF. |
| **Daemon process** | `retailstored.c daemonize` | Double `fork()`; `setsid()` gives a new session with no controlling terminal; `umask()`; `chdir("/")`; fds 0–2 redirected to `/dev/null` with `dup2()`. The process ends up as a child of PID 1. |
| **Signals: kill()** | `src/tools/store-admin.c cmd_signal`, `daemon_pid` | `store-admin signal reload|run|stop` sends SIGHUP / SIGUSR1 / SIGTERM; `kill(pid, 0)` checks that a PID is alive. |
| **Signals: masks and sigwait()** | `retailstored.c main` | Signals are **blocked before threads are created** (threads inherit the mask), and the main thread takes them synchronously with `sigwait()`, so no code runs in an asynchronous signal handler. The mask is **inherited across exec**, so the report child resets it before `execl()`. `SIGPIPE` is ignored, so a vanished reader gives `EPIPE` instead of killing the daemon. |
| **Scheduling priority: nice()** | `retailstored.c report_worker_main` | The report worker calls `nice(10)`: under CFS it gets a smaller share of CPU (larger vruntime weight), so reports never slow down web requests. |
| **Process groups / sessions** | `daemonize` | `setsid()` makes the daemon leader of a new session and process group. |

**See it:** `ps -o pid,ppid,pgid,sess,nice,command -C retailstored` (PPID 1), the report worker with
`NI 10` while it runs, and `retailstored.log` lines like `report worker 51082: inventory_rows=12 …`.

## 2. Memory (lecture: Memory)

| Concept | Where | What it does here |
|---|---|---|
| **mmap() / shared mapping** | `src/common/ipc.c stats_attach` | The shared-memory statistics segment is mapped with `mmap(..., MAP_SHARED, fd, 0)` into every `api.cgi` process, the CLI (read-only, `PROT_READ`) and the daemon. All of them see the same physical pages. |
| **Separate address spaces** | whole design | CGI processes do not share memory by default (each `fork()`/`exec()` builds a new address space), which is *why* we need explicit IPC: shared memory, queues, sockets. |
| **Copy-on-write fork()** | `spawn_report_worker` | After `fork()` the child shares the daemon's pages copy-on-write until `exec()` replaces its address space. That makes the fork cheap even though the daemon holds buffers and connections. |
| **Heap: malloc / realloc** | `src/common/buf.c` | Growable buffers double their capacity (`realloc`) to build SQL, JSON and CSV in amortised O(1) per byte. |
| **Static vs stack** | `src/cgi/main.c` (`static Req req`) | The ~10 KB request struct is static, not on the stack. |

**See it:** `store-admin live` reads the same memory the web server writes.
On Linux, `ls -l /dev/shm/` shows `rs.stats`.

## 3. Files, directories and filesystems (lecture: Files)

| Concept | Where | What it does here |
|---|---|---|
| **File descriptors, open/read/write/close** | everywhere; `logger.c` | Logs are written with one `write()` on an `O_APPEND` descriptor, so the kernel positions every append at the end of the file. |
| **flock() advisory locking** | `src/common/logger.c open_locked` | Dozens of CGI processes and the daemon append to the same logs; an exclusive `flock()` around each line keeps lines from interleaving. |
| **flock() on the PID file** | `retailstored.c acquire_pidfile` | `flock(fd, LOCK_EX \| LOCK_NB)`: a second daemon fails at once (`LOCK_NB` = don't wait) and prints the PID the first one wrote. The kernel releases the lock if the daemon dies, so a stale file never blocks a restart. |
| **open(O_CREAT \| O_EXCL) as a lock** | `retailstored.c report_worker_main` | Only one process may generate a day's sales report: creating the lock file is atomic (everyone else gets `EEXIST`). Lock files older than 10 minutes from a crashed worker are removed. This is the lecture's `files_as_a_lock.c` idea. |
| **Inodes, stat vs fstat** | `logger.c open_locked`, `log_line` | **Log rotation**: when a log exceeds `LOG_MAX_KB` it is `rename()`d to `.1`. A process that opened the file just before the rename holds a descriptor to the *old inode*. After locking it compares `fstat(fd).st_ino` with `stat(path).st_ino` and reopens if they differ. |
| **Hard links (link)** | `retailstored.c report_worker_main` | The daily archive `inventory-YYYY-MM-DD.csv` is a hard link to `inventory-latest.csv`: a second directory entry for the **same inode**, with link count 2 and no data copied. When `latest` is replaced the next day (new inode via `rename`), the dated name still points at the old data. |
| **Symbolic links (symlink, readlink, lstat)** | `retailstored.c swap_symlink`, `store-admin.c cmd_reports` | `sales-latest.csv.gz` → newest report. It is swapped **atomically** by creating a temporary symlink and `rename()`ing it over the old one. `store-admin reports` uses `lstat()` + `readlink()` to show it. |
| **Directories: opendir / readdir** | `retailstored.c cleanup_reports`, `cmd_reports` | Retention clean-up walks the report directory, `lstat()`s each dated file and `unlink()`s those older than `REPORT_KEEP_DAYS`. |
| **lseek()** | `logger.c tail_lines` | The admin "System" page shows the last N audit-log lines: `lseek(fd, 0, SEEK_END)` for the size, then read 4 KiB blocks **backwards** until N newlines are found. The cost does not depend on the log's size. |
| **Atomic replace: write temp → fsync → rename** | `retailstored.c write_inventory`, `write_sales_gz` | Readers always see a complete old file or a complete new file, never a half-written one, even after a power cut (`fsync()` forces the data to disk before the `rename()`). |
| **dup2()** | `daemonize`, `spawn_report_worker`, `write_sales_gz` | Redirects stdin/stdout to `/dev/null`, a pipe, or a file, like a shell's `>` and `|`. |
| **fcntl(F_SETFD, FD_CLOEXEC) / O_CLOEXEC** | daemon start-up, `spawn_report_worker` | Descriptors that must not leak into exec'd children (listening socket, pipe read ends) are close-on-exec. |
| **fcntl(F_SETFL) / O_NONBLOCK** | `store-admin.c cmd_watch`, `fifo_publish` | Switches a FIFO between non-blocking and blocking mode (see FIFOs below). |
| **termios** | `store-admin.c read_secret` | Turns terminal echo off while an admin types a password. |

**See it:** `store-admin reports` prints inode numbers and link counts: `inventory-latest.csv` and
today's `inventory-…csv` show the **same inode** and `links 2`.

## 4. IPC, concurrency, coordination, communication (lecture: IPC)

### 4.1 Threads

`retailstored` runs 3 + `WORKERS` threads created with `pthread_create()` and stopped with
`pthread_join()` (`retailstored.c` `main`). Each worker has its **own** MySQL connection and calls
`mysql_thread_init()`, because a connection must not be shared between threads without locking.

### 4.2 Producer–consumer with semaphores (bounded buffer)

`src/daemon/sync.c bb_put`, `bb_get`. This is exactly the lecture's solution:

```c
bb_put:  sem_wait(empty_slot);  lock(mutex); buf[free] = x; free = (free+1) % MAX; unlock(mutex);  sem_post(filled_slot);
bb_get:  sem_wait(filled_slot); lock(mutex); x = buf[used]; used = (used+1) % MAX; unlock(mutex);  sem_post(empty_slot);
```

* **Producer:** the receiver thread (`retailstored.c`) moves messages from the kernel queue into the buffer.
* **Consumers:** the worker threads (`retailstored.c`).
* `empty_slot` makes the producer sleep when the buffer is full (back-pressure); `filled_slot` makes
  consumers sleep when there is nothing to do (no busy waiting); the mutex protects `free` / `used`.
* **Shutdown with poison pills:** the receiver puts one `EV_SHUTDOWN` item per worker into the buffer,
  so every consumer wakes up and exits.
* Portability note: macOS does not implement unnamed semaphores (`sem_init`), so `private_sem()`
  (`sync.c`) creates named semaphores and `sem_unlink()`s them at once, which makes them effectively unnamed.

### 4.3 Mutex / critical section / race condition

`retailstored.c alert_check`. Two workers handling events for the same product could both see
"no open alert" and both insert one (check-then-act race). `g_alert_lock` makes the check and the
insert one **critical section**. The bounded buffer's mutex, the FIFO descriptor (`g_fifo_lock`) and the
configuration (`g_cfg_lock`, replaced on SIGHUP) are protected the same way.

### 4.4 Readers–writers

`sync.c rw_read_lock`, `rw_write_lock`. The daemon's statistics are **read** by many
control-socket clients (dashboard refreshes, `store-admin status`) and **written** by workers and the
maintenance thread. Readers may share; a writer needs exclusive access. The lock is **writer-preferring**
(new readers wait while a writer is waiting), so a busy dashboard cannot starve the workers. It is built as
a **monitor**: one mutex plus `can_read` / `can_write` condition variables, and `while` loops around every
`pthread_cond_wait()` because wake-ups can be spurious.

### 4.5 Condition variables and timed waits

`retailstored.c maintenance_thread` sleeps in `pthread_cond_timedwait()` until either the interval
expires or someone signals it (SIGUSR1, `store-admin run`, the dashboard's "Run maintenance now" button).

### 4.6 Barrier

`sync.c barrier_wait`, used in `worker_thread` and `main`. The daemon does not report "started" until every
worker has opened its database connection: all N workers plus the main thread meet at a barrier
(generation counter + condition variable).

### 4.7 Semaphores between processes (POSIX named semaphores)

| Semaphore | Type | Where | Purpose |
|---|---|---|---|
| `/rs.statslock` | binary (init 1) | `ipc.c stats_lock` | Mutual exclusion on the shared-memory segment across **processes**: `sem_wait()` before the update, `sem_post()` after. The critical section is only a few memory writes. |
| `/rs.heavy` | counting (init `HEAVY_SLOTS`) | `ipc.c heavy_acquire`, `heavy_release` | At most `HEAVY_SLOTS` processes may run PBKDF2 password hashing (login, register, password change) or CSV exports at once. `sem_wait()` puts the others to sleep until `sem_post()` frees a slot. This protects the CPU from a burst of logins. |

**Measured:** in the end-to-end tests, 12 simultaneous registrations with `HEAVY_SLOTS=2` gave
`heavy peak 2` with many requests having to wait: never more than two at once.

### 4.8 Shared memory (POSIX)

`ipc.c stats_attach` follows the lecture's steps: `shm_open()` → `ftruncate()` (only when new;
size 0 means "just created") → `mmap(MAP_SHARED)` → use → `close()` (the mapping stays). Every `api.cgi`
process updates the counters in `main.c stats_end`: requests, status classes, in-flight count and peak,
logins, orders, payments, events, and a ring buffer of the last 16 requests with their PIDs.

### 4.9 Message queue (System V)

`ipc.c ipc_queue_open`, `ipc_event_send`, `retailstored.c receiver_thread`.

* Key from `ftok(RUN_DIR, 'Q')`, so all processes find the same queue.
* CGI processes `msgsnd(..., IPC_NOWAIT)`: if the daemon is down or the queue is full, the web request
  continues and the event is counted as dropped. The periodic sweep catches up later.
* Every message has `mtype = 1` and the receiver calls `msgrcv(q, &m, size, 1, 0)`, exactly as in the
  lecture example; it blocks until a message arrives.
* On clean shutdown the daemon sends itself a message to wake `msgrcv()`, then removes the queue with
  `msgctl(IPC_RMID)`.
* Why System V and not `mq_open`: POSIX message queues do not exist on macOS (the dev machine); the
  lecture covers both.

### 4.10 Pipes and FIFOs

| | Where | Purpose |
|---|---|---|
| **pipe()**: report result | `retailstored.c spawn_report_worker` | The child's stdout is `dup2()`ed onto the write end; the daemon reads its summary (`inventory_rows=12 snapshot=… inode=… links=2 …`) until EOF. |
| **pipe()**: gzip pipeline | `retailstored.c write_sales_gz` | CSV rows flow through a pipe into `gzip`. |
| **pipe()**: self-pipe trick | `retailstored.c control_thread` | The control thread blocks in `poll()` on the socket *and* a pipe; writing one byte to the pipe wakes it for shutdown. |
| **FIFO (named pipe)** | `retailstored.c make_fifo`, `fifo_publish`; `store-admin.c cmd_watch` | `RUN_DIR/events.fifo` carries a live event feed to `store-admin watch`. The daemon opens it `O_WRONLY|O_NONBLOCK`: with no reader the open fails with `ENXIO`, and a full pipe gives `EAGAIN`, so a slow or absent watcher never blocks the daemon. Each line is shorter than `PIPE_BUF`, so writes from several workers are **atomic** and never interleave. The reader opens non-blocking, also opens a write end itself (otherwise `read()` returns EOF whenever no writer is connected), then clears `O_NONBLOCK` with `fcntl(F_SETFL)`. |

### 4.11 Sockets (Unix domain)

`ipc.c unix_listen`, `unix_connect`, `daemon_request`; `retailstored.c control_thread`.
`socket(AF_UNIX, SOCK_STREAM)` → `bind()` → `listen()` → `accept()`. The daemon answers `PING`, `STATUS`,
`EVENTS` and `RUN`. Clients: `store-admin status|run`, and **api.cgi itself** (`h_admin.c
report_system`), so the admin dashboard shows the daemon's live state. The socket file is mode 0660.
`SO_RCVTIMEO` stops a stuck client from blocking the server. Paths longer than `sun_path` (~104 bytes) are
handled by binding relative to the socket's directory.

### 4.12 Deadlock prevention

* **Database rows:** checkout locks product rows with `SELECT … FOR UPDATE` in **ascending product id order**
  (`h_orders.c qsort`). Two carts sharing products always request locks in the same order, so a
  **circular wait** (one of the four Coffman conditions) is impossible.
* **Threads:** locks are nested in only one place, always in the same order: `g_alert_lock` →
  `g_cfg_lock` (logging inside the alert critical section). No code takes them the other way round, and
  `alert_check` releases `g_alert_lock` *before* taking the statistics write lock.
* **Processes:** the stats semaphore is held only for a few memory writes, and waits for it are bounded.

### 4.13 Race demonstration

`tests/api_test.sh` "Concurrency": 12 processes try to buy the last 4 units at once. Exactly 4 succeed,
8 get "sold out", and stock ends at exactly 0. Without row locking the classic lost-update race would oversell.

---

## Supporting system calls

| System call / technique | Where | Why it is needed |
|---|---|---|
| `setsid()`, `umask()`, `chdir("/")` (daemonisation) | `retailstored.c daemonize` | Detach from the terminal so the daemon survives logout and runs in its own session |
| `sigwait()`, `pthread_sigmask()` / `sigprocmask()`, SIGHUP | `retailstored.c main`, `spawn_report_worker` | In a multithreaded process a signal handler may run in any thread; blocking signals and collecting them in one thread is the safe way. SIGHUP is the conventional "reload config" signal |
| `O_NONBLOCK`, `O_CLOEXEC` / `FD_CLOEXEC` | `fifo_publish`, `cmd_watch`, daemon start-up | The daemon must never block on a FIFO nobody reads; descriptors must not leak into exec'd children |
| `rename()` + `fsync()` | report writer, log rotation | Replace a file atomically, so readers never see half-written data |
| `opendir()` / `readdir()`, `readlink()` | `cleanup_reports`, `store-admin reports` | Walk the report directory; show where a symlink points |
| `pthread_cond_timedwait()` | `maintenance_thread` | A condition-variable wait with a timeout: sleep for the interval, wake early on "run now" |
| `ftok()`, `msgctl(IPC_RMID)`, `IPC_NOWAIT` | `ipc.c`, daemon shutdown | Derive the queue key from a path; remove the queue on shutdown; never block a web request if the queue is full |
| Writer-preferring readers–writers | `sync.c` | Prevents writer starvation when many readers keep arriving |
| `poll()` + self-pipe trick, `setsockopt(SO_RCVTIMEO)` | `control_thread`, `unix_connect` | Wait on the socket and a shutdown signal at the same time; stop a stuck client from blocking the server |
| `PIPE_BUF` atomic writes | `fifo_publish` | Guarantees lines from several worker threads never interleave in the FIFO |
| `termios`, `getopt()` | `store-admin`, `retailstored` | Hide a typed password; parse command-line options |

Other components: MySQL transactions and row locks, OpenSSL password hashing, and the CGI interface
between Apache and our program.

---

## Commands for a live demonstration

```bash
export RS_CONFIG=/etc/retailstore/retailstore.conf
store-admin status            # socket: daemon threads, queue depth, events, cycles
store-admin live              # shared memory: what all web processes did
store-admin watch             # FIFO: live events (place an order in the browser)
store-admin signal run        # kill(SIGUSR1) -> sigwait -> condition variable -> cycle
store-admin signal reload     # kill(SIGHUP)  -> config reloaded
store-admin reports           # inodes, link counts, symlink target
ps -M -p $(cat /var/lib/retailstore/retailstored.pid)   # macOS; on Linux: ps -T -p <pid>
ipcs -q                       # the System V message queue
ls -l /dev/shm                # (Linux) POSIX shared memory + semaphores (sem.rs.*)
```

## Tests for these concepts

| Test | Checks |
|---|---|
| `make test` → `test_bounded_buffer` | 4 producers × 5000 items through an 8-slot buffer into 3 consumers: count and sum exact (nothing lost or duplicated) |
| `test_rwlock` | 2 writers + 4 readers: no reader ever sees a half-done write, writers never overlap anyone |
| `test_barrier` | no thread passes before all 5 arrive |
| `test_log_files` | rotation keeps the file under the limit, `.1` has a different inode, `tail_lines` returns exactly the last 3 lines |
| `tests/api_test.sh` (with the daemon running) | real-time alert via the message queue within 3 s while the maintenance interval is 1 hour; alert resolved on restock; notification written by a worker; `store-admin watch` receives the events through the FIFO; shared-memory counters span many processes; heavy-semaphore peak ≤ slots; socket status; `store-admin run` expires a stale order; SIGHUP reload |
