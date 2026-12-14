// Unpacks a ustar archive (the initrd) into a directory tree.
#include "fs/vfs.h"
#include "lib/errno.h"

struct ustar {
    char name[100];
    char mode[8], uid[8], gid[8];
    char size[12], mtime[12];
    char checksum[8];
    char type;
    char linkname[100];
    char magic[6], version[2];
    char uname[32], gname[32];
    char devmajor[8], devminor[8];
    char prefix[155];
};

static uint64_t octal(const char *s, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n && s[i] >= '0' && s[i] <= '7'; i++) v = v * 8 + (s[i] - '0');
    return v;
}

static uint64_t linkname_len(const char *s) {
    uint64_t n = 0;
    while (n < 100 && s[n]) n++;
    return n;
}

// Creates every directory along `path` (like mkdir -p) and returns the last.
static struct vnode *mkdirs(struct vnode *root, const char *path) {
    struct vnode *vn = root;
    char part[NAME_MAX + 1];
    while (*path) {
        while (*path == '/') path++;
        int n = 0;
        while (*path && *path != '/' && n < NAME_MAX) part[n++] = *path++;
        part[n] = 0;
        if (!n || !strcmp(part, ".")) continue;
        struct vnode *next = vn->ops->lookup(vn, part);
        if (!next) next = vn->ops->create(vn, part, VDIR);
        if (IS_ERR(next) || next->type != VDIR) return 0;
        vn = next;
    }
    return vn;
}

int tar_unpack(struct vnode *root, const uint8_t *data, uint64_t size, bool dev) {
    int files = 0;
    for (uint64_t off = 0; off + 512 <= size;) {
        const struct ustar *h = (const struct ustar *)(data + off);
        if (!h->name[0]) break; // end-of-archive blocks
        if (memcmp(h->magic, "ustar", 5)) return -EINVAL;

        char path[PATH_MAX];
        if (h->prefix[0]) snprintf(path, sizeof(path), "%.155s/%.100s", h->prefix, h->name);
        else snprintf(path, sizeof(path), "%.100s", h->name);
        uint64_t fsize = octal(h->size, sizeof(h->size));
        uint32_t mode = octal(h->mode, sizeof(h->mode)) & 07777;
        const char *dt = path;
        if (dt[0] == '.' && dt[1] == '/') dt += 2;
        if (!strncmp(dt, "devtools", 8) && (!dt[8] || dt[8] == '/')) {
            if (!dev || h->type == '5') { // left out, or a directory made on the way anyway
                off += 512 + (h->type == '2' ? 0 : (fsize + 511) / 512 * 512);
                continue;
            }
            memmove(path, dt + 8, strlen(dt + 8) + 1);
        }

        if (h->type == '5') {
            struct vnode *d = mkdirs(root, path);
            if (d) d->mode = mode;
        } else if (h->type == '0' || h->type == 0 || h->type == '2') {
            char *slash = 0;
            for (char *p = path; *p; p++)
                if (*p == '/' && p[1]) slash = p;
            struct vnode *dir = root;
            const char *name = path;
            if (slash) {
                *slash = 0;
                dir = mkdirs(root, path);
                name = slash + 1;
            }
            if (dir) {
                bool link = h->type == '2'; // a symbolic link: its target is the contents
                struct vnode *vn = dir->ops->create(dir, name, link ? VLNK : VREG);
                if (link) {
                    if (!IS_ERR(vn)) vn->ops->write(vn, h->linkname, linkname_len(h->linkname), 0);
                    fsize = 0;
                } else if (!IS_ERR(vn)) {
                    vn->ops->write(vn, data + off + 512, fsize, 0);
                    vn->mode = mode;
                    files++;
                }
            }
        }
        off += 512 + (fsize + 511) / 512 * 512;
    }
    return files;
}
