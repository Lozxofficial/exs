// POSIX threads on clone() and futexes.
//
// A thread's stack, TLS block and descriptor come from one mmap. The kernel
// clears the descriptor's tid and wakes it when the thread exits
// (CLONE_CHILD_CLEARTID); pthread_join waits for that, then unmaps the
// memory. Detached threads cannot free their own stack, so they are put on
// a list that the next pthread_create reaps.
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include "pthread_impl.h"
#include "syscall.h"

#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_WAIT_BITSET 9
#define FUTEX_PRIVATE 128
#define FUTEX_CLOCK_REALTIME 256

#define CLONE_THREAD_FLAGS 0x3d0f00 // VM FS FILES SIGHAND THREAD SYSVSEM SETTLS PARENT_SETTID CHILD_CLEARTID

#define DEFAULT_STACK (1024 * 1024)

char __libc_single_threaded = 1;
int __clone(int (*fn)(void *), void *stack, int flags, void *arg, volatile int *ptid, void *tls, volatile int *ctid);

int *__errno_location(void) { return &__self()->errno_val; }

// --- futexes and the internal lock --------------------------------------------------

int __futex_wait(volatile int *addr, int val, const struct timespec *abstime, int clock) {
    long r;
    if (abstime)
        r = __sc6(SYS_futex, addr, FUTEX_WAIT_BITSET | FUTEX_PRIVATE | (clock == CLOCK_REALTIME ? FUTEX_CLOCK_REALTIME : 0),
                  val, abstime, 0, -1);
    else
        r = __sc4(SYS_futex, addr, FUTEX_WAIT | FUTEX_PRIVATE, val, 0);
    return r < 0 ? (int)-r : 0;
}

int __futex_wake(volatile int *addr, int n) { return (int)__sc3(SYS_futex, addr, FUTEX_WAKE | FUTEX_PRIVATE, n); }

// 0 free, 1 locked, 2 locked and someone may be waiting.
static int lock_word(volatile int *l, const struct timespec *abstime) {
    int c = __sync_val_compare_and_swap(l, 0, 1);
    if (c == 0) return 0;
    if (c != 2) c = __atomic_exchange_n(l, 2, __ATOMIC_ACQUIRE);
    while (c != 0) {
        if (__futex_wait(l, 2, abstime, CLOCK_REALTIME) == ETIMEDOUT) return ETIMEDOUT;
        c = __atomic_exchange_n(l, 2, __ATOMIC_ACQUIRE);
    }
    return 0;
}

static void unlock_word(volatile int *l) {
    if (__atomic_fetch_sub(l, 1, __ATOMIC_RELEASE) != 1) {
        __atomic_store_n(l, 0, __ATOMIC_RELEASE);
        __futex_wake(l, 1);
    }
}

void __lock(volatile int *l) { lock_word(l, 0); }
void __unlock(volatile int *l) { unlock_word(l); }

// --- threads ----------------------------------------------------------------------------------

enum { RUNNING, DETACHED, EXITED };

static volatile int dead_lock;
static struct __pthread *dead_list;

static void free_thread(struct __pthread *t) {
    if (t->map_base) munmap(t->map_base, t->map_size);
}

static void reap_dead(void) {
    __lock(&dead_lock);
    struct __pthread **pp = &dead_list;
    while (*pp) {
        struct __pthread *t = *pp;
        if (t->tid == 0) { // the kernel is done with its stack
            *pp = t->next_dead;
            free_thread(t);
        } else {
            pp = &t->next_dead;
        }
    }
    __unlock(&dead_lock);
}

static int start_thread(void *arg) {
    struct __pthread *t = arg;
    pthread_exit(t->start(t->arg));
}

struct attr {
    size_t stack_size, guard_size;
    int detach;
};

int pthread_create(pthread_t *out, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
    reap_dead();
    const struct attr *a = attr ? (const struct attr *)attr : 0;
    size_t stack = a && a->stack_size ? a->stack_size : DEFAULT_STACK;
    stack = (stack + 4095) & ~4095UL;
    size_t size = stack + ((__tls_area_size() + 4095) & ~4095UL);
    void *mem = mmap(0, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) return EAGAIN;
    struct __pthread *t = __tls_init_area((char *)mem + stack);
    t->map_base = mem;
    t->map_size = size;
    t->stack_base = mem;
    t->stack_size = stack;
    t->start = fn;
    t->arg = arg;
    t->detached = a && a->detach == PTHREAD_CREATE_DETACHED ? DETACHED : RUNNING;
    t->multiple_threads = 1;
    __self()->multiple_threads = 1;
    __libc_single_threaded = 0;
    int r = __clone(start_thread, (char *)mem + stack, CLONE_THREAD_FLAGS, t, &t->tid, __thread_pointer(t), &t->tid);
    if (r < 0) {
        munmap(mem, size);
        return -r;
    }
    *out = (pthread_t)t;
    return 0;
}

// Thread-specific data
static volatile int keys_lock;
static void (*key_dtor[PTHREAD_KEYS_MAX])(void *);
static unsigned char key_used[PTHREAD_KEYS_MAX];

static void run_destructors(struct __pthread *t) {
    for (int round = 0; round < 4; round++) {
        bool any = false;
        for (int k = 0; k < PTHREAD_KEYS_MAX; k++) {
            void *v = t->specific[k];
            if (v && key_used[k] && key_dtor[k]) {
                t->specific[k] = 0;
                key_dtor[k](v);
                any = true;
            }
        }
        if (!any) break;
    }
}

void __run_thread_atexit(void);

_Noreturn void pthread_exit(void *result) {
    struct __pthread *t = __self();
    __run_thread_atexit();
    run_destructors(t);
    t->result = result;
    int old = __sync_val_compare_and_swap(&t->detached, RUNNING, EXITED);
    if (old == DETACHED) {
        __lock(&dead_lock);
        t->next_dead = dead_list;
        dead_list = t;
        __unlock(&dead_lock);
    }
    for (;;) __sc1(SYS_exit, 0); // this thread only; the kernel clears tid
}

int pthread_join(pthread_t th, void **result) {
    struct __pthread *t = (struct __pthread *)th;
    if (t == __self()) return EDEADLK;
    int tid;
    while ((tid = t->tid) != 0) __futex_wait(&t->tid, tid, 0, 0);
    if (result) *result = t->result;
    free_thread(t);
    return 0;
}

int pthread_detach(pthread_t th) {
    struct __pthread *t = (struct __pthread *)th;
    int old = __sync_val_compare_and_swap(&t->detached, RUNNING, DETACHED);
    if (old == EXITED) return pthread_join(th, 0); // already finished: free it now
    return old == DETACHED ? EINVAL : 0;
}

pthread_t pthread_self(void) { return (pthread_t)__self(); }
int pthread_equal(pthread_t a, pthread_t b) { return a == b; }

int pthread_setname_np(pthread_t th, const char *name) {
    struct __pthread *t = (struct __pthread *)th;
    if (strlen(name) >= sizeof(t->name)) return ERANGE;
    strcpy(t->name, name);
    if (t == __self()) __sc2(SYS_prctl, 15 /* PR_SET_NAME */, name);
    return 0;
}

int pthread_getname_np(pthread_t th, char *name, size_t len) {
    struct __pthread *t = (struct __pthread *)th;
    if (len <= strlen(t->name)) return ERANGE;
    strcpy(name, t->name);
    return 0;
}

int pthread_kill(pthread_t th, int sig) {
    struct __pthread *t = (struct __pthread *)th;
    if (!t->tid) return ESRCH;
    long r = __sc3(SYS_tgkill, __sc0(SYS_getpid), t->tid, sig);
    return r < 0 ? (int)-r : 0;
}

int pthread_cancel(pthread_t th) { return ENOSYS; }
int pthread_sigmask(int how, const void *set, void *old) {
    long r = __sc4(SYS_rt_sigprocmask, how, set, old, 8);
    return r < 0 ? (int)-r : 0;
}

int pthread_getattr_np(pthread_t th, pthread_attr_t *attr) {
    struct __pthread *t = (struct __pthread *)th;
    pthread_attr_init(attr);
    struct attr *a = (struct attr *)attr;
    a->stack_size = t->stack_size ? t->stack_size : 512 * 1024; // the main thread: the kernel's fixed stack
    a->detach = t->detached == DETACHED;
    ((void **)attr)[3] = t->stack_base ? t->stack_base : (void *)(0x00007FFFFFFFF000ULL - 512 * 1024);
    return 0;
}

// --- attributes -----------------------------------------------------------------------------

int pthread_attr_init(pthread_attr_t *attr) {
    memset(attr, 0, sizeof(*attr));
    return 0;
}
int pthread_attr_destroy(pthread_attr_t *attr) { return 0; }
int pthread_attr_setstacksize(pthread_attr_t *attr, size_t size) {
    if (size < PTHREAD_STACK_MIN) return EINVAL;
    ((struct attr *)attr)->stack_size = size;
    return 0;
}
int pthread_attr_getstacksize(const pthread_attr_t *attr, size_t *size) {
    *size = ((const struct attr *)attr)->stack_size ? ((const struct attr *)attr)->stack_size : DEFAULT_STACK;
    return 0;
}
int pthread_attr_setdetachstate(pthread_attr_t *attr, int state) {
    ((struct attr *)attr)->detach = state;
    return 0;
}
int pthread_attr_getdetachstate(const pthread_attr_t *attr, int *state) {
    *state = ((const struct attr *)attr)->detach;
    return 0;
}
int pthread_attr_setguardsize(pthread_attr_t *attr, size_t size) {
    ((struct attr *)attr)->guard_size = size;
    return 0;
}
int pthread_attr_getguardsize(const pthread_attr_t *attr, size_t *size) {
    *size = ((const struct attr *)attr)->guard_size;
    return 0;
}
int pthread_attr_getstack(const pthread_attr_t *attr, void **addr, size_t *size) {
    *addr = ((void *const *)attr)[3];
    return pthread_attr_getstacksize(attr, size);
}

// --- mutexes ---------------------------------------------------------------------------------

int pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *attr) {
    memset(m, 0, sizeof(*m));
    if (attr) m->__m.kind = attr->__align;
    return 0;
}
int pthread_mutex_destroy(pthread_mutex_t *m) { return 0; }

static int mutex_lock(pthread_mutex_t *m, const struct timespec *abstime) {
    if (m->__m.kind != PTHREAD_MUTEX_NORMAL) {
        int self = __self()->tid;
        if (m->__m.owner == self) {
            if (m->__m.kind == PTHREAD_MUTEX_ERRORCHECK) return EDEADLK;
            m->__m.count++;
            return 0;
        }
        int r = lock_word(&m->__m.lock, abstime);
        if (r) return r;
        m->__m.owner = self;
        m->__m.count = 1;
        return 0;
    }
    return lock_word(&m->__m.lock, abstime);
}

int pthread_mutex_lock(pthread_mutex_t *m) { return mutex_lock(m, 0); }
int pthread_mutex_timedlock(pthread_mutex_t *m, const struct timespec *abstime) { return mutex_lock(m, abstime); }

int pthread_mutex_trylock(pthread_mutex_t *m) {
    if (m->__m.kind != PTHREAD_MUTEX_NORMAL && m->__m.owner == __self()->tid) {
        if (m->__m.kind == PTHREAD_MUTEX_ERRORCHECK) return EBUSY;
        m->__m.count++;
        return 0;
    }
    if (__sync_val_compare_and_swap(&m->__m.lock, 0, 1) != 0) return EBUSY;
    if (m->__m.kind != PTHREAD_MUTEX_NORMAL) {
        m->__m.owner = __self()->tid;
        m->__m.count = 1;
    }
    return 0;
}

int pthread_mutex_unlock(pthread_mutex_t *m) {
    if (m->__m.kind != PTHREAD_MUTEX_NORMAL) {
        if (m->__m.owner != __self()->tid) return EPERM;
        if (--m->__m.count) return 0;
        m->__m.owner = 0;
    }
    unlock_word(&m->__m.lock);
    return 0;
}

int pthread_mutexattr_init(pthread_mutexattr_t *a) {
    a->__align = PTHREAD_MUTEX_NORMAL;
    return 0;
}
int pthread_mutexattr_destroy(pthread_mutexattr_t *a) { return 0; }
int pthread_mutexattr_settype(pthread_mutexattr_t *a, int type) {
    if (type < 0 || type > PTHREAD_MUTEX_ERRORCHECK) return EINVAL;
    a->__align = type;
    return 0;
}
int pthread_mutexattr_gettype(const pthread_mutexattr_t *a, int *type) {
    *type = a->__align;
    return 0;
}

// --- condition variables -----------------------------------------------------------------
// A sequence number: waiters sleep while it is unchanged, signals bump it.

int pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *attr) {
    memset(c, 0, sizeof(*c));
    c->__c.clock = attr ? attr->__align : CLOCK_REALTIME;
    return 0;
}
int pthread_cond_destroy(pthread_cond_t *c) { return 0; }

static int cond_wait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *abstime) {
    int seq = (int)__atomic_load_n(&c->__c.seq, __ATOMIC_ACQUIRE);
    // remember a recursive mutex's depth across the wait
    unsigned depth = m->__m.kind != PTHREAD_MUTEX_NORMAL ? m->__m.count : 0;
    if (depth) {
        m->__m.count = 1;
    }
    pthread_mutex_unlock(m);
    int r = __futex_wait((volatile int *)&c->__c.seq, seq, abstime, c->__c.clock);
    // relock as "contended": another waiter may be sleeping on the mutex
    if (m->__m.kind != PTHREAD_MUTEX_NORMAL) {
        mutex_lock(m, 0);
        m->__m.count = depth;
    } else {
        int s = __atomic_exchange_n(&m->__m.lock, 2, __ATOMIC_ACQUIRE);
        while (s != 0) {
            __futex_wait(&m->__m.lock, 2, 0, 0);
            s = __atomic_exchange_n(&m->__m.lock, 2, __ATOMIC_ACQUIRE);
        }
    }
    return r == ETIMEDOUT ? ETIMEDOUT : 0;
}

int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) { return cond_wait(c, m, 0); }
int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *abstime) {
    return cond_wait(c, m, abstime);
}

int pthread_cond_signal(pthread_cond_t *c) {
    __atomic_fetch_add(&c->__c.seq, 1, __ATOMIC_RELEASE);
    __futex_wake((volatile int *)&c->__c.seq, 1);
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t *c) {
    __atomic_fetch_add(&c->__c.seq, 1, __ATOMIC_RELEASE);
    __futex_wake((volatile int *)&c->__c.seq, 0x7FFFFFFF);
    return 0;
}

int pthread_condattr_init(pthread_condattr_t *a) {
    a->__align = CLOCK_REALTIME;
    return 0;
}
int pthread_condattr_destroy(pthread_condattr_t *a) { return 0; }
int pthread_condattr_setclock(pthread_condattr_t *a, clockid_t clock) {
    if (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC) return EINVAL;
    a->__align = clock;
    return 0;
}
int pthread_condattr_getclock(const pthread_condattr_t *a, clockid_t *clock) {
    *clock = a->__align;
    return 0;
}

// --- read-write locks (writers don't get priority) --------------------------------------

int pthread_rwlock_init(pthread_rwlock_t *l, const pthread_rwlockattr_t *attr) {
    memset(l, 0, sizeof(*l));
    return 0;
}
int pthread_rwlock_destroy(pthread_rwlock_t *l) { return 0; }

static int rw_lock(pthread_rwlock_t *l, bool write, bool try) {
    for (;;) {
        __lock(&l->__r.lock);
        bool ok = write ? !l->__r.writer && !l->__r.readers : !l->__r.writer;
        if (ok) {
            if (write) l->__r.writer = __self()->tid;
            else l->__r.readers++;
            __unlock(&l->__r.lock);
            return 0;
        }
        int seq = (int)l->__r.seq;
        __unlock(&l->__r.lock);
        if (try) return EBUSY;
        __futex_wait((volatile int *)&l->__r.seq, seq, 0, 0);
    }
}

int pthread_rwlock_rdlock(pthread_rwlock_t *l) { return rw_lock(l, false, false); }
int pthread_rwlock_tryrdlock(pthread_rwlock_t *l) { return rw_lock(l, false, true); }
int pthread_rwlock_wrlock(pthread_rwlock_t *l) { return rw_lock(l, true, false); }
int pthread_rwlock_trywrlock(pthread_rwlock_t *l) { return rw_lock(l, true, true); }

int pthread_rwlock_unlock(pthread_rwlock_t *l) {
    __lock(&l->__r.lock);
    if (l->__r.writer) l->__r.writer = 0;
    else if (l->__r.readers) l->__r.readers--;
    l->__r.seq++;
    __unlock(&l->__r.lock);
    __futex_wake((volatile int *)&l->__r.seq, 0x7FFFFFFF);
    return 0;
}

// --- spin locks (they sleep briefly instead of spinning: there is one CPU) ------------

int pthread_spin_init(pthread_spinlock_t *s, int shared) {
    *s = 0;
    return 0;
}
int pthread_spin_destroy(pthread_spinlock_t *s) { return 0; }
int pthread_spin_lock(pthread_spinlock_t *s) {
    while (__sync_lock_test_and_set(s, 1)) __sc0(SYS_sched_yield);
    return 0;
}
int pthread_spin_trylock(pthread_spinlock_t *s) { return __sync_lock_test_and_set(s, 1) ? EBUSY : 0; }
int pthread_spin_unlock(pthread_spinlock_t *s) {
    __sync_lock_release(s);
    return 0;
}

// --- once and keys -------------------------------------------------------------------------

int pthread_once(pthread_once_t *once, void (*fn)(void)) {
    volatile int *o = (volatile int *)once;
    for (;;) {
        int s = __sync_val_compare_and_swap(o, 0, 1);
        if (s == 0) {
            fn();
            __atomic_store_n(o, 2, __ATOMIC_RELEASE);
            __futex_wake(o, 0x7FFFFFFF);
            return 0;
        }
        if (s == 2) return 0;
        __futex_wait(o, 1, 0, 0); // someone else is running it
    }
}

int pthread_key_create(pthread_key_t *key, void (*dtor)(void *)) {
    __lock(&keys_lock);
    for (int k = 0; k < PTHREAD_KEYS_MAX; k++)
        if (!key_used[k]) {
            key_used[k] = 1;
            key_dtor[k] = dtor;
            __unlock(&keys_lock);
            *key = k;
            return 0;
        }
    __unlock(&keys_lock);
    return EAGAIN;
}

int __pthread_key_create(pthread_key_t *key, void (*dtor)(void *)) __attribute__((alias("pthread_key_create")));

int pthread_key_delete(pthread_key_t key) {
    if (key >= PTHREAD_KEYS_MAX) return EINVAL;
    key_used[key] = 0;
    key_dtor[key] = 0;
    return 0;
}

void *pthread_getspecific(pthread_key_t key) { return key < PTHREAD_KEYS_MAX ? __self()->specific[key] : 0; }

int pthread_setspecific(pthread_key_t key, const void *value) {
    if (key >= PTHREAD_KEYS_MAX) return EINVAL;
    __self()->specific[key] = (void *)value;
    return 0;
}

int sched_yield(void) { return (int)__sc0(SYS_sched_yield); }
