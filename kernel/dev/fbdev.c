// /dev/fb0: the boot framebuffer for a display server. Opening it takes the
// screen from the text console until the file is closed; mmap(MAP_SHARED)
// maps the video memory write-combining.
#include "kernel.h"
#include "dev/console.h"
#include "dev/devices.h"
#include "fs/vfs.h"
#include "lib/errno.h"
#include "lib/spinlock.h"
#include "lib/uaccess.h"
#include "mm/mm.h"

// ioctl: struct exs_fb_info (see libc's exs/fb.h)
#define EXS_FB_GET_INFO 0x4600

struct exs_fb_info {
    uint32_t width, height, pitch, bpp;
    uint8_t red_shift, green_shift, blue_shift, _pad;
    uint32_t _pad2;
    uint64_t size; // bytes to map
};

static struct file *owner;

static int fb_open(struct vnode *vn, struct file *f) {
    if (!fbcon_info()) return -ENODEV;
    uint64_t fl = irq_save();
    int err = owner ? -EBUSY : 0;
    if (!err) owner = f;
    irq_restore(fl);
    if (!err) fbcon_hide(1);
    return err;
}

static void fb_release(struct vnode *vn, struct file *f) {
    if (f != owner) return;
    owner = 0;
    fbcon_hide(0);
}

static int fb_ioctl(struct vnode *vn, uint64_t req, uint64_t arg) {
    const struct framebuffer *fb = fbcon_info();
    if (req != EXS_FB_GET_INFO) return -ENOTTY;
    struct exs_fb_info info = {fb->width, fb->height, fb->pitch, fb->bpp, fb->red_shift, fb->green_shift,
                               fb->blue_shift, 0, 0, PAGE_UP((uint64_t)fb->pitch * fb->height)};
    return copy_to_user((void *)arg, &info, sizeof(info));
}

static int64_t fb_map_page(struct vnode *vn, uint64_t off, uint64_t *pte) {
    const struct framebuffer *fb = fbcon_info();
    if (off >= PAGE_UP((uint64_t)fb->pitch * fb->height)) return -EINVAL;
    *pte = PTE_PAT; // PAT entry 4: write-combining
    return (int64_t)(PAGE_DOWN(fb->phys) + off);
}

static const struct vnode_ops fb_ops = {
    .open = fb_open, .release = fb_release, .ioctl = fb_ioctl, .map_page = fb_map_page};

static struct vnode fb_vn = {.type = VCHR, .mode = 0660, .ops = &fb_ops};

void fbdev_init(struct vnode *dev) {
    fb_vn.ino = vfs_next_ino();
    ramfs_link(dev, "fb0", &fb_vn);
}
