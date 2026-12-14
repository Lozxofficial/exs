/* The exs functions under test, as renamed by unit.mk: exs_<name> for libc
 * and pkg code, kexs_<name> for kernel code. Types are the host's where the
 * two ABIs agree (both are x86-64 System V). */
#ifndef EXS_H
#define EXS_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* libc/src/string.c */
void *exs_memcpy(void *d, const void *s, size_t n);
void *exs_memmove(void *d, const void *s, size_t n);
void *exs_memset(void *d, int c, size_t n);
int exs_memcmp(const void *a, const void *b, size_t n);
void *exs_memchr(const void *s, int c, size_t n);
void *exs_memrchr(const void *s, int c, size_t n);
void *exs_memmem(const void *h, size_t hn, const void *n, size_t nn);
size_t exs_strlen(const char *s);
size_t exs_strnlen(const char *s, size_t max);
char *exs_strcpy(char *d, const char *s);
char *exs_stpcpy(char *d, const char *s);
char *exs_strncpy(char *d, const char *s, size_t n);
size_t exs_strlcpy(char *d, const char *s, size_t n);
size_t exs_strlcat(char *d, const char *s, size_t n);
char *exs_strcat(char *d, const char *s);
char *exs_strncat(char *d, const char *s, size_t n);
int exs_strcmp(const char *a, const char *b);
int exs_strncmp(const char *a, const char *b, size_t n);
int exs_strcasecmp(const char *a, const char *b);
int exs_strncasecmp(const char *a, const char *b, size_t n);
char *exs_strchr(const char *s, int c);
char *exs_strchrnul(const char *s, int c);
char *exs_strrchr(const char *s, int c);
char *exs_strstr(const char *h, const char *n);
size_t exs_strspn(const char *s, const char *accept);
size_t exs_strcspn(const char *s, const char *reject);
char *exs_strpbrk(const char *s, const char *accept);
char *exs_strtok_r(char *s, const char *delim, char **save);
char *exs_strtok(char *s, const char *delim);
char *exs_strsep(char **sp, const char *delim);
char *exs_strdup(const char *s);
char *exs_strndup(const char *s, size_t n);
char *exs_strerror(int err);
char *exs_strsignal(int sig);
int exs_isalnum(int c), exs_isalpha(int c), exs_isblank(int c), exs_iscntrl(int c), exs_isdigit(int c);
int exs_isgraph(int c), exs_islower(int c), exs_isprint(int c), exs_ispunct(int c), exs_isspace(int c);
int exs_isupper(int c), exs_isxdigit(int c), exs_tolower(int c), exs_toupper(int c);

/* libc/src/stdlib.c */
int exs_abs(int x);
long long exs_llabs(long long x);
unsigned long long exs_strtoull(const char *s, char **end, int base);
long long exs_strtoll(const char *s, char **end, int base);
long exs_strtol(const char *s, char **end, int base);
unsigned long exs_strtoul(const char *s, char **end, int base);
int exs_atoi(const char *s);
long double exs_strtold(const char *s, char **end);
double exs_strtod(const char *s, char **end);
void exs_qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
void *exs_bsearch(const void *key, const void *base, size_t n, size_t size, int (*cmp)(const void *, const void *));
void exs_srand(unsigned seed);
int exs_rand(void);
char *exs_getenv(const char *name);
int exs_putenv(char *s);
int exs_setenv(const char *name, const char *value, int overwrite);
int exs_unsetenv(const char *name);
int exs_clearenv(void);
char *exs_realpath(const char *path, char *resolved);
extern char **exs_environ;
extern int exs_errno;

/* libc/src/printf.c, libc/src/scanf.c */
int exs_snprintf(char *buf, size_t size, const char *fmt, ...);
int exs_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int exs_asprintf(char **out, const char *fmt, ...);
int exs_sscanf(const char *str, const char *fmt, ...);

/* libc/src/malloc.c */
void *exs_malloc(size_t n);
void *exs_calloc(size_t n, size_t size);
void *exs_realloc(void *p, size_t n);
void *exs_reallocarray(void *p, size_t n, size_t size);
void *exs_aligned_alloc(size_t align, size_t n);
int exs_posix_memalign(void **out, size_t align, size_t n);
void exs_free(void *p);
extern size_t unit_sbrk_limit; /* stubs.c */
extern int unit_mmap_fail;
extern int unit_stat_ok;

/* libc/src/math.c */
double exs_sqrt(double), exs_trunc(double), exs_floor(double), exs_ceil(double), exs_fmod(double, double);
double exs_modf(double, double *), exs_ldexp(double, int), exs_frexp(double, int *);
double exs_log(double), exs_log2(double), exs_log10(double), exs_exp(double), exs_pow(double, double);
double exs_sin(double), exs_cos(double), exs_atan2(double, double), exs_hypot(double, double);

/* libc/src/time.c */
struct exs_tm {
    int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst;
    long tm_gmtoff;
    const char *tm_zone;
};
long exs_time(long *t);
struct exs_tm *exs_gmtime_r(const long *t, struct exs_tm *tm);
long exs_timegm(struct exs_tm *tm);
size_t exs_strftime(char *buf, size_t size, const char *fmt, const struct exs_tm *tm);
struct exs_tm *exs_localtime_r(const long *t, struct exs_tm *tm);
long exs_mktime(struct exs_tm *tm);
int exs___timezone_parse(const char *s, long *offset);
extern long unit_clock_sec;
extern const char *unit_usr_timezone, *unit_etc_timezone;

/* user/pkg: sha256.c, inflate.c, tar.c */
void exs_sha256(const void *data, size_t len, uint8_t out[32]);
void exs_sha256_hex(const void *data, size_t len, char out[65]);
uint8_t *exs_gunzip(const uint8_t *in, size_t in_len, size_t *out_len, const char **err);
uint8_t *exs_inflate(const uint8_t *in, size_t in_len, size_t *out_len, const char **err);
struct exs_tar_entry {
    char path[256];
    char type;
    uint32_t mode;
    const uint8_t *data;
    size_t size;
};
int exs_tar_list(const uint8_t *tar, size_t len, struct exs_tar_entry **out);

/* user/pkg: deflate.c, pack.c */
uint8_t *exs_gzip_compress(const uint8_t *in, size_t len, size_t *out_len);
struct exs_tar_writer {
    uint8_t *buf;
    size_t len, cap;
    _Bool failed;
};
void exs_tar_add(struct exs_tar_writer *t, const char *path, char type, uint32_t mode, const void *data, size_t size);
void exs_tar_finish(struct exs_tar_writer *t);
const char *exs_pkg_check_name(const char *name);
const char *exs_pkg_check_dest(const char *dest);

/* kernel/lib/lib.c */
void *kexs_memset(void *d, int c, size_t n);
void *kexs_memcpy(void *d, const void *s, size_t n);
void *kexs_memmove(void *d, const void *s, size_t n);
int kexs_memcmp(const void *a, const void *b, size_t n);
size_t kexs_strlen(const char *s);
int kexs_strcmp(const char *a, const char *b);
int kexs_strncmp(const char *a, const char *b, size_t n);
char *kexs_strchr(const char *s, int c);
bool kexs_str_has_word(const char *s, const char *word);
bool kexs_acpi_s5_parse(const uint8_t *block, uint32_t len, uint8_t *slp_typa, uint8_t *slp_typb);
struct kexs_acpi_i2c_dev { /* kernel/arch/acpi.h: struct acpi_i2c_dev */
    char device[5];
    char hid[10];
    char controller[5];
    uint16_t addr;
    bool ten_bit;
    uint32_t speed;
    int hid_register;
};
int kexs_acpi_i2c_hid_scan(const uint8_t *block, uint32_t len, struct kexs_acpi_i2c_dev *out, int max);
bool kexs_acpi_device_adr(const uint8_t *block, uint32_t len, const char *name, uint32_t *adr);
bool kexs_acpi_device_mmio(const uint8_t *block, uint32_t len, const char *name, uint64_t *base);

/* desktop/exsd/layout.c: its own header, with the functions' renamed names */
#define layout_work_area exs_layout_work_area
#define layout_frame exs_layout_frame
#define layout_hit exs_layout_hit
#define layout_is_resize exs_layout_is_resize
#define layout_snap_zone exs_layout_snap_zone
#define layout_snap_rect exs_layout_snap_rect
#define layout_key_snap exs_layout_key_snap
#define layout_unsnap_x exs_layout_unsnap_x
#define layout_resize exs_layout_resize
#define layout_place_moved exs_layout_place_moved
#include "layout.h"

/* desktop/exsd/launcher.c */
#define launcher_parse exs_launcher_parse
#define launcher_match exs_launcher_match
#define launcher_rows exs_launcher_rows
#define launcher_selectable exs_launcher_selectable
#define launcher_move exs_launcher_move
#define launcher_scroll exs_launcher_scroll
#define launcher_rows_height exs_launcher_rows_height
#define launcher_remember exs_launcher_remember
#define launcher_edit exs_launcher_edit
#include "launcher.h"

/* desktop/exsd/settings.c */
#define settings_defaults exs_settings_defaults
#define settings_parse_line exs_settings_parse_line
#define settings_parse exs_settings_parse
#define settings_format exs_settings_format
#define settings_wallpaper_name exs_settings_wallpaper_name
#define settings_wallpaper_label exs_settings_wallpaper_label
#define settings_accent_name exs_settings_accent_name
#define settings_accent_label exs_settings_accent_label
#define settings_title_click_name exs_settings_title_click_name
#define settings_placement_name exs_settings_placement_name
#define settings_wallpaper_colors exs_settings_wallpaper_colors
#define settings_accent_color exs_settings_accent_color
#define settings_pointer_delta exs_settings_pointer_delta
#define settings_clock_format exs_settings_clock_format
#define settings_timezone_name exs_settings_timezone_name
#define settings_fit_name exs_settings_fit_name
#define settings_fit_label exs_settings_fit_label
/* desktop/exsd/image.c (settings.h includes image.h) */
#define image_decode exs_image_decode
#define image_free exs_image_free
#define image_place_rect exs_image_place_rect
#define image_draw exs_image_draw
#define image_load exs_image_load
#include "settings.h"
#include "exs_wire.h"

/* kernel/net/netconf.c */
struct kexs_netconf {
    _Bool is_static;
    uint32_t ip, mask, gateway, dns;
};
extern char kexs_hostname[65];
int kexs_netconf_parse(const char *text, struct kexs_netconf *out);
int kexs_hostname_parse(const char *text, char out[65]);

#endif
