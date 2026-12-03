/* sync.h - thread synchronisation used inside retailstored (lecture: IPC, Concurrency,
 * Coordination). Three classic problems, each with a real job in the daemon:
 *
 *  BoundedBuffer  producer-consumer: the receiver thread (producer) moves events from
 *                 the message queue into the buffer; worker threads (consumers) take
 *                 them out. Exactly the lecture's solution: semaphore empty_slot = MAX,
 *                 semaphore filled_slot = 0, and a mutex around put()/get().
 *  RWLock         readers-writers: many control-socket readers may read the daemon's
 *                 statistics together; a worker updating them needs exclusive access.
 *                 Writer-preferring so a stream of readers cannot starve writers.
 *                 Built as a monitor: one mutex + two condition variables.
 *  Barrier        coordination: all workers must have connected to MySQL before the
 *                 daemon announces it is ready.
 */
#ifndef RS_SYNC_H
#define RS_SYNC_H

#include <pthread.h>
#include <semaphore.h>
#include "../common/ipc.h"

typedef struct {
    EventMsg       *slot;
    int             max;
    int             free;          /* next index to put() into */
    int             used;          /* next index to get() from */
    int             count;         /* for reporting only */
    sem_t          *empty_slot;    /* counts free slots   (init MAX) */
    sem_t          *filled_slot;   /* counts queued items (init 0)   */
    pthread_mutex_t lock;          /* protects slot[], free, used    */
} BoundedBuffer;

int  bb_init(BoundedBuffer *b, int max);
void bb_put(BoundedBuffer *b, const EventMsg *m);   /* blocks while full  */
void bb_get(BoundedBuffer *b, EventMsg *m);         /* blocks while empty */
int  bb_count(BoundedBuffer *b);
void bb_destroy(BoundedBuffer *b);

typedef struct {
    pthread_mutex_t m;
    pthread_cond_t  can_read;
    pthread_cond_t  can_write;
    int             readers;          /* readers inside */
    int             writer;           /* 1 if a writer is inside */
    int             waiting_writers;
} RWLock;

void rw_init(RWLock *l);
void rw_read_lock(RWLock *l);
void rw_read_unlock(RWLock *l);
void rw_write_lock(RWLock *l);
void rw_write_unlock(RWLock *l);

typedef struct {
    pthread_mutex_t m;
    pthread_cond_t  all_here;
    int             needed;
    int             arrived;
    int             generation;
} Barrier;

void barrier_init(Barrier *b, int needed);
void barrier_wait(Barrier *b);

#endif
