/* Unit tests for the pure-C modules (no database required). Run with `make test`. */
#include "../src/common/buf.h"
#include "../src/common/json.h"
#include "../src/common/payment.h"
#include "../src/common/logger.h"
#include "../src/common/security.h"
#include "../src/daemon/sync.h"

#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <stdio.h>
#include <string.h>

static int fails, total;

#define CHECK(cond) do { total++; if (!(cond)) { fails++; \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

static void test_luhn(void)
{
    CHECK(luhn_valid("4111111111111111"));
    CHECK(luhn_valid("5555555555554444"));
    CHECK(!luhn_valid("4111111111111112"));
    CHECK(!luhn_valid("12345"));
    CHECK(!luhn_valid("4111a11111111111"));
}

static PaymentResult pay(const char *method, const char *card, const char *mm, const char *yy,
                         const char *cvv, const char *upi)
{
    PaymentRequest r = { method, card, mm, yy, cvv, "Test User", upi, 10000 };
    PaymentResult o;
    payment_charge(&r, &o);
    return o;
}

static void test_payment(void)
{
    PaymentResult r = pay("CARD", "4111 1111 1111 1111", "12", "2099", "123", NULL);
    CHECK(r.approved && !r.invalid);
    CHECK(strcmp(r.brand, "VISA") == 0 && strcmp(r.last4, "1111") == 0);
    CHECK(strncmp(r.txn_ref, "TXN-", 4) == 0 && strlen(r.txn_ref) == 20);

    r = pay("CARD", "4000000000000002", "12", "2099", "123", NULL);
    CHECK(!r.approved && !r.invalid);                       /* declined, but well-formed */

    r = pay("CARD", "4111111111111111", "01", "2001", "123", NULL);
    CHECK(!r.approved && r.invalid);                        /* expired */

    r = pay("CARD", "4111111111111111", "13", "2099", "123", NULL);
    CHECK(r.invalid);                                       /* bad month */

    r = pay("CARD", "4111111111111111", "12", "2099", "12", NULL);
    CHECK(r.invalid);                                       /* short CVV */

    r = pay("UPI", NULL, NULL, NULL, NULL, "alice@okbank");
    CHECK(r.approved);
    r = pay("UPI", NULL, NULL, NULL, NULL, "fail@upi");
    CHECK(!r.approved && !r.invalid);
    r = pay("UPI", NULL, NULL, NULL, NULL, "no-at-sign");
    CHECK(r.invalid);
}

static void test_passwords(void)
{
    char h[RS_HASH_MAX], h2[RS_HASH_MAX];
    CHECK(password_hash("secret123", h) == 0);
    CHECK(strncmp(h, "pbkdf2_sha256$", 14) == 0);
    CHECK(password_verify("secret123", h));
    CHECK(!password_verify("secret124", h));
    CHECK(!password_verify("secret123", "garbage"));
    CHECK(password_hash("secret123", h2) == 0 && strcmp(h, h2) != 0);  /* random salt */

    CHECK(password_acceptable("abcdefg1"));
    CHECK(!password_acceptable("abcdefgh"));
    CHECK(!password_acceptable("1234567"));

    char tok[65];
    CHECK(random_hex(tok, 32) == 0 && strlen(tok) == 64);
    char d[65];
    sha256_hex("abc", d);
    CHECK(strcmp(d, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
}

static void test_json(void)
{
    JW w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "name", "a\"b<script>\n");
    jw_kint(&w, "n", 42);
    jw_key(&w, "list");
    jw_arr(&w);
    jw_int(&w, 1);
    jw_bool(&w, 0);
    jw_null(&w);
    jw_end_arr(&w);
    jw_kstr(&w, "nul", NULL);
    jw_end_obj(&w);
    const char *want = "{\"name\":\"a\\\"b\\u003cscript\\u003e\\n\",\"n\":42,"
                       "\"list\":[1,false,null],\"nul\":null}";
    CHECK(strcmp(buf_str(&w.b), want) == 0);
    if (strcmp(buf_str(&w.b), want) != 0)
        printf("     got: %s\n", buf_str(&w.b));
    jw_free(&w);
}

/* ---------- producer-consumer: 4 producers x 5000 items through an 8-slot buffer ---------- */
#define PRODUCERS 4
#define CONSUMERS 3
#define PER_PRODUCER 5000
static BoundedBuffer tb;
static long long consumed_sum[CONSUMERS];
static int consumed_count[CONSUMERS];

static void *producer(void *arg)
{
    long base = (long)arg * PER_PRODUCER;
    for (long i = 1; i <= PER_PRODUCER; i++) {
        EventMsg m = { .mtype = 1, .kind = EV_STOCK_CHANGED, .id = base + i };
        bb_put(&tb, &m);
    }
    return NULL;
}

static void *consumer(void *arg)
{
    long me = (long)arg;
    EventMsg m;
    for (;;) {
        bb_get(&tb, &m);
        if (m.kind == EV_SHUTDOWN)
            return NULL;
        consumed_sum[me] += m.id;
        consumed_count[me]++;
    }
}

static void test_bounded_buffer(void)
{
    CHECK(bb_init(&tb, 8) == 0);
    pthread_t p[PRODUCERS], c[CONSUMERS];
    for (long i = 0; i < CONSUMERS; i++) pthread_create(&c[i], NULL, consumer, (void *)i);
    for (long i = 0; i < PRODUCERS; i++) pthread_create(&p[i], NULL, producer, (void *)i);
    for (int i = 0; i < PRODUCERS; i++) pthread_join(p[i], NULL);
    EventMsg pill = { .mtype = 1, .kind = EV_SHUTDOWN };
    for (int i = 0; i < CONSUMERS; i++) bb_put(&tb, &pill);
    for (int i = 0; i < CONSUMERS; i++) pthread_join(c[i], NULL);
    long long sum = 0, count = 0, n = (long long)PRODUCERS * PER_PRODUCER;
    for (int i = 0; i < CONSUMERS; i++) { sum += consumed_sum[i]; count += consumed_count[i]; }
    CHECK(count == n);                     /* nothing lost or duplicated */
    CHECK(sum == n * (n + 1) / 2);
    CHECK(bb_count(&tb) == 0);
    bb_destroy(&tb);
}

/* ---------- readers-writers: writers must be exclusive, readers see consistent data ---------- */
static RWLock trw;
static long long shared_a, shared_b;   /* invariant: a == b outside a write */
static int torn_reads, overlap;
static int inside_writers, inside_readers;
static pthread_mutex_t probe = PTHREAD_MUTEX_INITIALIZER;

static void *rw_writer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 2000; i++) {
        rw_write_lock(&trw);
        pthread_mutex_lock(&probe);
        if (inside_writers || inside_readers) overlap = 1;
        inside_writers++;
        pthread_mutex_unlock(&probe);
        shared_a++;
        sched_yield();
        shared_b++;
        pthread_mutex_lock(&probe);
        inside_writers--;
        pthread_mutex_unlock(&probe);
        rw_write_unlock(&trw);
    }
    return NULL;
}

static void *rw_reader(void *arg)
{
    (void)arg;
    for (int i = 0; i < 4000; i++) {
        rw_read_lock(&trw);
        pthread_mutex_lock(&probe);
        if (inside_writers) overlap = 1;
        inside_readers++;
        pthread_mutex_unlock(&probe);
        if (shared_a != shared_b) torn_reads++;
        pthread_mutex_lock(&probe);
        inside_readers--;
        pthread_mutex_unlock(&probe);
        rw_read_unlock(&trw);
    }
    return NULL;
}

static void test_rwlock(void)
{
    rw_init(&trw);
    pthread_t t[6];
    for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, rw_writer, NULL);
    for (int i = 2; i < 6; i++) pthread_create(&t[i], NULL, rw_reader, NULL);
    for (int i = 0; i < 6; i++) pthread_join(t[i], NULL);
    CHECK(shared_a == 4000 && shared_b == 4000);
    CHECK(torn_reads == 0);
    CHECK(overlap == 0);
}

/* ---------- barrier: nobody passes until all have arrived ---------- */
static Barrier tbar;
static int arrived_before;
static int saw_all = 1;
static pthread_mutex_t arr_m = PTHREAD_MUTEX_INITIALIZER;

static void *bar_thread(void *arg)
{
    usleep((useconds_t)((long)arg * 3000));
    pthread_mutex_lock(&arr_m);
    arrived_before++;
    pthread_mutex_unlock(&arr_m);
    barrier_wait(&tbar);
    pthread_mutex_lock(&arr_m);
    if (arrived_before != 5) saw_all = 0;
    pthread_mutex_unlock(&arr_m);
    return NULL;
}

static void test_barrier(void)
{
    barrier_init(&tbar, 5);
    pthread_t t[5];
    for (long i = 0; i < 5; i++) pthread_create(&t[i], NULL, bar_thread, (void *)i);
    for (int i = 0; i < 5; i++) pthread_join(t[i], NULL);
    CHECK(saw_all);
}

/* ---------- files: lseek tail and inode-checked log rotation ---------- */
static void test_log_files(void)
{
    char dir[] = "/tmp/rs-unit-XXXXXX";   /* mkdtemp: private, unique directory */
    CHECK(mkdtemp(dir) != NULL);
    log_set_max_bytes(4096);
    for (int i = 0; i < 200; i++)
        log_line(dir, "t.log", "line number %03d with some padding text", i);
    char path[256], old[260];
    snprintf(path, sizeof path, "%s/t.log", dir);
    snprintf(old, sizeof old, "%s/t.log.1", dir);
    struct stat a, b;
    CHECK(stat(path, &a) == 0 && a.st_size <= 4096);    /* rotated, never above the limit */
    CHECK(stat(old, &b) == 0 && a.st_ino != b.st_ino);  /* two different inodes */

    Buf out;
    buf_init(&out);
    CHECK(tail_lines(path, 3, &out) == 0);
    int lines = 0;
    for (const char *c = buf_str(&out); *c; c++) lines += *c == '\n';
    CHECK(lines == 3);
    CHECK(strstr(buf_str(&out), "line number 199") != NULL);
    CHECK(strstr(buf_str(&out), "line number 196") == NULL);
    buf_free(&out);
    unlink(path);
    unlink(old);
    rmdir(dir);
    log_set_max_bytes(1024 * 1024);
}

int main(void)
{
    test_luhn();
    test_payment();
    test_passwords();
    test_json();
    test_bounded_buffer();
    test_rwlock();
    test_barrier();
    test_log_files();
    printf("%d/%d checks passed\n", total - fails, total);
    return fails ? 1 : 0;
}
