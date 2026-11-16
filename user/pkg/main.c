// pkg: the exs package manager.
//
// A package is a gzip-compressed ustar archive: a .PKGINFO file describing
// it, plus its files laid out relative to /usr (bin/hello, share/...).
// A repository is a directory with packages and an INDEX listing each one
// with its version, dependencies and SHA-256, either on a disk or served
// over HTTP (tools/pkgserver.py). pkg finds repositories in /etc/pkg/repos
// and in /mnt/*/repo, installs into /usr (the persistent EXSDATA disk when
// there is one) and records what it installed in /usr/lib/pkg/installed/<name>.
// The INDEX of each HTTP repository is cached in /usr/lib/pkg/cache/: install,
// upgrade and update fetch it fresh, other commands use the cached copy.
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "pkg.h"

#define BOLD "\033[1m"
#define GREEN "\033[92m"
#define RED "\033[91m"
#define YELLOW "\033[93m"
#define GREY "\033[90m"
#define RESET "\033[0m"

struct pkg {
    char name[64], version[32], description[256], depends[512];
    char file[512];  // archive path (repository packages)
    char sha256[65]; // expected checksum (repository packages)
    long size;       // installed size in bytes
    bool explicit_;  // installed on request, not only as a dependency
    long installed;  // install time
    char **files;    // installed files, relative to the root
    int nfiles;
};

static const char *root = "/usr";
static char db_dir[512], cache_dir[512];
static bool force, assume_yes;
static bool porcelain; // -p: list prints name, version, state and description separated by tabs
static bool refresh_indexes; // fetch the INDEX of HTTP repositories even when cached

// --- small helpers ---------------------------------------------------------------

static bool strcasestr_(const char *h, const char *n) {
    size_t len = strlen(n);
    for (; *h; h++)
        if (!strncasecmp(h, n, len)) return true;
    return !len;
}

static void die(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));
static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, RED "error:" RESET " ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

static uint8_t *read_file(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) < 0) {
        close(fd);
        return 0;
    }
    uint8_t *buf = malloc(st.st_size + 1);
    size_t got = 0;
    while (buf && got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, st.st_size - got);
        if (n <= 0) break;
        got += n;
    }
    close(fd);
    if (!buf || got != (size_t)st.st_size) {
        free(buf);
        errno = EIO;
        return 0;
    }
    buf[got] = 0;
    *len = got;
    return buf;
}

static int write_file(const char *path, const void *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    const uint8_t *p = data;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n <= 0) {
            close(fd);
            return -1;
        }
        p += n;
        len -= n;
    }
    return close(fd);
}

static int mkdirs(const char *path) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(buf, 0755) < 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    return mkdir(buf, 0755) < 0 && errno != EEXIST ? -1 : 0;
}

static bool exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

// Compares versions part by part: numbers numerically, the rest as text.
static int vercmp(const char *a, const char *b) {
    while (*a || *b) {
        while (*a == '.' || *a == '-') a++;
        while (*b == '.' || *b == '-') b++;
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
            if (x != y) return x < y ? -1 : 1;
        } else {
            const char *ea = a, *eb = b;
            while (*ea && *ea != '.' && *ea != '-' && !isdigit((unsigned char)*ea)) ea++;
            while (*eb && *eb != '.' && *eb != '-' && !isdigit((unsigned char)*eb)) eb++;
            size_t la = ea - a, lb = eb - b;
            int c = strncmp(a, b, la < lb ? la : lb);
            if (c) return c < 0 ? -1 : 1;
            if (la != lb) return la < lb ? -1 : 1;
            if (ea == a && eb == b) return *a ? 1 : *b ? -1 : 0; // stuck: compare what is left
            a = ea, b = eb;
        }
    }
    return 0;
}

static void human_size(long bytes, char *out, size_t n) {
    if (bytes < 1024) snprintf(out, n, "%ld B", bytes);
    else if (bytes < 1024 * 1024) snprintf(out, n, "%.1f KiB", bytes / 1024.0);
    else snprintf(out, n, "%.1f MiB", bytes / 1048576.0);
}

// --- package descriptions ("key: value" lines) --------------------------------------

static void set_field(struct pkg *p, const char *key, const char *val) {
    struct {
        const char *key;
        char *dst;
        size_t size;
    } fields[] = {
        {"name", p->name, sizeof(p->name)},       {"version", p->version, sizeof(p->version)},
        {"description", p->description, sizeof(p->description)}, {"depends", p->depends, sizeof(p->depends)},
        {"file", p->file, sizeof(p->file)},       {"sha256", p->sha256, sizeof(p->sha256)},
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++)
        if (!strcmp(key, fields[i].key)) {
            snprintf(fields[i].dst, fields[i].size, "%s", val);
            return;
        }
    if (!strcmp(key, "size")) p->size = atol(val);
    else if (!strcmp(key, "explicit")) p->explicit_ = atoi(val);
    else if (!strcmp(key, "installed")) p->installed = atol(val);
}

// Parses one record from *text (records are separated by blank lines).
// Returns false at the end. A "files:" line starts the file list.
static bool parse_record(char **text, struct pkg *p) {
    memset(p, 0, sizeof(*p));
    char *s = *text;
    while (*s == '\n') s++;
    if (!*s) return false;
    bool in_files = false;
    while (*s && *s != '\n') {
        char *end = strchrnul(s, '\n');
        char line[1024];
        snprintf(line, sizeof(line), "%.*s", (int)(end - s), s);
        s = *end ? end + 1 : end;
        if (in_files) {
            p->files = realloc(p->files, (p->nfiles + 1) * sizeof(char *));
            p->files[p->nfiles++] = strdup(line);
            continue;
        }
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *val = colon + 1;
        while (*val == ' ') val++;
        if (!strcmp(line, "files")) in_files = true;
        else set_field(p, line, val);
    }
    *text = s;
    return p->name[0] != 0;
}

static void free_pkg(struct pkg *p) {
    for (int i = 0; i < p->nfiles; i++) free(p->files[i]);
    free(p->files);
    p->files = 0;
    p->nfiles = 0;
}

// Calls fn for each word in a space-separated list.
#define FOR_EACH_WORD(list, word)                                                                                    \
    for (char _buf[512], *_save, *word = (snprintf(_buf, sizeof(_buf), "%s", list), strtok_r(_buf, " ,", &_save)); \
         word; word = strtok_r(0, " ,", &_save))

// --- repositories -----------------------------------------------------------------

static struct pkg *available;
static int navailable;
struct repo {
    char where[256]; // a directory or an http:// URL
    int count;       // packages in its INDEX
    char note[160];  // for remote ones: where the INDEX came from, or why it is missing
};
static struct repo repos[16];
static int nrepos;

// Where the INDEX of a remote repository is cached: the URL with anything
// but letters and digits turned into '_'.
static void cache_path(const char *url, char *out, size_t size) {
    char name[256];
    size_t n = 0;
    for (const char *p = url + 7; *p && n < sizeof(name) - 1; p++) name[n++] = isalnum((unsigned char)*p) ? *p : '_';
    name[n] = 0;
    snprintf(out, size, "%s/%s.INDEX", cache_dir, name);
}

// The INDEX of an HTTP repository: fetched when asked to refresh or when
// there is no cached copy, else the cached copy.
static char *remote_index(const char *url, struct repo *r) {
    char cached[600], index_url[300];
    cache_path(url, cached, sizeof(cached));
    size_t len;
    char *text = 0;
    struct stat st;
    bool have_cache = stat(cached, &st) == 0;
    if (refresh_indexes || !have_cache) {
        snprintf(index_url, sizeof(index_url), "%s/INDEX", url);
        char err[256];
        text = (char *)http_get(index_url, &len, err, sizeof(err), 0, 0);
        if (text) {
            if (mkdirs(cache_dir) == 0) write_file(cached, text, len);
            snprintf(r->note, sizeof(r->note), "index fetched now");
            return text;
        }
        // only worth a warning when installing; `pkg repos` shows it otherwise
        if (refresh_indexes) fprintf(stderr, YELLOW "warning:" RESET " %s\n", err);
        snprintf(r->note, sizeof(r->note), "unreachable: %s", err);
    }
    if (!have_cache || !(text = (char *)read_file(cached, &len))) return 0;
    char when[64];
    time_t t = st.st_mtime;
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M UTC", gmtime(&t));
    if (refresh_indexes) fprintf(stderr, "         using the index cached on %s\n", when);
    else snprintf(r->note, sizeof(r->note), "index cached on %s (pkg update refreshes it)", when);
    return text;
}

static void add_repo(const char *where) {
    if (nrepos == 16) return;
    char loc[256];
    snprintf(loc, sizeof(loc), "%s", where);
    for (size_t l = strlen(loc); l > 1 && loc[l - 1] == '/';) loc[--l] = 0; // no trailing slash
    for (int i = 0; i < nrepos; i++)
        if (!strcmp(repos[i].where, loc)) return;
    struct repo *r = &repos[nrepos];
    memset(r, 0, sizeof(*r));
    snprintf(r->where, sizeof(r->where), "%s", loc);
    size_t len;
    char *text;
    if (is_url(loc)) {
        text = remote_index(loc, r);
        if (!text) { // still listed, so `pkg repos` can say what is wrong
            nrepos++;
            return;
        }
    } else {
        char index[512];
        snprintf(index, sizeof(index), "%s/INDEX", loc);
        if (!(text = (char *)read_file(index, &len))) return;
    }
    nrepos++;
    char *s = text;
    struct pkg p;
    while (parse_record(&s, &p)) {
        char full[512];
        snprintf(full, sizeof(full), "%s/%s", loc, p.file);
        snprintf(p.file, sizeof(p.file), "%s", full);
        available = realloc(available, (navailable + 1) * sizeof(struct pkg));
        available[navailable++] = p;
        r->count++;
    }
    free(text);
}

static void load_repos(void) {
    static bool loaded;
    if (loaded) return;
    loaded = true;
    size_t len;
    char *conf = (char *)read_file("/etc/pkg/repos", &len);
    if (conf) {
        for (char *save, *line = strtok_r(conf, "\n", &save); line; line = strtok_r(0, "\n", &save)) {
            while (*line == ' ') line++;
            char *end = line + strlen(line);
            while (end > line && (end[-1] == ' ' || end[-1] == '\r')) *--end = 0;
            if (*line && *line != '#') add_repo(line);
        }
        free(conf);
    }
    DIR *d = opendir("/mnt");
    if (d) {
        for (struct dirent *e; (e = readdir(d));) {
            if (e->d_name[0] == '.') continue;
            char dir[256];
            snprintf(dir, sizeof(dir), "/mnt/%s/repo", e->d_name);
            add_repo(dir);
        }
        closedir(d);
    }
}

// The newest version of a package across all repositories.
static struct pkg *find_available(const char *name) {
    load_repos();
    struct pkg *best = 0;
    for (int i = 0; i < navailable; i++)
        if (!strcmp(available[i].name, name) && (!best || vercmp(available[i].version, best->version) > 0))
            best = &available[i];
    return best;
}

// --- the installed-package database --------------------------------------------------

static bool load_installed(const char *name, struct pkg *p) {
    char path[600];
    snprintf(path, sizeof(path), "%s/%s", db_dir, name);
    size_t len;
    char *text = (char *)read_file(path, &len);
    if (!text) return false;
    char *s = text;
    bool ok = parse_record(&s, p);
    free(text);
    return ok;
}

static int list_installed(char names[][64], int max) {
    DIR *d = opendir(db_dir);
    if (!d) return 0;
    int n = 0;
    for (struct dirent *e; (e = readdir(d)) && n < max;)
        if (e->d_name[0] != '.' && !strstr(e->d_name, ".tmp")) snprintf(names[n++], 64, "%s", e->d_name);
    closedir(d);
    // sorted, so listings are stable
    qsort(names, n, 64, (int (*)(const void *, const void *))strcmp);
    return n;
}

static int save_installed(const struct pkg *p) {
    char path[600], tmp[620];
    snprintf(path, sizeof(path), "%s/%s", db_dir, p->name);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fprintf(f, "name: %s\nversion: %s\ndescription: %s\ndepends: %s\nsize: %ld\nexplicit: %d\ninstalled: %ld\nfiles:\n",
            p->name, p->version, p->description, p->depends, p->size, p->explicit_, p->installed);
    for (int i = 0; i < p->nfiles; i++) fprintf(f, "%s\n", p->files[i]);
    if (fclose(f) != 0) return -1;
    return rename(tmp, path);
}

// Which installed package owns a file (relative path), if any.
static bool owner_of(const char *rel, const char *except, char *owner) {
    char names[256][64];
    int n = list_installed(names, 256);
    for (int i = 0; i < n; i++) {
        if (except && !strcmp(names[i], except)) continue;
        struct pkg p;
        if (!load_installed(names[i], &p)) continue;
        bool found = false;
        for (int j = 0; j < p.nfiles && !found; j++) found = !strcmp(p.files[j], rel);
        free_pkg(&p);
        if (found) {
            snprintf(owner, 64, "%s", names[i]);
            return true;
        }
    }
    return false;
}

// --- installing ----------------------------------------------------------------------

struct archive {
    uint8_t *tar;
    struct tar_entry *entries;
    int count;
    struct pkg info;
};

// Opens a package file: checks the checksum (when known), unpacks it and
// reads .PKGINFO. Returns false with a message printed.
static bool open_archive(const char *path, const char *sha, struct archive *a) {
    size_t len;
    uint8_t *raw;
    if (is_url(path)) {
        char err[256];
        if (!(raw = http_get(path, &len, err, sizeof(err), 0, 0))) {
            fprintf(stderr, RED "error:" RESET " %s\n", err);
            return false;
        }
    } else if (!(raw = read_file(path, &len))) {
        fprintf(stderr, RED "error:" RESET " %s: %s\n", path, strerror(errno));
        return false;
    }
    if (sha && *sha) {
        char got[65];
        sha256_hex(raw, len, got);
        if (strcmp(got, sha)) {
            fprintf(stderr, RED "error:" RESET " %s: checksum mismatch (the file is damaged)\n", path);
            free(raw);
            return false;
        }
    }
    const char *err;
    size_t tar_len;
    a->tar = gunzip(raw, len, &tar_len, &err);
    free(raw);
    if (!a->tar) {
        fprintf(stderr, RED "error:" RESET " %s: %s\n", path, err);
        return false;
    }
    a->count = tar_list(a->tar, tar_len, &a->entries);
    if (a->count < 0) {
        fprintf(stderr, RED "error:" RESET " %s: not a valid package archive\n", path);
        free(a->tar);
        return false;
    }
    memset(&a->info, 0, sizeof(a->info));
    for (int i = 0; i < a->count; i++) {
        if (strcmp(a->entries[i].path, ".PKGINFO")) continue;
        char *text = strndup((const char *)a->entries[i].data, a->entries[i].size);
        char *s = text;
        parse_record(&s, &a->info);
        free(text);
    }
    if (!a->info.name[0] || !a->info.version[0]) {
        fprintf(stderr, RED "error:" RESET " %s: no .PKGINFO with a name and version\n", path);
        free(a->entries);
        free(a->tar);
        return false;
    }
    return true;
}

static void close_archive(struct archive *a) {
    free(a->entries);
    free(a->tar);
    free_pkg(&a->info);
}

static bool safe_path(const char *rel) {
    if (rel[0] == '/' || !strncmp(rel, "../", 3) || strstr(rel, "/../") || !strcmp(rel, "..")) return false;
    return strncmp(rel, "lib/pkg/", 8) != 0; // never let a package touch the database
}

// Installs an opened archive. `old` is the installed version being
// replaced, if any. Returns true on success.
static bool install_archive(struct archive *a, struct pkg *old, bool explicit_) {
    struct pkg *p = &a->info;
    // check everything before writing anything
    for (int i = 0; i < a->count; i++) {
        struct tar_entry *e = &a->entries[i];
        if (!strcmp(e->path, ".PKGINFO") || !e->path[0]) continue;
        if (!safe_path(e->path)) {
            fprintf(stderr, RED "error:" RESET " %s: unsafe path in package: %s\n", p->name, e->path);
            return false;
        }
        if (e->type == '5') continue;
        char full[600], owner[64];
        snprintf(full, sizeof(full), "%s/%s", root, e->path);
        if (owner_of(e->path, p->name, owner)) {
            fprintf(stderr, RED "error:" RESET " %s: /%s/%s already belongs to %s\n", p->name, root + 1, e->path, owner);
            return false;
        }
        bool ours = false;
        for (int j = 0; old && j < old->nfiles && !ours; j++) ours = !strcmp(old->files[j], e->path);
        if (!ours && exists(full) && !force) {
            fprintf(stderr, RED "error:" RESET " %s: %s exists and belongs to no package (use -f to overwrite)\n",
                    p->name, full);
            return false;
        }
    }
    p->nfiles = 0;
    p->size = 0;
    for (int i = 0; i < a->count; i++) {
        struct tar_entry *e = &a->entries[i];
        if (!strcmp(e->path, ".PKGINFO") || !e->path[0]) continue;
        char full[600];
        snprintf(full, sizeof(full), "%s/%s", root, e->path);
        if (e->type == '5') {
            if (mkdirs(full) < 0) {
                fprintf(stderr, RED "error:" RESET " %s: %s\n", full, strerror(errno));
                return false;
            }
            continue;
        }
        char *slash = strrchr(full, '/');
        *slash = 0;
        int r = mkdirs(full);
        *slash = '/';
        // write next to the target, then rename over it
        char tmp[620];
        snprintf(tmp, sizeof(tmp), "%s.pkgnew", full);
        if (r < 0 || write_file(tmp, e->data, e->size) < 0 || rename(tmp, full) < 0) {
            fprintf(stderr, RED "error:" RESET " %s: %s\n", full, strerror(errno));
            unlink(tmp);
            return false;
        }
        p->files = realloc(p->files, (p->nfiles + 1) * sizeof(char *));
        p->files[p->nfiles++] = strdup(e->path);
        p->size += e->size;
    }
    // an upgrade drops files the new version no longer has
    for (int j = 0; old && j < old->nfiles; j++) {
        bool kept = false;
        for (int i = 0; i < p->nfiles && !kept; i++) kept = !strcmp(p->files[i], old->files[j]);
        if (kept) continue;
        char full[600];
        snprintf(full, sizeof(full), "%s/%s", root, old->files[j]);
        unlink(full);
    }
    p->explicit_ = explicit_;
    p->installed = time(0);
    if (save_installed(p) < 0) {
        fprintf(stderr, RED "error:" RESET " cannot record %s in %s: %s\n", p->name, db_dir, strerror(errno));
        return false;
    }
    return true;
}

// The install plan: packages in dependency order.
struct step {
    struct pkg *pkg; // a repository entry, or `local` for a package file
    struct pkg local;
    bool explicit_;
};
static struct step plan[128];
static int nplan;

// Adds name (and first, its dependencies) to the plan.
static bool resolve(const char *name, bool explicit_, bool upgrade, int depth) {
    if (depth > 32) {
        fprintf(stderr, RED "error:" RESET " dependency loop involving %s\n", name);
        return false;
    }
    for (int i = 0; i < nplan; i++)
        if (plan[i].pkg && !strcmp(plan[i].pkg->name, name)) {
            plan[i].explicit_ |= explicit_;
            return true;
        }
    struct pkg cur;
    bool installed = load_installed(name, &cur);
    struct pkg *avail = find_available(name);
    if (installed) {
        bool newer = avail && vercmp(avail->version, cur.version) > 0;
        free_pkg(&cur);
        if (!upgrade || !newer) {
            if (explicit_ && !upgrade) printf("%s is already installed (%s)\n", name, cur.version);
            if (explicit_ && !cur.explicit_) { // remember that it was asked for now
                load_installed(name, &cur);
                cur.explicit_ = true;
                save_installed(&cur);
                free_pkg(&cur);
            }
            return true;
        }
    }
    if (!avail) {
        fprintf(stderr, RED "error:" RESET " no package called %s in any repository\n", name);
        return false;
    }
    FOR_EACH_WORD(avail->depends, dep) {
        if (!resolve(dep, false, false, depth + 1)) return false;
    }
    if (nplan == 128) return false;
    plan[nplan].pkg = avail;
    plan[nplan++].explicit_ = explicit_;
    return true;
}

static bool confirm(const char *question) {
    if (assume_yes || !isatty(0)) return true;
    printf("%s [Y/n] ", question);
    fflush(stdout);
    char answer[16];
    if (!fgets(answer, sizeof(answer), stdin)) return false;
    return answer[0] == '\n' || answer[0] == 'y' || answer[0] == 'Y';
}

static int run_plan(const char *verb) {
    if (!nplan) {
        printf("Nothing to do.\n");
        return 0;
    }
    long total = 0;
    printf(BOLD "%s:" RESET "\n", verb);
    for (int i = 0; i < nplan; i++) {
        struct pkg *p = plan[i].pkg;
        struct pkg old;
        bool upgrading = load_installed(p->name, &old);
        char sz[32];
        human_size(p->size, sz, sizeof(sz));
        printf("  %-16s %-10s %10s", p->name, p->version, sz);
        if (upgrading) printf("  " GREY "(from %s)" RESET, old.version), free_pkg(&old);
        else if (!plan[i].explicit_) printf("  " GREY "(dependency)" RESET);
        printf("\n");
        total += p->size;
    }
    char sz[32];
    human_size(total, sz, sizeof(sz));
    printf("Total installed size: %s\n", sz);
    if (!confirm("Proceed?")) return 1;
    for (int i = 0; i < nplan; i++) {
        struct archive a;
        if (!open_archive(plan[i].pkg->file, plan[i].pkg->sha256, &a)) return 1;
        struct pkg old;
        bool had = load_installed(a.info.name, &old);
        bool explicit_ = plan[i].explicit_ || (had && old.explicit_);
        printf("(%d/%d) %s %s %s... ", i + 1, nplan, had ? "upgrading" : "installing", a.info.name,
               a.info.version);
        fflush(stdout);
        bool ok = install_archive(&a, had ? &old : 0, explicit_);
        if (had) free_pkg(&old);
        printf("%s\n", ok ? GREEN "done" RESET : RED "failed" RESET);
        close_archive(&a);
        if (!ok) return 1;
    }
    return 0;
}

static int cmd_install(int argc, char **argv) {
    for (int i = 0; i < argc; i++) {
        const char *arg = argv[i];
        if (strchr(arg, '/') || strstr(arg, ".pkg")) { // a package file
            struct archive a;
            if (!open_archive(arg, 0, &a)) return 1;
            FOR_EACH_WORD(a.info.depends, dep) {
                if (!resolve(dep, false, false, 1)) return 1;
            }
            if (nplan == 128) return 1;
            struct step *st = &plan[nplan++];
            st->local = a.info; // .PKGINFO has no file list, so nothing is shared
            a.info.files = 0;
            snprintf(st->local.file, sizeof(st->local.file), "%s", arg);
            st->local.sha256[0] = 0; // a file given by hand has no index entry to check against
            st->pkg = &st->local;
            st->explicit_ = true;
            close_archive(&a);
            continue;
        }
        if (!resolve(arg, true, false, 0)) return 1;
    }
    return run_plan("Installing");
}

static int cmd_upgrade(void) {
    char names[256][64];
    int n = list_installed(names, 256);
    for (int i = 0; i < n; i++)
        if (!resolve(names[i], false, true, 0)) return 1;
    if (!nplan) {
        printf("Everything is up to date.\n");
        return 0;
    }
    return run_plan("Upgrading");
}

// --- removing ----------------------------------------------------------------------

static int by_depth(const void *a, const void *b) {
    // longer paths first, so directories empty out before their parents
    return (int)strlen(*(char *const *)b) - (int)strlen(*(char *const *)a);
}

static bool remove_one(const char *name) {
    struct pkg p;
    if (!load_installed(name, &p)) {
        fprintf(stderr, RED "error:" RESET " %s is not installed\n", name);
        return false;
    }
    printf("removing %s %s... ", p.name, p.version);
    fflush(stdout);
    char **dirs = malloc((p.nfiles + 1) * sizeof(char *));
    int ndirs = 0;
    for (int i = 0; i < p.nfiles; i++) {
        char full[600];
        snprintf(full, sizeof(full), "%s/%s", root, p.files[i]);
        unlink(full);
        char *slash = strrchr(p.files[i], '/');
        if (slash) { // remember parent directories to tidy up
            *slash = 0;
            dirs[ndirs++] = strdup(p.files[i]);
        }
    }
    qsort(dirs, ndirs, sizeof(char *), by_depth);
    for (int i = 0; i < ndirs; i++) {
        // walk up: share/fortune, then share
        for (char *d = dirs[i]; *d;) {
            char full[600];
            snprintf(full, sizeof(full), "%s/%s", root, d);
            if (strcmp(d, "bin") && strcmp(d, "lib") && strcmp(d, "share") && rmdir(full) < 0) break;
            char *slash = strrchr(d, '/');
            if (!slash) break;
            *slash = 0;
        }
        free(dirs[i]);
    }
    free(dirs);
    char path[600];
    snprintf(path, sizeof(path), "%s/%s", db_dir, name);
    unlink(path);
    free_pkg(&p);
    printf(GREEN "done" RESET "\n");
    return true;
}

// Names of installed packages that depend on `name`, excluding `except`.
static int dependents(const char *name, char *const *except, int nexcept, char *out, size_t size) {
    char names[256][64];
    int n = list_installed(names, 256), count = 0;
    out[0] = 0;
    for (int i = 0; i < n; i++) {
        bool skip = false;
        for (int j = 0; j < nexcept; j++) skip |= !strcmp(names[i], except[j]);
        if (skip) continue;
        struct pkg p;
        if (!load_installed(names[i], &p)) continue;
        FOR_EACH_WORD(p.depends, dep) {
            if (!strcmp(dep, name)) {
                if (count++) strncat(out, ", ", size - strlen(out) - 1);
                strncat(out, names[i], size - strlen(out) - 1);
            }
        }
        free_pkg(&p);
    }
    return count;
}

static int cmd_remove(int argc, char **argv) {
    for (int i = 0; i < argc; i++) {
        char who[512];
        if (!force && dependents(argv[i], argv, argc, who, sizeof(who))) {
            fprintf(stderr, RED "error:" RESET " %s is needed by %s (remove those too, or use -f)\n", argv[i], who);
            return 1;
        }
        struct pkg p;
        if (!load_installed(argv[i], &p)) {
            char app[512];
            snprintf(app, sizeof(app), "/apps/%s", argv[i]);
            if (!strchr(argv[i], '/') && argv[i][0] != '.' && access(app, F_OK) == 0)
                fprintf(stderr, RED "error:" RESET " %s is a built-in app (%s): it is part of exs and can't be removed\n",
                        argv[i], app);
            else fprintf(stderr, RED "error:" RESET " %s is not installed\n", argv[i]);
            return 1;
        }
        free_pkg(&p);
    }
    int rc = 0;
    for (int i = 0; i < argc; i++)
        if (!remove_one(argv[i])) rc = 1;
    return rc;
}

static int cmd_autoremove(void) {
    int removed = 0;
    for (bool again = true; again;) {
        again = false;
        char names[256][64];
        int n = list_installed(names, 256);
        for (int i = 0; i < n; i++) {
            struct pkg p;
            if (!load_installed(names[i], &p)) continue;
            bool orphan = !p.explicit_;
            free_pkg(&p);
            char who[512];
            if (orphan && !dependents(names[i], 0, 0, who, sizeof(who))) {
                remove_one(names[i]);
                removed++;
                again = true;
            }
        }
    }
    if (!removed) printf("No unneeded packages.\n");
    return 0;
}

// --- queries ---------------------------------------------------------------------------

static int cmd_list(bool all) {
    if (all) {
        load_repos();
        for (int i = 0; i < navailable; i++) {
            struct pkg *p = &available[i];
            if (find_available(p->name) != p) continue; // only the newest of each
            struct pkg inst;
            bool have = load_installed(p->name, &inst);
            if (porcelain) {
                const char *state = !have ? "available" : vercmp(inst.version, p->version) < 0 ? "update" : "installed";
                printf("%s\t%s\t%s\t%s\n", p->name, p->version, state, p->description);
                if (have) free_pkg(&inst);
                continue;
            }
            printf(BOLD "%-16s" RESET " %-10s %s%s\n", p->name, p->version, p->description,
                   have ? (vercmp(inst.version, p->version) < 0 ? YELLOW " [installed, update available]" RESET
                                                                 : GREEN " [installed]" RESET)
                        : "");
            if (have) free_pkg(&inst);
        }
        return 0;
    }
    char names[256][64];
    int n = list_installed(names, 256);
    if (!n && !porcelain) printf("No packages installed. Try 'pkg list -a' or 'pkg search'.\n");
    for (int i = 0; i < n; i++) {
        struct pkg p;
        if (!load_installed(names[i], &p)) continue;
        if (porcelain) printf("%s\t%s\t%s\t%s\n", p.name, p.version, p.explicit_ ? "installed" : "dependency", p.description);
        else printf(BOLD "%-16s" RESET " %-10s %s%s\n", p.name, p.version, p.description,
               p.explicit_ ? "" : GREY " (dependency)" RESET);
        free_pkg(&p);
    }
    return 0;
}

static int cmd_search(const char *term) {
    load_repos();
    int found = 0;
    for (int i = 0; i < navailable; i++) {
        struct pkg *p = &available[i];
        if (find_available(p->name) != p) continue;
        if (!strcasestr_(p->name, term) && !strcasestr_(p->description, term)) continue;
        struct pkg inst;
        bool have = load_installed(p->name, &inst);
        if (have) free_pkg(&inst);
        printf(BOLD "%s" RESET " %s%s\n    %s\n", p->name, p->version, have ? GREEN " [installed]" RESET : "",
               p->description);
        found++;
    }
    if (!found) printf("No packages match '%s'.\n", term);
    return found ? 0 : 1;
}

static int cmd_info(const char *name) {
    struct pkg p;
    bool have = load_installed(name, &p);
    struct pkg *avail = find_available(name);
    if (!have && !avail) {
        fprintf(stderr, RED "error:" RESET " no package called %s\n", name);
        return 1;
    }
    struct pkg *show = have ? &p : avail;
    char sz[32];
    human_size(show->size, sz, sizeof(sz));
    printf(BOLD "Name:" RESET "         %s\n", show->name);
    printf(BOLD "Version:" RESET "      %s\n", show->version);
    printf(BOLD "Description:" RESET "  %s\n", show->description);
    printf(BOLD "Depends on:" RESET "   %s\n", show->depends[0] ? show->depends : "nothing");
    printf(BOLD "Size:" RESET "         %s\n", sz);
    if (have) {
        char when[64];
        time_t t = p.installed;
        strftime(when, sizeof(when), "%Y-%m-%d %H:%M UTC", gmtime(&t));
        printf(BOLD "Installed:" RESET "    %s%s\n", when, p.explicit_ ? "" : " (as a dependency)");
        char who[512];
        if (dependents(name, 0, 0, who, sizeof(who))) printf(BOLD "Needed by:" RESET "    %s\n", who);
        if (avail && vercmp(avail->version, p.version) > 0) printf(YELLOW "Update available: %s" RESET "\n", avail->version);
        free_pkg(&p);
    } else {
        printf(BOLD "Installed:" RESET "    no\n");
    }
    return 0;
}

static int cmd_files(const char *name) {
    struct pkg p;
    if (!load_installed(name, &p)) {
        fprintf(stderr, RED "error:" RESET " %s is not installed\n", name);
        return 1;
    }
    for (int i = 0; i < p.nfiles; i++) printf("%s/%s\n", root, p.files[i]);
    free_pkg(&p);
    return 0;
}

static int cmd_owner(const char *path) {
    const char *rel = path;
    size_t rl = strlen(root);
    if (!strncmp(rel, root, rl) && rel[rl] == '/') rel += rl + 1;
    char owner[64];
    if (!owner_of(rel, 0, owner)) {
        printf("%s belongs to no package\n", path);
        return 1;
    }
    printf("%s belongs to %s\n", path, owner);
    return 0;
}

static int cmd_repos(void) {
    load_repos();
    if (!nrepos) printf("No repositories found (looked in /etc/pkg/repos and /mnt/*/repo).\n");
    for (int i = 0; i < nrepos; i++) {
        printf("%s  (%d packages)\n", repos[i].where, repos[i].count);
        if (repos[i].note[0]) printf("    " GREY "%s" RESET "\n", repos[i].note);
    }
    return 0;
}

// Fetches the INDEX of every HTTP repository again.
static int cmd_update(void) {
    refresh_indexes = true;
    load_repos();
    int remote = 0, failed = 0;
    for (int i = 0; i < nrepos; i++) {
        if (!is_url(repos[i].where)) continue;
        remote++;
        bool ok = !strncmp(repos[i].note, "index fetched", 13);
        failed += !ok;
        if (ok) printf("%s  " GREEN "%d packages" RESET "\n", repos[i].where, repos[i].count);
    }
    if (!remote) printf("No http:// repositories in /etc/pkg/repos; disk repositories need no update.\n");
    return failed ? 1 : 0;
}

// --- making and publishing packages ------------------------------------------------------

static int cmd_create(const char *dir, const char *out) {
    struct pkg_spec spec;
    char err[512];
    if (!pkg_spec_load(&spec, dir, err, sizeof(err))) die("%s", err);
    size_t len;
    uint8_t *pkg = pkg_build(&spec, &len, err, sizeof(err));
    if (!pkg) die("%s: %s", dir, err);
    char path[512];
    if (out) snprintf(path, sizeof(path), "%s", out);
    else snprintf(path, sizeof(path), "%s-%s.pkg", spec.name, spec.version);
    if (write_file(path, pkg, len) < 0) die("%s: %s", path, strerror(errno));
    char sz[32];
    human_size(len, sz, sizeof(sz));
    printf("created %s: %s %s, %d file%s, %s\n", path, spec.name, spec.version, spec.nfiles,
           spec.nfiles == 1 ? "" : "s", sz);
    free(pkg);
    pkg_spec_free(&spec);
    return 0;
}

// The first http:// repository in /etc/pkg/repos: where packages get published.
static bool default_server(char *out, size_t size) {
    size_t len;
    char *conf = (char *)read_file("/etc/pkg/repos", &len);
    bool found = false;
    for (char *save, *line = conf ? strtok_r(conf, "\n", &save) : 0; line && !found; line = strtok_r(0, "\n", &save)) {
        line += strspn(line, " ");
        line[strcspn(line, " \r")] = 0;
        if (is_url(line)) snprintf(out, size, "%s", line), found = true;
    }
    free(conf);
    return found;
}

// The upload token: $PKG_TOKEN, else the first line of /etc/pkg/token.
static void upload_token(char *out, size_t size) {
    out[0] = 0;
    if (getenv("PKG_TOKEN")) {
        snprintf(out, size, "%s", getenv("PKG_TOKEN"));
        return;
    }
    size_t len;
    char *text = (char *)read_file("/etc/pkg/token", &len);
    if (!text) return;
    text[strcspn(text, "\r\n")] = 0;
    snprintf(out, size, "%s", text);
    free(text);
}

static int cmd_publish(const char *file, const char *server) {
    char url[300], token[256], msg[512];
    if (server) snprintf(url, sizeof(url), "%s", server);
    else if (!default_server(url, sizeof(url))) die("no http:// repository in /etc/pkg/repos; give the server: pkg publish %s http://host:8080", file);
    struct archive a;
    if (!open_archive(file, 0, &a)) return 1; // check it is a package before sending it
    printf("publishing %s %s to %s... ", a.info.name, a.info.version, url);
    fflush(stdout);
    close_archive(&a);
    size_t len;
    uint8_t *data = read_file(file, &len);
    if (!data) die("%s: %s", file, strerror(errno));
    upload_token(token, sizeof(token));
    char put_url[320];
    snprintf(put_url, sizeof(put_url), "%s%s", url, url[strlen(url) - 1] == '/' ? "" : "/");
    int status = http_put(put_url, token, data, len, msg, sizeof(msg));
    free(data);
    if (status >= 200 && status < 300) {
        printf(GREEN "done" RESET "\n%s\n", msg);
        return 0;
    }
    printf(RED "failed" RESET "\n");
    if (status == 401 || status == 403)
        fprintf(stderr, RED "error:" RESET " %s\n       (set PKG_TOKEN or put the server's token in /etc/pkg/token)\n", msg);
    else fprintf(stderr, RED "error:" RESET " %s\n", msg);
    return 1;
}

static void usage(void) {
    printf("usage: pkg [-y] [-f] [-p] command [args]\n"
           "  install name|file.pkg...  install packages and what they depend on\n"
           "  remove name...            remove packages\n"
           "  upgrade                   upgrade everything that has a newer version\n"
           "  autoremove                remove dependencies nothing needs any more\n"
           "  list [-a]                 installed packages (-a: everything available)\n"
           "  search text               find packages by name or description\n"
           "  info name                 details about a package\n"
           "  files name                files a package installed\n"
           "  owner path                which package a file belongs to\n"
           "  repos                     repositories in use\n"
           "  update                    fetch the package lists of http:// repositories\n"
           "  create dir [file.pkg]     make a package from dir/PKGINFO and dir/files/\n"
           "  publish file.pkg [url]    upload a package to a server (tools/pkgserver.py)\n"
           "  -y  answer yes to questions    -f  overwrite files / ignore dependents\n"
           "  -p  list: name, version, state and description separated by tabs, for programs\n");
}

int main(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "yfph")) != -1) {
        if (opt == 'y') assume_yes = true;
        else if (opt == 'f') force = true;
        else if (opt == 'p') porcelain = true;
        else {
            usage();
            return opt == 'h' ? 0 : 2;
        }
    }
    if (getenv("PKG_ROOT")) root = getenv("PKG_ROOT");
    snprintf(db_dir, sizeof(db_dir), "%s/lib/pkg/installed", root);
    snprintf(cache_dir, sizeof(cache_dir), "%s/lib/pkg/cache", root);
    if (optind >= argc) {
        usage();
        return 2;
    }
    const char *cmd = argv[optind];
    int nargs = argc - optind - 1;
    char **args = argv + optind + 1;
    bool writes = !strcmp(cmd, "install") || !strcmp(cmd, "remove") || !strcmp(cmd, "upgrade") ||
                  !strcmp(cmd, "autoremove");
    if (writes && mkdirs(db_dir) < 0) die("cannot create %s: %s", db_dir, strerror(errno));
    // installing wants the newest package lists
    refresh_indexes = !strcmp(cmd, "install") || !strcmp(cmd, "add") || !strcmp(cmd, "upgrade");
    if (!strcmp(cmd, "install") || !strcmp(cmd, "add")) {
        if (!nargs) die("install what? (pkg list -a shows what is available)");
        return cmd_install(nargs, args);
    }
    if (!strcmp(cmd, "remove") || !strcmp(cmd, "rm")) {
        if (!nargs) die("remove what?");
        return cmd_remove(nargs, args);
    }
    if (!strcmp(cmd, "upgrade")) return cmd_upgrade();
    if (!strcmp(cmd, "autoremove")) return cmd_autoremove();
    if (!strcmp(cmd, "list") || !strcmp(cmd, "ls")) return cmd_list(nargs && !strcmp(args[0], "-a"));
    if (!strcmp(cmd, "search")) return cmd_search(nargs ? args[0] : "");
    if (!strcmp(cmd, "info") && nargs) return cmd_info(args[0]);
    if (!strcmp(cmd, "files") && nargs) return cmd_files(args[0]);
    if (!strcmp(cmd, "owner") && nargs) return cmd_owner(args[0]);
    if (!strcmp(cmd, "repos")) return cmd_repos();
    if (!strcmp(cmd, "update")) return cmd_update();
    if (!strcmp(cmd, "create") && nargs) return cmd_create(args[0], nargs > 1 ? args[1] : 0);
    if (!strcmp(cmd, "publish") && nargs) return cmd_publish(args[0], nargs > 1 ? args[1] : 0);
    usage();
    return 2;
}
