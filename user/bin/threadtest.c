// threadtest: checks threads, locks, condition variables, thread-local
// storage, keys and futex timeouts. Prints "threadtest: all passed".
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int failures;
#define CHECK(cond, what)                                                                                              \
    do {                                                                                                               \
        if (cond) printf("ok   %s\n", what);                                                                           \
        else {                                                                                                         \
            printf("FAIL %s\n", what);                                                                                 \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static _Thread_local int tls_value = 7;
static _Thread_local char tls_buf[64];

static void *return_arg(void *arg) {
    tls_value = (int)(long)arg; // each thread has its own copy
    snprintf(tls_buf, sizeof(tls_buf), "thread %ld", (long)arg);
    errno = 1000 + (int)(long)arg;
    sched_yield();
    return (void *)(long)(tls_value * 2 + (errno == 1000 + (int)(long)arg));
}

static pthread_mutex_t counter_lock = PTHREAD_MUTEX_INITIALIZER;
static long counter;
static void *add_many(void *arg) {
    for (int i = 0; i < 20000; i++) {
        pthread_mutex_lock(&counter_lock);
        long v = counter;
        if (i % 1000 == 0) sched_yield(); // hand over the CPU while holding the lock
        counter = v + 1;
        pthread_mutex_unlock(&counter_lock);
    }
    return 0;
}

// a bounded queue: producer and consumer with two condition variables
#define QCAP 4
static int queue[QCAP], qhead, qlen;
static pthread_mutex_t qlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t not_empty = PTHREAD_COND_INITIALIZER, not_full = PTHREAD_COND_INITIALIZER;
static void *producer(void *arg) {
    for (int i = 1; i <= 500; i++) {
        pthread_mutex_lock(&qlock);
        while (qlen == QCAP) pthread_cond_wait(&not_full, &qlock);
        queue[(qhead + qlen++) % QCAP] = i;
        pthread_cond_signal(&not_empty);
        pthread_mutex_unlock(&qlock);
    }
    return 0;
}
static void *consumer(void *arg) {
    long sum = 0;
    for (int i = 0; i < 500; i++) {
        pthread_mutex_lock(&qlock);
        while (qlen == 0) pthread_cond_wait(&not_empty, &qlock);
        sum += queue[qhead];
        qhead = (qhead + 1) % QCAP;
        qlen--;
        pthread_cond_signal(&not_full);
        pthread_mutex_unlock(&qlock);
    }
    return (void *)sum;
}

static pthread_once_t once = PTHREAD_ONCE_INIT;
static int once_runs;
static void init_once(void) { once_runs++; }
static void *call_once(void *arg) {
    pthread_once(&once, init_once);
    return 0;
}

static pthread_key_t key;
static int dtor_runs;
static void key_dtor(void *v) { dtor_runs += (int)(long)v; }
static void *use_key(void *arg) {
    pthread_setspecific(key, arg);
    return pthread_getspecific(key);
}

static volatile int detached_done;
static void *detached(void *arg) {
    detached_done = 1;
    return 0;
}

static void *spin_forever(void *arg) {
    for (;;) sched_yield();
}
static void *sleep_forever(void *arg) {
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t c = PTHREAD_COND_INITIALIZER;
    pthread_mutex_lock(&m);
    for (;;) pthread_cond_wait(&c, &m);
}

int main(void) {
    setvbuf(stdout, 0, _IONBF, 0);
    pthread_t t[4];
    for (long i = 0; i < 4; i++) pthread_create(&t[i], 0, return_arg, (void *)(i + 1));
    int all = 1;
    for (long i = 0; i < 4; i++) {
        void *r;
        pthread_join(t[i], &r);
        all &= (long)r == (i + 1) * 2 + 1;
    }
    CHECK(all, "threads run, return values come back through join");
    CHECK(tls_value == 7 && tls_buf[0] == 0, "thread-local variables are per thread");
    CHECK(pthread_self() != t[0] && pthread_equal(pthread_self(), pthread_self()), "pthread_self");

    for (int i = 0; i < 4; i++) pthread_create(&t[i], 0, add_many, 0);
    for (int i = 0; i < 4; i++) pthread_join(t[i], 0);
    CHECK(counter == 80000, "a mutex keeps 4 threads from losing updates");

    pthread_create(&t[0], 0, producer, 0);
    pthread_create(&t[1], 0, consumer, 0);
    void *sum;
    pthread_join(t[0], 0);
    pthread_join(t[1], &sum);
    CHECK((long)sum == 500 * 501 / 2, "condition variables pass 500 items through a 4-slot queue");

    for (int i = 0; i < 4; i++) pthread_create(&t[i], 0, call_once, 0);
    for (int i = 0; i < 4; i++) pthread_join(t[i], 0);
    CHECK(once_runs == 1, "pthread_once runs once");

    pthread_key_create(&key, key_dtor);
    pthread_create(&t[0], 0, use_key, (void *)5);
    pthread_create(&t[1], 0, use_key, (void *)6);
    void *k0, *k1;
    pthread_join(t[0], &k0);
    pthread_join(t[1], &k1);
    CHECK((long)k0 == 5 && (long)k1 == 6 && dtor_runs == 11 && !pthread_getspecific(key),
          "thread-specific data and its destructors");

    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t c;
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&c, &ca);
    struct timespec start, deadline, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    deadline = start;
    deadline.tv_nsec += 300 * 1000000;
    if (deadline.tv_nsec >= 1000000000) deadline.tv_sec++, deadline.tv_nsec -= 1000000000;
    pthread_mutex_lock(&m);
    int r = pthread_cond_timedwait(&c, &m, &deadline);
    pthread_mutex_unlock(&m);
    clock_gettime(CLOCK_MONOTONIC, &end);
    long ms = (end.tv_sec - start.tv_sec) * 1000 + (end.tv_nsec - start.tv_nsec) / 1000000;
    CHECK(r == ETIMEDOUT && ms >= 280 && ms < 1000, "a timed wait times out after 300 ms");

    pthread_mutex_t rm;
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&rm, &ma);
    pthread_mutex_lock(&rm);
    int again = pthread_mutex_lock(&rm);
    pthread_mutex_unlock(&rm);
    pthread_mutex_unlock(&rm);
    CHECK(again == 0 && pthread_mutex_trylock(&rm) == 0, "recursive mutexes");

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&t[0], &attr, detached, 0);
    for (int i = 0; i < 100 && !detached_done; i++) usleep(10000);
    CHECK(detached_done, "detached threads");

    // A child with busy and sleeping threads exits as a whole.
    pid_t pid = fork();
    if (pid == 0) {
        pthread_t a, b;
        pthread_create(&a, 0, spin_forever, 0);
        pthread_create(&b, 0, sleep_forever, 0);
        usleep(50000);
        exit(3);
    }
    int status;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 3, "exit() ends a process whose threads are still running");

    pid = fork();
    if (pid == 0) {
        pthread_t a;
        pthread_create(&a, 0, sleep_forever, 0);
        for (;;) sched_yield();
    }
    usleep(50000);
    kill(pid, 9);
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == 9, "kill ends every thread of a process");

    printf(failures ? "threadtest: %d failed\n" : "threadtest: all passed\n", failures);
    return failures != 0;
}
