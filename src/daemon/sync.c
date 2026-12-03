#include "sync.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---------------- bounded buffer (producer-consumer) ---------------- */

/* Unnamed semaphores (sem_init) are not implemented on every POSIX system (macOS),
 * so we create named ones and unlink the names at once: the semaphores live on,
 * reachable only through our pointers, i.e. effectively unnamed. */
static sem_t *private_sem(const char *tag, unsigned value)
{
    static int seq;
    char name[64];
    snprintf(name, sizeof name, "/rs.%s.%d.%d", tag, (int)getpid(), __sync_fetch_and_add(&seq, 1));
    sem_t *s = sem_open(name, O_CREAT | O_EXCL, 0600, value);
    if (s != SEM_FAILED)
        sem_unlink(name);
    return s;
}

static void sem_wait_intr(sem_t *s)
{
    while (sem_wait(s) != 0 && errno == EINTR)
        ;
}

int bb_init(BoundedBuffer *b, int max)
{
    memset(b, 0, sizeof *b);
    b->slot = calloc((size_t)max, sizeof *b->slot);
    b->max = max;
    b->empty_slot = private_sem("empty", (unsigned)max);
    b->filled_slot = private_sem("filled", 0);
    if (!b->slot || b->empty_slot == SEM_FAILED || b->filled_slot == SEM_FAILED)
        return -1;
    pthread_mutex_init(&b->lock, NULL);
    return 0;
}

void bb_put(BoundedBuffer *b, const EventMsg *m)
{
    sem_wait_intr(b->empty_slot);        /* wait till there is an empty slot */
    pthread_mutex_lock(&b->lock);        /* protect "free" */
    b->slot[b->free] = *m;
    b->free = (b->free + 1) % b->max;
    b->count++;
    pthread_mutex_unlock(&b->lock);
    sem_post(b->filled_slot);            /* signal a filled slot */
}

void bb_get(BoundedBuffer *b, EventMsg *m)
{
    sem_wait_intr(b->filled_slot);       /* wait till there is a filled slot */
    pthread_mutex_lock(&b->lock);        /* protect "used" */
    *m = b->slot[b->used];
    b->used = (b->used + 1) % b->max;
    b->count--;
    pthread_mutex_unlock(&b->lock);
    sem_post(b->empty_slot);             /* signal an empty slot */
}

int bb_count(BoundedBuffer *b)
{
    pthread_mutex_lock(&b->lock);
    int n = b->count;
    pthread_mutex_unlock(&b->lock);
    return n;
}

void bb_destroy(BoundedBuffer *b)
{
    sem_close(b->empty_slot);
    sem_close(b->filled_slot);
    pthread_mutex_destroy(&b->lock);
    free(b->slot);
}

/* ---------------- readers-writers (writer preference) ---------------- */

void rw_init(RWLock *l)
{
    memset(l, 0, sizeof *l);
    pthread_mutex_init(&l->m, NULL);
    pthread_cond_init(&l->can_read, NULL);
    pthread_cond_init(&l->can_write, NULL);
}

void rw_read_lock(RWLock *l)
{
    pthread_mutex_lock(&l->m);
    /* "while", not "if": re-check after every wake-up (spurious wake-ups happen). */
    while (l->writer || l->waiting_writers > 0)
        pthread_cond_wait(&l->can_read, &l->m);
    l->readers++;
    pthread_mutex_unlock(&l->m);
}

void rw_read_unlock(RWLock *l)
{
    pthread_mutex_lock(&l->m);
    if (--l->readers == 0)
        pthread_cond_signal(&l->can_write);   /* last reader lets a writer in */
    pthread_mutex_unlock(&l->m);
}

void rw_write_lock(RWLock *l)
{
    pthread_mutex_lock(&l->m);
    l->waiting_writers++;
    while (l->writer || l->readers > 0)
        pthread_cond_wait(&l->can_write, &l->m);
    l->waiting_writers--;
    l->writer = 1;
    pthread_mutex_unlock(&l->m);
}

void rw_write_unlock(RWLock *l)
{
    pthread_mutex_lock(&l->m);
    l->writer = 0;
    if (l->waiting_writers > 0)
        pthread_cond_signal(&l->can_write);
    else
        pthread_cond_broadcast(&l->can_read);  /* all waiting readers may enter together */
    pthread_mutex_unlock(&l->m);
}

/* ---------------- barrier ---------------- */

void barrier_init(Barrier *b, int needed)
{
    memset(b, 0, sizeof *b);
    pthread_mutex_init(&b->m, NULL);
    pthread_cond_init(&b->all_here, NULL);
    b->needed = needed;
}

void barrier_wait(Barrier *b)
{
    pthread_mutex_lock(&b->m);
    int gen = b->generation;
    if (++b->arrived == b->needed) {
        b->arrived = 0;
        b->generation++;
        pthread_cond_broadcast(&b->all_here);
    } else {
        while (gen == b->generation)
            pthread_cond_wait(&b->all_here, &b->m);
    }
    pthread_mutex_unlock(&b->m);
}
