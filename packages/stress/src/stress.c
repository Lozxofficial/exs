// stress: load the machine and check that it computes, remembers and reads
// correctly, for burning in exs on real hardware.
//
//   stress [-t SECONDS] [-c] [-m] [-d] [-w DIR] [-M MiB] [-D DISK]... [-W MiB]
//          [-j THREADS] [-l LIMIT] [-s]
//
// Tests (with none named: -c -m -d):
//   -c  CPU: integer and floating point work whose answers are known, on every
//       CPU exs runs on; a wrong answer is an error. Also shows the core clock
//       measured under load (it drops when the CPU throttles).
//   -m  memory: patterns written over most of the free memory and read back
//       (address in address, inverse, random, checkerboard, walking ones).
//   -d  disks: sequential and random reads from each whole disk. Read only:
//       stress never writes to a disk device.
//   -w DIR  write: a scratch file in DIR (on a mounted file system, never a
//       device) is written, read back, checked and removed.
// Options:
//   -t  seconds for each test (default 30)
//   -M  MiB of memory to test (default: free memory less a reserve)
//   -D  disk to read, as sata0 or /dev/sata0 (default: every disk)
//   -W  MiB at most for the write test (default 256)
//   -j  CPU threads (default: the CPUs exs runs on)
//   -l  stop a test when the CPU reaches this temperature in C (default:
//       5 below TjMax on Intel, 90 otherwise)
//   -s  print the sensors once and exit
// Ctrl-C stops the running test and prints the summary. Exits 0 when every
// test passed, 1 when one found an error, 2 on bad usage.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MIB (1024ULL * 1024)
#define MAX_DISKS 16
#define MAX_THREADS 64
#define MAX_SHOWN 8 // memory errors printed one by one

static volatile int stop_all;  // Ctrl-C: stop every test
static volatile int stop_test; // stop the running test
static int tty;

static void on_sigint(int sig) {
    (void)sig;
    stop_all = stop_test = 1;
}

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static uint64_t rdtsc(void) {
#if defined(__aarch64__)
    uint64_t v;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v));
    return v;
#else
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
#endif
}

static uint64_t xorshift(uint64_t *s) {
    uint64_t x = *s;
    x ^= x << 13, x ^= x >> 7, x ^= x << 17;
    return *s = x;
}

// --- sensors ------------------------------------------------------------------------

struct sensors {
    int have;       // a temperature was read
    int temp;       // the hottest reading: core, package or Tctl
    int tjmax;      // 0 when not known
    int throttling; // the CPU says it is throttling now
    int cpus;       // logical CPUs the firmware lists
    char source[32];
};

static void read_sensors(struct sensors *s) {
    memset(s, 0, sizeof(*s));
    strcpy(s->source, "none");
    FILE *f = fopen("/proc/sensors", "r");
    if (!f) return;
    char line[128], key[32];
    int v;
    while (fgets(line, sizeof(line), f)) {
        char *colon = strchr(line, ':');
        if (!colon || colon - line >= (int)sizeof(key)) continue;
        memcpy(key, line, colon - line);
        key[colon - line] = 0;
        char *val = colon + 1;
        while (*val == ' ') val++;
        val[strcspn(val, "\n")] = 0;
        v = atoi(val);
        if (!strcmp(key, "source")) snprintf(s->source, sizeof(s->source), "%s", val);
        else if (!strcmp(key, "core") || !strcmp(key, "package") || !strcmp(key, "tctl")) {
            if (!s->have || v > s->temp) s->temp = v;
            s->have = 1;
        } else if (!strcmp(key, "tjmax")) s->tjmax = v;
        else if (!strcmp(key, "throttling")) s->throttling = !strcmp(val, "yes");
        else if (!strcmp(key, "cpus")) s->cpus = v;
    }
    fclose(f);
}

// What the temperature did during one test.
struct heat {
    int have, max, throttled, too_hot;
};

static int temp_limit; // C, from -l or the sensors

static void heat_sample(struct heat *h, struct sensors *s) {
    read_sensors(s);
    if (s->throttling) h->throttled = 1;
    if (!s->have) return;
    if (!h->have || s->temp > h->max) h->max = s->temp;
    h->have = 1;
    if (s->temp >= temp_limit) {
        h->too_hot = 1;
        stop_test = 1;
    }
}

static int heat_text(char *buf, int size, const struct heat *h) {
    if (!h->have) return snprintf(buf, size, "%s", h->throttled ? ", throttled" : "");
    return snprintf(buf, size, ", up to %d C%s%s", h->max, h->throttled ? ", throttled" : "",
                    h->too_hot ? " (stopped: too hot)" : "");
}

// The progress line, rewritten in place on a terminal.
static void progress(const char *name, double t0, int secs, const char *what, const struct sensors *s) {
    if (!tty) return;
    char temp[24] = "";
    if (s->have) snprintf(temp, sizeof(temp), "  %d C%s", s->temp, s->throttling ? " throttling" : "");
    printf("\r  %-7s %3d/%d s  %s%s      ", name, (int)(now() - t0), secs, what, temp);
    fflush(stdout);
}

static void progress_done(void) {
    if (!tty) return;
    printf("\r%70s\r", "");
    fflush(stdout);
}

// --- results ------------------------------------------------------------------------

#define MAX_RESULTS 24
static struct result {
    char name[12];
    int ok;
    char text[200];
} results[MAX_RESULTS];
static int nresults;

static void result(const char *name, int ok, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void result(const char *name, int ok, const char *fmt, ...) {
    if (nresults == MAX_RESULTS) return;
    struct result *r = &results[nresults++];
    snprintf(r->name, sizeof(r->name), "%s", name);
    r->ok = ok;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->text, sizeof(r->text), fmt, ap);
    va_end(ap);
    printf("  %-7s %s  %s\n", r->name, ok ? "PASS" : "FAIL", r->text);
}

// --- CPU ----------------------------------------------------------------------------

// Integer work: mix a 64 KiB block (in L2) with multiplies, shifts and adds.
static uint64_t int_work(uint64_t *buf, int n, uint64_t seed) {
    uint64_t s = seed | 1;
    for (int i = 0; i < n; i++) buf[i] = xorshift(&s);
    uint64_t h = 0xcbf29ce484222325ULL;
    for (int round = 0; round < 4; round++)
        for (int i = 0; i < n; i++) {
            h = (h ^ buf[i]) * 0x100000001b3ULL;
            buf[(i * 7 + round) % n] += h >> 17 | h << 47;
        }
    return h;
}

// Floating point: a 48x48 matrix product and a few square roots and
// divisions, summed exactly the same way every time.
#define FN 48
static double fp_work(double *a, double *b, double *c, uint64_t seed) {
    uint64_t s = seed | 1;
    for (int i = 0; i < FN * FN; i++) {
        a[i] = (double)(xorshift(&s) % 2000) / 1000.0 - 1.0;
        b[i] = (double)(xorshift(&s) % 2000) / 1000.0 - 1.0;
    }
    for (int i = 0; i < FN; i++)
        for (int j = 0; j < FN; j++) {
            double sum = 0;
            for (int k = 0; k < FN; k++) sum += a[i * FN + k] * b[k * FN + j];
            c[i * FN + j] = sum;
        }
    double r = 0;
    for (int i = 0; i < FN * FN; i++) {
        double x = c[i] < 0 ? -c[i] : c[i];
        r += __builtin_sqrt(x + 1.0) / (x + 3.0);
    }
    return r;
}

#define NSEEDS 16
static uint64_t ref_int[NSEEDS];
static double ref_fp[NSEEDS];

struct worker {
    pthread_t t;
    uint64_t rounds, errors;
    uint64_t *ibuf;
    double *a, *b, *c;
};

static void *cpu_worker(void *arg) {
    struct worker *w = arg;
    while (!stop_test) {
        int k = (int)(w->rounds % NSEEDS);
        uint64_t seed = 0x9e3779b97f4a7c15ULL * (k + 1);
        if (int_work(w->ibuf, 8192, seed) != ref_int[k]) w->errors++;
        double r = fp_work(w->a, w->b, w->c, seed);
        if (memcmp(&r, &ref_fp[k], sizeof(r))) w->errors++;
        w->rounds++;
    }
    return 0;
}

// The core clock under load: a chain of dependent adds runs at one add per
// cycle, timed against the TSC.
static double tsc_hz;

static double core_mhz(void) {
    if (tsc_hz <= 0) return 0;
    uint64_t t0 = rdtsc(), x = 0;
    for (int i = 0; i < 2000; i++)
        __asm__ volatile(".rept 1000\n add $1, %0\n .endr" : "+r"(x));
    uint64_t dt = rdtsc() - t0;
    return dt ? 2000.0 * 1000.0 / (dt / tsc_hz) / 1e6 : 0;
}

// The best of a few short runs: one that a task switch cut into reads low.
static double core_mhz_best(void) {
    double best = 0;
    for (int i = 0; i < 3; i++) {
        double m = core_mhz();
        if (m > best) best = m;
    }
    return best;
}

// Inside a virtual machine (CPUID's hypervisor bit) the TSC and the speed of
// the add chain have little to do with the real clock, so it is not shown.
static int in_vm(void) {
#if defined(__aarch64__)
    return 1; // the generic timer runs at a fixed rate, not the CPU clock
#else
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    return (c >> 31) & 1;
#endif
}

static void measure_tsc(void) {
    if (in_vm()) return; // tsc_hz stays 0: no clock readings
    double t0 = now();
    uint64_t c0 = rdtsc();
    while (now() - t0 < 0.25) {
    }
    double dt = now() - t0;
    tsc_hz = (rdtsc() - c0) / dt;
}

static int count_cpus(void) {
    FILE *f = fopen("/proc/cpuinfo", "r");
    int n = 0;
    char line[256];
    if (!f) return 1;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, "processor", 9)) n++;
    fclose(f);
    return n ? n : 1;
}

static void test_cpu(int secs, int nthreads) {
    struct sensors s;
    struct heat h = {0};
    read_sensors(&s);
    int online = count_cpus();
    if (nthreads <= 0) nthreads = online;
    if (nthreads > MAX_THREADS) nthreads = MAX_THREADS;
    // the answers, worked out once before the load starts
    uint64_t *ibuf = malloc(8192 * sizeof(uint64_t));
    double *m = malloc(3 * FN * FN * sizeof(double));
    if (!ibuf || !m) {
        free(ibuf), free(m);
        result("cpu", 0, "out of memory");
        return;
    }
    for (int k = 0; k < NSEEDS; k++) {
        uint64_t seed = 0x9e3779b97f4a7c15ULL * (k + 1);
        ref_int[k] = int_work(ibuf, 8192, seed);
        ref_fp[k] = fp_work(m, m + FN * FN, m + 2 * FN * FN, seed);
    }
    free(ibuf);
    free(m);
    measure_tsc();
    double mhz0 = core_mhz_best(), mhz = 0, mhz_min = 0, mhz_max = 0, last_mhz = 0;

    struct worker *w = calloc(nthreads, sizeof(*w));
    int started = 0;
    stop_test = 0;
    for (int i = 0; w && i < nthreads; i++) {
        w[i].ibuf = malloc(8192 * sizeof(uint64_t));
        w[i].a = malloc(3 * FN * FN * sizeof(double));
        if (!w[i].ibuf || !w[i].a) break;
        w[i].b = w[i].a + FN * FN;
        w[i].c = w[i].b + FN * FN;
        if (pthread_create(&w[i].t, 0, cpu_worker, &w[i])) break;
        started++;
    }
    if (!started) {
        for (int i = 0; w && i < nthreads; i++) free(w[i].ibuf), free(w[i].a);
        free(w);
        result("cpu", 0, "could not start a worker thread");
        return;
    }
    double t0 = now();
    uint64_t errors = 0, rounds = 0;
    while (!stop_test && now() - t0 < secs) {
        usleep(250000);
        heat_sample(&h, &s);
        if (now() - last_mhz >= 1) { // the clock under load, once a second
            last_mhz = now();
            mhz = core_mhz_best();
            if (mhz > 0 && (!mhz_min || mhz < mhz_min)) mhz_min = mhz;
            if (mhz > mhz_max) mhz_max = mhz;
        }
        rounds = errors = 0;
        for (int i = 0; i < started; i++) rounds += w[i].rounds, errors += w[i].errors;
        char what[80];
        int n = snprintf(what, sizeof(what), "%llu rounds, %llu errors", (unsigned long long)rounds,
                         (unsigned long long)errors);
        if (mhz > 0) snprintf(what + n, sizeof(what) - n, ", %.2f GHz", mhz / 1000);
        progress("cpu", t0, secs, what, &s);
    }
    stop_test = 1;
    for (int i = 0; i < started; i++) pthread_join(w[i].t, 0);
    progress_done();
    double el = now() - t0;
    rounds = errors = 0;
    for (int i = 0; i < started; i++) rounds += w[i].rounds, errors += w[i].errors;
    for (int i = 0; i < nthreads; i++) free(w[i].ibuf), free(w[i].a); // also a thread that did not start
    free(w);
    char ht[64], cpus[48] = "", clock[64] = ", no clock reading in a virtual machine";
    heat_text(ht, sizeof(ht), &h);
    if (mhz0 > 0)
        snprintf(clock, sizeof(clock), ", clock %.2f GHz at start, %.2f-%.2f under load", mhz0 / 1000, mhz_min / 1000,
                 mhz_max / 1000);
    if (s.cpus > online) snprintf(cpus, sizeof(cpus), " (of %d the firmware lists)", s.cpus);
    result("cpu", errors == 0, "%.0f s, %d thread%s on %d CPU%s%s, %llu rounds, %llu wrong answers%s%s",
           el, started, started == 1 ? "" : "s", online, online == 1 ? "" : "s", cpus, (unsigned long long)rounds,
           (unsigned long long)errors, clock, ht);
}

// --- memory -------------------------------------------------------------------------

static long long free_kib(void) {
    FILE *f = fopen("/proc/meminfo", "r");
    char line[128];
    long long kib = -1;
    if (!f) return -1;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, "MemAvailable:", 13)) kib = atoll(line + 13);
    fclose(f);
    return kib;
}

#define CHUNK (64 * MIB)
static uint64_t *chunks[4096];
static int nchunks;
static uint64_t mem_errors;
static int shown;

static void mem_error(uint64_t *p, uint64_t want, const char *pattern) {
    mem_errors++;
    if (shown++ < MAX_SHOWN) {
        if (tty) progress_done();
        printf("  memory  error at %p: wrote %016llx, read %016llx (bits %016llx), %s\n", (void *)p,
               (unsigned long long)want, (unsigned long long)*(volatile uint64_t *)p,
               (unsigned long long)(want ^ *(volatile uint64_t *)p), pattern);
    }
}

// The value a pattern puts at word i of chunk c.
static uint64_t pattern_value(int pat, int c, uint64_t i, uint64_t *addr, uint64_t pass) {
    switch (pat) {
    case 0: return (uint64_t)addr;
    case 1: return ~(uint64_t)addr;
    case 2: return (i ^ (i >> 1)) & 1 ? 0x5555555555555555ULL : 0xAAAAAAAAAAAAAAAAULL;
    case 3: return (i ^ (i >> 1)) & 1 ? 0xAAAAAAAAAAAAAAAAULL : 0x5555555555555555ULL;
    case 4: return 1ULL << ((i + pass) & 63);
    default: return 0;
    }
}

static const char *const pattern_names[] = {"address", "inverse address", "checkerboard", "inverse checkerboard",
                                            "walking ones", "random"};
#define NPATTERNS 6

static void test_memory(int secs, long long want_mib) {
    struct sensors s;
    struct heat h = {0};
    read_sensors(&s);
    long long avail = free_kib() / 1024;
    if (want_mib <= 0) {
        // leave room for the rest of the system and the other tests
        long long reserve = avail / 8 > 64 ? avail / 8 : 64;
        want_mib = avail - reserve;
    }
    if (want_mib < 1) {
        result("memory", 0, "no free memory to test (%lld MiB available)", avail);
        return;
    }
    if (want_mib > 4096LL * (long long)(CHUNK / MIB)) want_mib = 4096LL * (long long)(CHUNK / MIB);
    // in 64 MiB pieces, so a fragmented address space still gives most of it
    uint64_t total = 0, want = (uint64_t)want_mib * MIB;
    nchunks = 0;
    while (total < want) {
        uint64_t n = want - total < CHUNK ? want - total : CHUNK;
        uint64_t *p = malloc(n);
        if (!p) break;
        chunks[nchunks++] = p;
        total += n;
    }
    if (!nchunks) {
        result("memory", 0, "could not allocate memory to test");
        return;
    }
    uint64_t words_last = (total - (uint64_t)(nchunks - 1) * CHUNK) / 8;
    double t0 = now(), last = 0;
    stop_test = 0;
    mem_errors = 0;
    shown = 0;
    int passes = 0;
    for (uint64_t pass = 0; !stop_test && now() - t0 < secs; pass++) {
        for (int pat = 0; pat < NPATTERNS && !stop_test && now() - t0 < secs; pat++) {
            uint64_t seed = 0x2545F4914F6CDD1DULL ^ (pass * 0x9E37 + 1);
            for (int verify = 0; verify < 2 && !stop_test; verify++) {
                uint64_t rs = seed;
                for (int c = 0; c < nchunks && !stop_test; c++) {
                    uint64_t *p = chunks[c], n = c == nchunks - 1 ? words_last : CHUNK / 8;
                    for (uint64_t i = 0; i < n; i++) {
                        uint64_t v = pat == 5 ? xorshift(&rs) : pattern_value(pat, c, i, &p[i], pass);
                        if (!verify) p[i] = v;
                        else if (p[i] != v) mem_error(&p[i], v, pattern_names[pat]);
                    }
                    if (now() - last >= 0.5) {
                        last = now();
                        heat_sample(&h, &s);
                        char what[96];
                        snprintf(what, sizeof(what), "pass %llu, %s %s, %llu errors", (unsigned long long)pass + 1,
                                 verify ? "checking" : "writing", pattern_names[pat], (unsigned long long)mem_errors);
                        progress("memory", t0, secs, what, &s);
                    }
                }
            }
        }
        if (!stop_test) passes++;
    }
    progress_done();
    double el = now() - t0;
    for (int c = 0; c < nchunks; c++) free(chunks[c]);
    char ht[64];
    heat_text(ht, sizeof(ht), &h);
    result("memory", mem_errors == 0, "%.0f s, %llu MiB of %lld MiB free, %d full pass%s, %llu errors%s", el,
           (unsigned long long)(total / MIB), avail, passes, passes == 1 ? "" : "es", (unsigned long long)mem_errors,
           ht);
}

// --- disks --------------------------------------------------------------------------

// A partition is named after its disk with p and a number (sata1p1).
static int is_partition(const char *name) {
    const char *p = strrchr(name, 'p');
    if (!p || p == name || !p[1]) return 0;
    for (const char *c = p + 1; *c; c++)
        if (*c < '0' || *c > '9') return 0;
    return p[-1] >= '0' && p[-1] <= '9';
}

static int list_disks(char names[][32], int max) {
    DIR *d = opendir("/dev");
    int n = 0;
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        char path[300];
        struct stat st;
        snprintf(path, sizeof(path), "/dev/%s", e->d_name);
        if (stat(path, &st) || !S_ISBLK(st.st_mode) || is_partition(e->d_name)) continue;
        snprintf(names[n++], 32, "%s", e->d_name);
    }
    closedir(d);
    // in name order
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) {
            char t[32];
            memcpy(t, names[j], 32), memcpy(names[j], names[j - 1], 32), memcpy(names[j - 1], t, 32);
        }
    return n;
}

static void test_disk(const char *name, int secs) {
    char path[64];
    struct sensors s;
    struct heat h = {0};
    read_sensors(&s);
    snprintf(path, sizeof(path), "/dev/%s", name);
    int fd = open(path, O_RDONLY); // read only, always
    if (fd < 0) {
        result("disk", 0, "%s: cannot open: %s", name, strerror(errno));
        return;
    }
    struct stat st;
    long long size = fstat(fd, &st) ? 0 : (long long)st.st_size;
    if (size <= 0) size = lseek(fd, 0, SEEK_END);
    if (size <= 0) {
        close(fd);
        result("disk", 0, "%s: size unknown", name);
        return;
    }
    char *buf = malloc(MIB);
    if (!buf) {
        close(fd);
        result("disk", 0, "%s: out of memory", name);
        return;
    }
    // three quarters of the time reading from the start, the rest at random
    double t0 = now(), seq_end = t0 + secs * 0.75, last = 0;
    long long off = 0, seq_bytes = 0, errors = 0, rnd = 0;
    stop_test = 0;
    while (!stop_test && now() < seq_end && off < size) {
        long long n = size - off < (long long)MIB ? size - off : (long long)MIB;
        lseek(fd, off, SEEK_SET);
        long r = read(fd, buf, n);
        if (r <= 0) {
            if (errors++ < MAX_SHOWN) {
                progress_done();
                printf("  disk    %s: read error at byte %lld: %s\n", name, off, r < 0 ? strerror(errno) : "short read");
            }
            off += n; // skip the bad megabyte
            continue;
        }
        off += r, seq_bytes += r;
        if (now() - last >= 0.5) {
            last = now();
            heat_sample(&h, &s);
            char what[96];
            snprintf(what, sizeof(what), "%s: %lld MiB read, %.0f MB/s", name, seq_bytes / (long long)MIB,
                     seq_bytes / 1e6 / (now() - t0));
            progress("disk", t0, secs, what, &s);
        }
    }
    double seq_time = now() - t0, t1 = now();
    uint64_t rs = 0x1234567 ^ (uint64_t)size;
    long long sectors = size / 4096;
    while (!stop_test && sectors > 0 && now() - t0 < secs) {
        long long at = (long long)(xorshift(&rs) % (uint64_t)sectors) * 4096;
        lseek(fd, at, SEEK_SET);
        if (read(fd, buf, 4096) != 4096) {
            if (errors++ < MAX_SHOWN) {
                progress_done();
                printf("  disk    %s: read error at byte %lld\n", name, at);
            }
        }
        rnd++;
        if (now() - last >= 0.5) {
            last = now();
            heat_sample(&h, &s);
            char what[96];
            snprintf(what, sizeof(what), "%s: %lld random reads", name, rnd);
            progress("disk", t0, secs, what, &s);
        }
    }
    double rnd_time = now() - t1;
    progress_done();
    free(buf);
    close(fd);
    char ht[64], rt[48] = "";
    heat_text(ht, sizeof(ht), &h);
    if (rnd && rnd_time > 0) snprintf(rt, sizeof(rt), ", %.0f random 4K reads/s", rnd / rnd_time);
    result("disk", errors == 0, "%s: %lld MiB read at %.1f MB/s%s%s, %lld read errors%s", name, seq_bytes / (long long)MIB,
           seq_time > 0 ? seq_bytes / 1e6 / seq_time : 0.0, off >= size ? " (whole disk)" : "", rt, errors, ht);
}

// --- write test (a scratch file on a mounted file system) ---------------------------

static void fill_block(uint64_t *b, uint64_t block) {
    uint64_t s = 0xD1B54A32D192ED03ULL ^ (block * 0x9E3779B97F4A7C15ULL) ^ 1;
    for (uint64_t i = 0; i < MIB / 8; i++) b[i] = xorshift(&s);
}

static void test_write(const char *dir, int secs, long long max_mib) {
    char path[512];
    struct sensors s;
    struct heat h = {0};
    read_sensors(&s);
    if (!strncmp(dir, "/dev", 4) || !strncmp(dir, "/proc", 5)) {
        result("write", 0, "%s: give a directory on a mounted file system, not a device", dir);
        return;
    }
    struct stat st;
    if (stat(dir, &st) || !S_ISDIR(st.st_mode)) {
        result("write", 0, "%s: not a directory", dir);
        return;
    }
    snprintf(path, sizeof(path), "%s/.stress-%d.tmp", dir, (int)getpid());
    int fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        result("write", 0, "%s: cannot create: %s", path, strerror(errno));
        return;
    }
    uint64_t *b = malloc(MIB), *r = malloc(MIB);
    if (!b || !r) {
        close(fd), unlink(path), free(b), free(r);
        result("write", 0, "out of memory");
        return;
    }
    // half the time writing, half reading back
    double t0 = now(), last = 0;
    long long blocks = 0, errors = 0;
    int full = 0;
    stop_test = 0;
    while (!stop_test && blocks < max_mib && now() - t0 < secs / 2.0) {
        fill_block(b, blocks);
        long w = write(fd, b, MIB);
        if (w != (long)MIB) {
            if (w >= 0 || errno == ENOSPC) full = 1; // the file system is full: test what fits
            else errors++, printf("  write   %s: write error: %s\n", path, strerror(errno));
            break;
        }
        blocks++;
        if (now() - last >= 0.5) {
            last = now();
            heat_sample(&h, &s);
            char what[96];
            snprintf(what, sizeof(what), "%lld MiB written", blocks);
            progress("write", t0, secs, what, &s);
        }
    }
    if (fsync(fd)) errors++;
    double wtime = now() - t0, t1 = now();
    lseek(fd, 0, SEEK_SET);
    long long bad = 0;
    for (long long k = 0; k < blocks && !stop_all; k++) {
        if (read(fd, r, MIB) != (long)MIB) {
            errors++;
            break;
        }
        fill_block(b, k);
        if (memcmp(b, r, MIB)) {
            if (bad++ < MAX_SHOWN) {
                progress_done();
                printf("  write   %s: MiB %lld read back different\n", path, k);
            }
        }
        if (now() - last >= 0.5) {
            last = now();
            char what[96];
            snprintf(what, sizeof(what), "checking %lld/%lld MiB", k, blocks);
            progress("write", t0, secs, what, &s);
        }
    }
    double rtime = now() - t1;
    progress_done();
    close(fd);
    if (unlink(path)) printf("  write   could not remove %s: %s\n", path, strerror(errno));
    free(b), free(r);
    char ht[64];
    heat_text(ht, sizeof(ht), &h);
    result("write", errors == 0 && bad == 0 && blocks > 0,
           "%s: %lld MiB written at %.1f MB/s, read back at %.1f MB/s, %lld bad, %lld I/O errors%s%s", dir, blocks,
           wtime > 0 ? blocks * MIB / 1e6 / wtime : 0.0, rtime > 0 ? blocks * MIB / 1e6 / rtime : 0.0, bad, errors,
           full ? " (file system full)" : "", ht);
}

// --- main ---------------------------------------------------------------------------

static void usage(void) {
    fprintf(stderr, "usage: stress [-t SECONDS] [-c] [-m] [-d] [-w DIR] [-M MiB] [-D DISK]... [-W MiB] [-j THREADS]\n"
                    "              [-l LIMIT_C] [-s]\n"
                    "  -c cpu  -m memory  -d disk reads (read only)  -w DIR scratch-file write test\n"
                    "  with no test named: -c -m -d, %d s each\n",
            30);
}

static void print_sensors(void) {
    struct sensors s;
    read_sensors(&s);
    printf("sensor: %s\n", s.source);
    if (s.have) printf("temperature: %d C\n", s.temp);
    if (s.tjmax) printf("tjmax: %d C\n", s.tjmax);
    if (!strcmp(s.source, "intel-dts")) printf("throttling: %s\n", s.throttling ? "yes" : "no");
    printf("cpus: %d listed, %d used by exs\n", s.cpus, count_cpus());
}

int main(int argc, char **argv) {
    int secs = 30, cpu = 0, mem = 0, disk = 0, threads = 0, ndisks = 0, limit = 0;
    long long mem_mib = 0, write_mib = 256;
    const char *write_dir = 0;
    char disks[MAX_DISKS][32];
    int c;
    while ((c = getopt(argc, argv, "t:cmdw:M:D:W:j:l:sh")) != -1) {
        switch (c) {
        case 't': secs = atoi(optarg); break;
        case 'c': cpu = 1; break;
        case 'm': mem = 1; break;
        case 'd': disk = 1; break;
        case 'w': write_dir = optarg; break;
        case 'M': mem_mib = atoll(optarg), mem = 1; break;
        case 'D': {
            const char *n = strncmp(optarg, "/dev/", 5) ? optarg : optarg + 5;
            if (ndisks < MAX_DISKS) snprintf(disks[ndisks++], 32, "%s", n);
            disk = 1;
            break;
        }
        case 'W': write_mib = atoll(optarg); break;
        case 'j': threads = atoi(optarg), cpu = 1; break;
        case 'l': limit = atoi(optarg); break;
        case 's': print_sensors(); return 0;
        default: usage(); return 2;
        }
    }
    if (optind < argc || secs <= 0 || write_mib <= 0) {
        usage();
        return 2;
    }
    if (!cpu && !mem && !disk && !write_dir) cpu = mem = disk = 1;
    tty = isatty(1);
    signal(SIGINT, on_sigint);

    struct sensors s;
    read_sensors(&s);
    temp_limit = limit ? limit : s.tjmax ? s.tjmax - 5 : 90;
    printf("stress: %d s per test; temperature: %s", secs, s.source);
    if (s.have) printf(", now %d C, limit %d C", s.temp, temp_limit);
    printf("; Ctrl-C stops\n");

    if (cpu && !stop_all) test_cpu(secs, threads);
    if (mem && !stop_all) test_memory(secs, mem_mib);
    if (disk && !stop_all) {
        if (!ndisks) ndisks = list_disks(disks, MAX_DISKS);
        if (!ndisks) result("disk", 1, "no disks found");
        for (int i = 0; i < ndisks && !stop_all; i++) test_disk(disks[i], secs);
    }
    if (write_dir && !stop_all) test_write(write_dir, secs, write_mib);

    int failed = 0;
    for (int i = 0; i < nresults; i++) failed += !results[i].ok;
    printf("stress: %s: %d test%s, %d failed%s\n", failed ? "FAIL" : "PASS", nresults, nresults == 1 ? "" : "s", failed,
           stop_all ? " (stopped with Ctrl-C)" : "");
    return failed ? 1 : 0;
}
