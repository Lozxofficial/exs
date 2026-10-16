// Making packages: a package description and its files, checked the way an
// install checks them, packed into a gzip'd ustar archive with .PKGINFO
// first, the same format tools/mkrepo.py writes.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "pkg.h"

static bool add_one(struct pkg_spec *s, const char *src, const char *dest, char *err, size_t errlen) {
    const char *why = pkg_check_dest(dest);
    if (why) {
        snprintf(err, errlen, "install path %s %s", dest, why);
        return false;
    }
    for (int i = 0; i < s->nfiles; i++)
        if (!strcmp(s->files[i].dest, dest)) {
            snprintf(err, errlen, "two files install as %s", dest);
            return false;
        }
    struct pkg_file *nf = realloc(s->files, (s->nfiles + 1) * sizeof(*nf));
    if (!nf) {
        snprintf(err, errlen, "out of memory");
        return false;
    }
    s->files = nf;
    snprintf(nf[s->nfiles].src, sizeof(nf->src), "%s", src);
    snprintf(nf[s->nfiles].dest, sizeof(nf->dest), "%s", dest);
    s->nfiles++;
    return true;
}

static bool add_tree(struct pkg_spec *s, const char *src, const char *dest, int depth, char *err, size_t errlen) {
    struct stat st;
    if (stat(src, &st) < 0) {
        snprintf(err, errlen, "%s: %s", src, strerror(errno));
        return false;
    }
    if (!S_ISDIR(st.st_mode)) return add_one(s, src, dest, err, errlen);
    if (depth > 16) {
        snprintf(err, errlen, "%s: folders nested too deep", src);
        return false;
    }
    DIR *d = opendir(src);
    if (!d) {
        snprintf(err, errlen, "%s: %s", src, strerror(errno));
        return false;
    }
    bool ok = true;
    for (struct dirent *e; ok && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char sub_src[512], sub_dest[256];
        int a = snprintf(sub_src, sizeof(sub_src), "%s/%s", src, e->d_name);
        int b = *dest ? snprintf(sub_dest, sizeof(sub_dest), "%s/%s", dest, e->d_name)
                      : snprintf(sub_dest, sizeof(sub_dest), "%s", e->d_name);
        if (a >= (int)sizeof(sub_src) || b >= (int)sizeof(sub_dest)) {
            snprintf(err, errlen, "%s: path too long", sub_src);
            ok = false;
        } else {
            ok = add_tree(s, sub_src, sub_dest, depth + 1, err, errlen);
        }
    }
    closedir(d);
    return ok;
}

bool pkg_spec_add(struct pkg_spec *s, const char *src, const char *dest, char *err, size_t errlen) {
    char d[256];
    snprintf(d, sizeof(d), "%s", dest);
    for (size_t n = strlen(d); n && d[n - 1] == '/';) d[--n] = 0; // a folder given as share/x/
    return add_tree(s, src, d, 0, err, errlen);
}

void pkg_spec_free(struct pkg_spec *s) {
    free(s->files);
    s->files = 0;
    s->nfiles = 0;
}

// --- source directories ----------------------------------------------------------------

bool pkg_spec_load(struct pkg_spec *s, const char *dir, char *err, size_t errlen) {
    memset(s, 0, sizeof(*s));
    char path[600];
    snprintf(path, sizeof(path), "%s/PKGINFO", dir);
    FILE *f = fopen(path, "r");
    if (!f) {
        snprintf(err, errlen, "%s: %s", path, strerror(errno));
        return false;
    }
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *val = colon + 1;
        while (*val == ' ' || *val == '\t') val++;
        char *key = line;
        while (*key == ' ') key++;
        if (!strcmp(key, "name")) snprintf(s->name, sizeof(s->name), "%s", val);
        else if (!strcmp(key, "version")) snprintf(s->version, sizeof(s->version), "%s", val);
        else if (!strcmp(key, "description")) snprintf(s->description, sizeof(s->description), "%s", val);
        else if (!strcmp(key, "depends")) snprintf(s->depends, sizeof(s->depends), "%s", val);
    }
    fclose(f);
    snprintf(path, sizeof(path), "%s/files", dir);
    struct stat st;
    if (stat(path, &st) == 0 && !pkg_spec_add(s, path, "", err, errlen)) {
        pkg_spec_free(s);
        return false;
    }
    return true;
}

// --- building --------------------------------------------------------------------------

static uint8_t *slurp(const char *path, size_t *len, uint32_t *mode) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) < 0 || S_ISDIR(st.st_mode)) {
        if (S_ISDIR(st.st_mode)) errno = EISDIR;
        close(fd);
        return 0;
    }
    uint8_t *buf = malloc(st.st_size ? st.st_size : 1);
    size_t got = 0;
    while (buf && got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, st.st_size - got);
        if (n <= 0) break;
        got += n;
    }
    close(fd);
    if (!buf || got != (size_t)st.st_size) {
        free(buf);
        errno = buf ? EIO : ENOMEM;
        return 0;
    }
    *len = got;
    *mode = st.st_mode & 0777;
    return buf;
}

static int by_dest(const void *a, const void *b) {
    return strcmp(((const struct pkg_file *)a)->dest, ((const struct pkg_file *)b)->dest);
}

uint8_t *pkg_build(const struct pkg_spec *s, size_t *len, char *err, size_t errlen) {
    const char *why;
    if ((why = pkg_check_name(s->name))) {
        snprintf(err, errlen, "the name %s", why);
        return 0;
    }
    if ((why = pkg_check_name(s->version))) {
        snprintf(err, errlen, "the version %s", why);
        return 0;
    }
    if (!s->description[0] || strchr(s->description, '\n')) {
        snprintf(err, errlen, "the description must be one line of text");
        return 0;
    }
    char deps[512];
    snprintf(deps, sizeof(deps), "%s", s->depends);
    for (char *save, *d = strtok_r(deps, " ,", &save); d; d = strtok_r(0, " ,", &save))
        if ((why = pkg_check_name(d)) || !strcmp(d, s->name)) {
            snprintf(err, errlen, "the dependency %s %s", d, why ? why : "is the package itself");
            return 0;
        }
    if (!s->nfiles) {
        snprintf(err, errlen, "the package has no files");
        return 0;
    }
    for (int i = 0; i < s->nfiles; i++)
        if ((why = pkg_check_dest(s->files[i].dest))) {
            snprintf(err, errlen, "install path %s %s", s->files[i].dest, why);
            return 0;
        }

    // read everything first: the installed size goes in .PKGINFO, which comes first
    struct pkg_file *files = malloc(s->nfiles * sizeof(*files));
    uint8_t **data = calloc(s->nfiles, sizeof(*data));
    size_t *sizes = calloc(s->nfiles, sizeof(*sizes));
    uint32_t *modes = calloc(s->nfiles, sizeof(*modes));
    uint8_t *out = 0;
    struct tar_writer t = {0};
    if (!files || !data || !sizes || !modes) {
        snprintf(err, errlen, "out of memory");
        goto done;
    }
    memcpy(files, s->files, s->nfiles * sizeof(*files));
    qsort(files, s->nfiles, sizeof(*files), by_dest); // the same input makes the same package
    size_t total = 0;
    for (int i = 0; i < s->nfiles; i++) {
        if (i && !strcmp(files[i].dest, files[i - 1].dest)) {
            snprintf(err, errlen, "two files install as %s", files[i].dest);
            goto done;
        }
        if (!(data[i] = slurp(files[i].src, &sizes[i], &modes[i]))) {
            snprintf(err, errlen, "%s: %s", files[i].src, strerror(errno));
            goto done;
        }
        // programs are executable whatever the disk they came from kept
        if (!strncmp(files[i].dest, "bin/", 4) || (modes[i] & 0111)) modes[i] = 0755;
        else modes[i] = 0644;
        total += sizes[i];
    }
    char info[1024];
    int n = snprintf(info, sizeof(info), "name: %s\nversion: %s\ndescription: %s\ndepends: %s\nsize: %zu\n", s->name,
                     s->version, s->description, s->depends, total);
    tar_add(&t, ".PKGINFO", '0', 0644, info, n);
    for (int i = 0; i < s->nfiles; i++) {
        // parent directories, each once, before the first file in them
        char dir[256];
        snprintf(dir, sizeof(dir), "%s", files[i].dest);
        for (char *slash = strchr(dir, '/'); slash; slash = strchr(slash + 1, '/')) {
            *slash = 0;
            bool seen = false;
            for (int j = 0; j < i && !seen; j++)
                seen = !strncmp(files[j].dest, dir, strlen(dir)) && files[j].dest[strlen(dir)] == '/';
            if (!seen) tar_add(&t, dir, '5', 0755, 0, 0);
            *slash = '/';
        }
        tar_add(&t, files[i].dest, '0', modes[i], data[i], sizes[i]);
    }
    tar_finish(&t);
    if (t.failed) {
        snprintf(err, errlen, "out of memory");
        goto done;
    }
    if (!(out = gzip_compress(t.buf, t.len, len))) snprintf(err, errlen, "out of memory");
done:
    for (int i = 0; data && i < s->nfiles; i++) free(data[i]);
    free(data);
    free(sizes);
    free(modes);
    free(files);
    free(t.buf);
    return out;
}
