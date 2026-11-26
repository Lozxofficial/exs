// The native methods of the class library (java/lib).
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "jvm.h"

#define N(name) static void name(Slot *a, Slot *r)

// --- java.lang.Object ---

N(object_getClass) {
    r->l = class_mirror(a[0].l->cls);
}
N(object_hashCode) {
    r->i = (int32_t)identity_hash(a[0].l);
}
N(object_clone) {
    Object *o = a[0].l;
    if (!o->cls->is_array && !is_subclass(o->cls, vm.c_cloneable)) {
        throw_new("java/lang/CloneNotSupportedException", java_name(o->cls));
        return;
    }
    r->l = clone_object(o);
}
N(object_nop) {
    (void)a;
    (void)r;
}

// --- java.lang.Class ---

static Class *self_class(Slot *a) {
    return mirror_class(a[0].l);
}
N(class_getName0) {
    Class *c = self_class(a);
    r->l = intern(new_string(java_name(c)));
}
N(class_getSimpleName0) {
    r->l = new_string(simple_name(self_class(a)));
}
N(class_getSuperclass) {
    Class *c = self_class(a);
    r->l = c->super && !(c->access & ACC_INTERFACE) && !c->is_primitive ? class_mirror(c->super) : 0;
}
N(class_isInstance) {
    r->i = instance_of(a[1].l, self_class(a));
}
N(class_isAssignableFrom) {
    Class *other = mirror_class(a[1].l);
    if (!other) {
        throw_new("java/lang/NullPointerException", 0);
        return;
    }
    r->i = is_subclass(other, self_class(a));
}
N(class_isArray) {
    r->i = self_class(a)->is_array;
}
N(class_isPrimitive) {
    r->i = self_class(a)->is_primitive;
}
N(class_isInterface) {
    r->i = (self_class(a)->access & ACC_INTERFACE) != 0;
}
N(class_getModifiers) {
    r->i = self_class(a)->access;
}
N(class_getComponentType) {
    Class *c = self_class(a);
    r->l = c->is_array ? class_mirror(c->elem_cls) : 0;
}
N(class_getInterfaces0) {
    Class *c = self_class(a);
    Object *arr = new_object_array(vm.c_class, c->ninterfaces);
    for (int i = 0; arr && i < c->ninterfaces; i++) ADATA(arr, Object *)[i] = class_mirror(c->interfaces[i]);
    r->l = arr;
}
N(class_isEnum0) {
    Class *c = self_class(a);
    r->i = (c->access & ACC_ENUM) && c->super == vm.c_enum;
}
N(class_isRecord0) {
    Class *c = self_class(a);
    r->i = c->super == vm.c_record;
}
N(class_forName0) {
    char *name = string_utf8(a[0].l);
    if (!name) {
        throw_new("java/lang/NullPointerException", 0);
        return;
    }
    for (char *p = name; *p; p++)
        if (*p == '.') *p = '/';
    Class *c = load_class(name);
    free(name);
    if (!c) {
        // NoClassDefFoundError becomes ClassNotFoundException
        Object *e = vm.exc;
        vm.exc = 0;
        (void)e;
        throw_new("java/lang/ClassNotFoundException", string_utf8(a[0].l));
        return;
    }
    if (a[1].i && !init_class(c)) return;
    r->l = class_mirror(c);
}
N(class_getPrimitiveClass) {
    char *n = string_utf8(a[0].l);
    static const char *names[] = {"boolean", "byte", "char", "short", "int", "long", "float", "double", "void"};
    static const char types[] = "ZBCSIJFDV";
    for (int i = 0; i < 9; i++)
        if (!strcmp(n, names[i])) r->l = class_mirror(primitive_class(types[i]));
    free(n);
}
N(class_getEnumConstants0) {
    Class *c = self_class(a);
    if (!init_class(c)) return;
    char desc[512];
    snprintf(desc, sizeof desc, "()[L%s;", c->name);
    Method *m = find_method(c, sym("values"), sym(desc));
    if (!m) return;
    *r = call(m, 0);
}
N(class_desiredAssertionStatus) {
    r->i = 0;
}
N(class_newInstance0) {
    Class *c = self_class(a);
    if (!init_class(c)) return;
    Method *m = find_method(c, sym("<init>"), sym("()V"));
    if (!m || (c->access & (ACC_ABSTRACT | ACC_INTERFACE))) {
        throw_new("java/lang/InstantiationException", java_name(c));
        return;
    }
    Object *o = alloc_object(c);
    if (!o) return;
    Slot args[1] = {{.l = o}};
    call(m, args);
    if (!vm.exc) r->l = o;
}

// --- java.lang.System, Runtime, Thread ---

N(system_arraycopy) {
    Object *src = a[0].l, *dst = a[2].l;
    int32_t sp = a[1].i, dp = a[3].i, n = a[4].i;
    if (!src || !dst) {
        throw_new("java/lang/NullPointerException", 0);
        return;
    }
    if (!src->cls->is_array || !dst->cls->is_array) {
        throw_new("java/lang/ArrayStoreException", "arraycopy: argument type mismatch");
        return;
    }
    Class *sc = src->cls, *dc = dst->cls;
    if (sc->elem_type != dc->elem_type) {
        throw_fmt("java/lang/ArrayStoreException", "arraycopy: type mismatch: can not copy %s[] into %s[]",
                  sc->elem_type == 'L' ? "object array" : java_name(sc->elem_cls),
                  dc->elem_type == 'L' ? "object array" : java_name(dc->elem_cls));
        return;
    }
    if (n < 0 || sp < 0 || dp < 0 || (int64_t)sp + n > ALEN(src) || (int64_t)dp + n > ALEN(dst)) {
        if (sp < 0 || (int64_t)sp + n > ALEN(src))
            throw_fmt("java/lang/ArrayIndexOutOfBoundsException",
                      "arraycopy: last source index %lld out of bounds for length %d", (long long)sp + n, ALEN(src));
        else
            throw_fmt("java/lang/ArrayIndexOutOfBoundsException",
                      "arraycopy: last destination index %lld out of bounds for length %d", (long long)dp + n,
                      ALEN(dst));
        return;
    }
    int es = sc->elem_size;
    if (sc->elem_type == 'L' && !is_subclass(sc->elem_cls, dc->elem_cls)) {
        Object **s = ADATA(src, Object *), **d = ADATA(dst, Object *);
        for (int32_t i = 0; i < n; i++) {
            Object *v = s[sp + i];
            if (v && !is_subclass(v->cls, dc->elem_cls)) {
                throw_fmt("java/lang/ArrayStoreException",
                          "arraycopy: element type mismatch: can not cast one of the elements of %s[] to the type "
                          "of the destination array, %s",
                          java_name(sc->elem_cls), java_name(dc->elem_cls));
                return;
            }
            d[dp + i] = v;
        }
        return;
    }
    memmove(((Array *)dst)->data + (size_t)dp * es, ((Array *)src)->data + (size_t)sp * es, (size_t)n * es);
}
N(system_currentTimeMillis) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    r->j = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
N(system_nanoTime) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    r->j = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
N(system_identityHashCode) {
    r->i = a[0].l ? (int32_t)identity_hash(a[0].l) : 0;
}
N(system_getenv0) {
    char *n = string_utf8(a[0].l);
    const char *v = n ? getenv(n) : 0;
    free(n);
    r->l = v ? new_string(v) : 0;
}
extern char **environ;
N(system_getenvAll) {
    int n = 0;
    while (environ && environ[n]) n++;
    Object *arr = new_object_array(vm.c_string, n);
    for (int i = 0; arr && i < n; i++) ADATA(arr, Object *)[i] = new_string(environ[i]);
    r->l = arr;
}
N(system_halt0) {
    fflush(stdout);
    exit(a[0].i);
}
// System.in, out and err are final: setIn, setOut and setErr store them here
static void set_system_stream(const char *name, const char *desc, Object *value) {
    Class *sys = load_class("java/lang/System");
    Field *f = sys ? find_field(sys, sym(name), sym(desc)) : 0;
    if (!f) fatal("java/lang/System has no field %s", name);
    sys->statics[f->slot].l = value;
}
N(system_setIn0) {
    set_system_stream("in", "Ljava/io/InputStream;", a[0].l);
}
N(system_setOut0) {
    set_system_stream("out", "Ljava/io/PrintStream;", a[0].l);
}
N(system_setErr0) {
    set_system_stream("err", "Ljava/io/PrintStream;", a[0].l);
}
// the initial system properties, as key/value pairs
N(system_initProperties) {
    char cwd[1024];
    if (!getcwd(cwd, sizeof cwd)) strcpy(cwd, "/");
    const char *home = getenv("HOME");
    const char *cp = getenv("EXS_JAVA_CLASSPATH");
    const char *props[] = {
        "java.version", "25",
        "java.version.date", "2025-09-16",
        "java.vendor", "exs",
        "java.vendor.url", "https://github.com/Lozxofficial/exs",
        "java.vm.name", "exs JVM",
        "java.vm.version", JVM_VERSION,
        "java.vm.vendor", "exs",
        "java.runtime.name", "exs Java Runtime",
        "java.runtime.version", "25+exs-" JVM_VERSION,
        "java.specification.version", "25",
        "java.vm.specification.version", "25",
        "java.class.version", "69.0",
        "java.home", java_home,
        "java.class.path", cp ? cp : ".",
        "os.name", "exs",
        "os.arch", "amd64",
        "os.version", "1.0",
        "file.separator", "/",
        "path.separator", ":",
        "line.separator", "\n",
        "file.encoding", "UTF-8",
        "native.encoding", "UTF-8",
        "stdout.encoding", "UTF-8",
        "user.dir", cwd,
        "user.home", home ? home : "/",
        "user.name", "root",
        "java.io.tmpdir", "/tmp",
    };
    extern const char **user_props;
    extern int nuser_props;
    int n = sizeof props / sizeof props[0];
    Object *arr = new_object_array(vm.c_string, n + nuser_props);
    for (int i = 0; arr && i < n + nuser_props; i++)
        ADATA(arr, Object *)[i] = new_string(i < n ? props[i] : user_props[i - n]);
    r->l = arr;
}
N(runtime_freeMemory) {
    r->j = (int64_t)heap_free();
}
N(runtime_totalMemory) {
    r->j = (int64_t)heap_total();
}
N(runtime_maxMemory) {
    r->j = (int64_t)heap_max();
}
N(runtime_gc) {
    gc();
}
N(runtime_availableProcessors) {
    r->i = 1;
}
N(thread_sleep0) {
    int64_t ms = a[0].j;
    struct timespec ts = {ms / 1000, (ms % 1000) * 1000000};
    nanosleep(&ts, 0);
}

// --- strings and numbers ---

N(string_intern) {
    r->l = intern(a[0].l);
}
N(float_floatToRawIntBits) {
    memcpy(&r->i, &a[0].f, 4);
}
N(float_intBitsToFloat) {
    memcpy(&r->f, &a[0].i, 4);
}
N(double_doubleToRawLongBits) {
    memcpy(&r->j, &a[0].d, 8);
}
N(double_longBitsToDouble) {
    memcpy(&r->d, &a[0].j, 8);
}
N(double_toString) {
    char buf[64];
    format_double(a[0].d, buf);
    r->l = new_string(buf);
}
N(float_toString) {
    char buf[64];
    format_float(a[0].f, buf);
    r->l = new_string(buf);
}

// Text of a Java floating point literal, checked; 0 when it is not one.
static char *number_text(Object *s) {
    char *t = string_utf8(s);
    if (!t) {
        throw_new("java/lang/NullPointerException", 0);
        return 0;
    }
    // Java trims whitespace and allows a trailing d/D/f/F
    char *p = t, *e = t + strlen(t);
    while (*p && (unsigned char)*p <= ' ') p++;
    while (e > p && (unsigned char)e[-1] <= ' ') e--;
    *e = 0;
    if (e > p && strchr("dDfF", e[-1]) && !(e - p >= 8 && !strcmp(e - 8, "Infinity"))) *--e = 0;
    memmove(t, p, e - p + 1);
    return t;
}

static bool parse_number(Slot *a, double *out) {
    char *t = number_text(a[0].l);
    if (!t) return false;
    const char *p = t;
    bool neg = *p == '-';
    if (*p == '+' || *p == '-') p++;
    bool ok = false;
    double v = 0;
    if (!strcmp(p, "NaN")) {
        v = __builtin_nan("");
        ok = true;
    } else if (!strcmp(p, "Infinity")) {
        v = __builtin_inf();
        ok = true;
    } else if (*p) {
        // digits, an optional point and fraction, an optional exponent
        const char *q = p;
        int digits = 0;
        while (*q >= '0' && *q <= '9') q++, digits++;
        if (*q == '.') {
            q++;
            while (*q >= '0' && *q <= '9') q++, digits++;
        }
        if (digits && (*q == 'e' || *q == 'E')) {
            q++;
            if (*q == '+' || *q == '-') q++;
            if (*q >= '0' && *q <= '9')
                while (*q >= '0' && *q <= '9') q++;
            else
                digits = 0;
        }
        if (digits && !*q) {
            v = strtod(p, 0);
            ok = true;
        }
    }
    if (!ok) {
        throw_fmt("java/lang/NumberFormatException", *t ? "For input string: \"%s\"" : "empty String", t);
        free(t);
        return false;
    }
    free(t);
    *out = neg ? -v : v;
    return true;
}
N(double_parseDouble) {
    double v;
    if (parse_number(a, &v)) r->d = v;
}
N(float_parseFloat) {
    double v;
    if (parse_number(a, &v)) r->f = (float)v;
}

// shortest digits and the decimal exponent, for java.util.Formatter: "d1d2d3...:exp"
N(os_shortestDigits) {
    char dig[40], buf[64];
    int exp;
    double d = a[0].d;
    if (d < 0) d = -d;
    shortest_digits(d, a[2].i ? 24 : 53, dig, &exp);
    snprintf(buf, sizeof buf, "%s:%d", dig, exp);
    r->l = new_string(buf);
}

// --- java.lang.Math ---

#define MATH1(fn)                                                                                                      \
    N(math_##fn) {                                                                                                     \
        r->d = fn(a[0].d);                                                                                             \
    }
MATH1(sin)
MATH1(cos)
MATH1(tan)
MATH1(asin)
MATH1(acos)
MATH1(atan)
MATH1(exp)
MATH1(log)
MATH1(log10)
MATH1(sqrt)
MATH1(cbrt)
MATH1(sinh)
MATH1(cosh)
MATH1(tanh)
MATH1(expm1)
MATH1(log1p)
N(math_atan2) {
    r->d = atan2(a[0].d, a[2].d);
}
N(math_hypot) {
    r->d = hypot(a[0].d, a[2].d);
}
N(math_IEEEremainder) {
    r->d = remainder(a[0].d, a[2].d);
}
N(math_pow) {
    double x = a[0].d, y = a[2].d;
    // Java: anything to the power 0 is 1, NaN otherwise propagates
    if (y == 0) r->d = 1;
    else if (y != y || x != x) r->d = __builtin_nan("");
    else r->d = pow(x, y);
}

// --- java.lang.Throwable ---

N(throwable_trace0) {
    r->l = stack_trace(a[0].l);
}

// --- java.lang.reflect.Array ---

N(array_newInstance0) {
    Class *c = mirror_class(a[0].l);
    if (!c) {
        throw_new("java/lang/NullPointerException", 0);
        return;
    }
    if (c == primitive_class('V')) {
        throw_new("java/lang/IllegalArgumentException", 0);
        return;
    }
    r->l = alloc_array(array_class(c), a[1].i);
}
N(array_getLength) {
    Object *o = a[0].l;
    if (!o) {
        throw_new("java/lang/NullPointerException", 0);
        return;
    }
    if (!o->cls->is_array) {
        throw_new("java/lang/IllegalArgumentException", "Argument is not an array");
        return;
    }
    r->i = ALEN(o);
}

// --- files and descriptors: jdk.internal.exs.OS ---

static char *path_arg(Slot *a) {
    char *p = string_utf8(a[0].l);
    if (!p) throw_new("java/lang/NullPointerException", 0);
    return p;
}

static bool byte_range(Object *b, int32_t off, int32_t len) {
    if (!b) {
        throw_new("java/lang/NullPointerException", 0);
        return false;
    }
    if (off < 0 || len < 0 || (int64_t)off + len > ALEN(b)) {
        throw_fmt("java/lang/IndexOutOfBoundsException", "Range [%d, %d + %d) out of bounds for length %d", off, off,
                  len, ALEN(b));
        return false;
    }
    return true;
}

N(os_write) {
    Object *b = a[1].l;
    int32_t off = a[2].i, len = a[3].i;
    if (!byte_range(b, off, len)) return;
    if (a[0].i == 1) fflush(stdout);
    int32_t done = 0;
    while (done < len) {
        ssize_t n = write(a[0].i, ADATA(b, uint8_t) + off + done, len - done);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            r->i = -1;
            return;
        }
        done += (int32_t)n;
    }
    r->i = done;
}
N(os_read) {
    Object *b = a[1].l;
    int32_t off = a[2].i, len = a[3].i;
    if (!byte_range(b, off, len)) return;
    if (!len) return;
    ssize_t n;
    do n = read(a[0].i, ADATA(b, uint8_t) + off, len);
    while (n < 0 && errno == EINTR);
    r->i = n == 0 ? -1 : n < 0 ? -2 : (int32_t)n;
}
N(os_open) {
    char *p = path_arg(a);
    if (!p) return;
    int mode = a[1].i;
    int flags = mode == 0 ? O_RDONLY : mode == 1 ? (O_WRONLY | O_CREAT | O_TRUNC) : (O_WRONLY | O_CREAT | O_APPEND);
    struct stat st;
    if (mode == 0 && !stat(p, &st) && S_ISDIR(st.st_mode)) {
        errno = EISDIR;
        r->i = -1;
    } else {
        r->i = open(p, flags, 0644);
    }
    free(p);
}
N(os_close) {
    r->i = close(a[0].i);
}
N(os_errorMessage) {
    r->l = new_string(strerror(errno));
}
N(os_isatty) {
    r->i = isatty(a[0].i);
}
// stat: -1 missing, 0 file, 1 directory
N(os_kind) {
    char *p = path_arg(a);
    if (!p) return;
    struct stat st;
    r->i = stat(p, &st) ? -1 : S_ISDIR(st.st_mode) ? 1 : 0;
    free(p);
}
N(os_length) {
    char *p = path_arg(a);
    if (!p) return;
    struct stat st;
    r->j = stat(p, &st) ? 0 : (int64_t)st.st_size;
    free(p);
}
N(os_lastModified) {
    char *p = path_arg(a);
    if (!p) return;
    struct stat st;
    r->j = stat(p, &st) ? 0 : (int64_t)st.st_mtime * 1000;
    free(p);
}
N(os_delete) {
    char *p = path_arg(a);
    if (!p) return;
    struct stat st;
    if (!stat(p, &st) && S_ISDIR(st.st_mode)) r->i = rmdir(p) == 0;
    else r->i = unlink(p) == 0;
    free(p);
}
N(os_mkdir) {
    char *p = path_arg(a);
    if (!p) return;
    r->i = mkdir(p, 0755) == 0;
    free(p);
}
N(os_rename) {
    char *p = path_arg(a), *q = string_utf8(a[1].l);
    if (p && q) r->i = rename(p, q) == 0;
    free(p);
    free(q);
}
N(os_list) {
    char *p = path_arg(a);
    if (!p) return;
    DIR *d = opendir(p);
    free(p);
    if (!d) return;
    char **names = 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        names = xrealloc(names, (n + 1) * sizeof(char *));
        names[n++] = strdup(e->d_name);
    }
    closedir(d);
    Object *arr = new_object_array(vm.c_string, n);
    for (int i = 0; i < n; i++) {
        if (arr) ADATA(arr, Object *)[i] = new_string(names[i]);
        free(names[i]);
    }
    free(names);
    r->l = arr;
}
N(os_cwd) {
    char buf[1024];
    r->l = new_string(getcwd(buf, sizeof buf) ? buf : "/");
}

// --- the table ---

static const struct {
    const char *cls, *name, *desc;
    NativeFn fn;
} natives[] = {
    {"java/lang/Object", "getClass", "()Ljava/lang/Class;", object_getClass},
    {"java/lang/Object", "hashCode", "()I", object_hashCode},
    {"java/lang/Object", "clone", "()Ljava/lang/Object;", object_clone},
    {"java/lang/Object", "notify", "()V", object_nop},
    {"java/lang/Object", "notifyAll", "()V", object_nop},
    {"java/lang/Class", "getName0", "()Ljava/lang/String;", class_getName0},
    {"java/lang/Class", "getSimpleName0", "()Ljava/lang/String;", class_getSimpleName0},
    {"java/lang/Class", "getSuperclass", "()Ljava/lang/Class;", class_getSuperclass},
    {"java/lang/Class", "isInstance", "(Ljava/lang/Object;)Z", class_isInstance},
    {"java/lang/Class", "isAssignableFrom", "(Ljava/lang/Class;)Z", class_isAssignableFrom},
    {"java/lang/Class", "isArray", "()Z", class_isArray},
    {"java/lang/Class", "isPrimitive", "()Z", class_isPrimitive},
    {"java/lang/Class", "isInterface", "()Z", class_isInterface},
    {"java/lang/Class", "getModifiers", "()I", class_getModifiers},
    {"java/lang/Class", "getComponentType", "()Ljava/lang/Class;", class_getComponentType},
    {"java/lang/Class", "getInterfaces0", "()[Ljava/lang/Class;", class_getInterfaces0},
    {"java/lang/Class", "isEnum0", "()Z", class_isEnum0},
    {"java/lang/Class", "isRecord0", "()Z", class_isRecord0},
    {"java/lang/Class", "forName0", "(Ljava/lang/String;Z)Ljava/lang/Class;", class_forName0},
    {"java/lang/Class", "getPrimitiveClass", "(Ljava/lang/String;)Ljava/lang/Class;", class_getPrimitiveClass},
    {"java/lang/Class", "getEnumConstants0", "()[Ljava/lang/Object;", class_getEnumConstants0},
    {"java/lang/Class", "desiredAssertionStatus", "()Z", class_desiredAssertionStatus},
    {"java/lang/Class", "newInstance0", "()Ljava/lang/Object;", class_newInstance0},
    {"java/lang/System", "arraycopy", "(Ljava/lang/Object;ILjava/lang/Object;II)V", system_arraycopy},
    {"java/lang/System", "currentTimeMillis", "()J", system_currentTimeMillis},
    {"java/lang/System", "nanoTime", "()J", system_nanoTime},
    {"java/lang/System", "identityHashCode", "(Ljava/lang/Object;)I", system_identityHashCode},
    {"java/lang/System", "getenv0", "(Ljava/lang/String;)Ljava/lang/String;", system_getenv0},
    {"java/lang/System", "getenvAll", "()[Ljava/lang/String;", system_getenvAll},
    {"java/lang/System", "halt0", "(I)V", system_halt0},
    {"java/lang/System", "setIn0", "(Ljava/io/InputStream;)V", system_setIn0},
    {"java/lang/System", "setOut0", "(Ljava/io/PrintStream;)V", system_setOut0},
    {"java/lang/System", "setErr0", "(Ljava/io/PrintStream;)V", system_setErr0},
    {"java/lang/System", "initProperties", "()[Ljava/lang/String;", system_initProperties},
    {"java/lang/Runtime", "freeMemory", "()J", runtime_freeMemory},
    {"java/lang/Runtime", "totalMemory", "()J", runtime_totalMemory},
    {"java/lang/Runtime", "maxMemory", "()J", runtime_maxMemory},
    {"java/lang/Runtime", "gc", "()V", runtime_gc},
    {"java/lang/Runtime", "availableProcessors", "()I", runtime_availableProcessors},
    {"java/lang/Thread", "sleep0", "(J)V", thread_sleep0},
    {"java/lang/String", "intern", "()Ljava/lang/String;", string_intern},
    {"java/lang/Float", "floatToRawIntBits", "(F)I", float_floatToRawIntBits},
    {"java/lang/Float", "intBitsToFloat", "(I)F", float_intBitsToFloat},
    {"java/lang/Float", "toString", "(F)Ljava/lang/String;", float_toString},
    {"java/lang/Float", "parseFloat", "(Ljava/lang/String;)F", float_parseFloat},
    {"java/lang/Double", "doubleToRawLongBits", "(D)J", double_doubleToRawLongBits},
    {"java/lang/Double", "longBitsToDouble", "(J)D", double_longBitsToDouble},
    {"java/lang/Double", "toString", "(D)Ljava/lang/String;", double_toString},
    {"java/lang/Double", "parseDouble", "(Ljava/lang/String;)D", double_parseDouble},
    {"java/lang/Math", "sin", "(D)D", math_sin},
    {"java/lang/Math", "cos", "(D)D", math_cos},
    {"java/lang/Math", "tan", "(D)D", math_tan},
    {"java/lang/Math", "asin", "(D)D", math_asin},
    {"java/lang/Math", "acos", "(D)D", math_acos},
    {"java/lang/Math", "atan", "(D)D", math_atan},
    {"java/lang/Math", "exp", "(D)D", math_exp},
    {"java/lang/Math", "log", "(D)D", math_log},
    {"java/lang/Math", "log10", "(D)D", math_log10},
    {"java/lang/Math", "sqrt", "(D)D", math_sqrt},
    {"java/lang/Math", "cbrt", "(D)D", math_cbrt},
    {"java/lang/Math", "sinh", "(D)D", math_sinh},
    {"java/lang/Math", "cosh", "(D)D", math_cosh},
    {"java/lang/Math", "tanh", "(D)D", math_tanh},
    {"java/lang/Math", "expm1", "(D)D", math_expm1},
    {"java/lang/Math", "log1p", "(D)D", math_log1p},
    {"java/lang/Math", "atan2", "(DD)D", math_atan2},
    {"java/lang/Math", "hypot", "(DD)D", math_hypot},
    {"java/lang/Math", "pow", "(DD)D", math_pow},
    {"java/lang/Math", "IEEEremainder", "(DD)D", math_IEEEremainder},
    {"java/lang/Throwable", "trace0", "()[Ljava/lang/StackTraceElement;", throwable_trace0},
    {"java/lang/reflect/Array", "newInstance0", "(Ljava/lang/Class;I)Ljava/lang/Object;", array_newInstance0},
    {"java/lang/reflect/Array", "getLength", "(Ljava/lang/Object;)I", array_getLength},
    {"jdk/internal/exs/OS", "write", "(I[BII)I", os_write},
    {"jdk/internal/exs/OS", "read", "(I[BII)I", os_read},
    {"jdk/internal/exs/OS", "open", "(Ljava/lang/String;I)I", os_open},
    {"jdk/internal/exs/OS", "close", "(I)I", os_close},
    {"jdk/internal/exs/OS", "errorMessage", "()Ljava/lang/String;", os_errorMessage},
    {"jdk/internal/exs/OS", "isatty", "(I)Z", os_isatty},
    {"jdk/internal/exs/OS", "kind", "(Ljava/lang/String;)I", os_kind},
    {"jdk/internal/exs/OS", "length", "(Ljava/lang/String;)J", os_length},
    {"jdk/internal/exs/OS", "lastModified", "(Ljava/lang/String;)J", os_lastModified},
    {"jdk/internal/exs/OS", "delete", "(Ljava/lang/String;)Z", os_delete},
    {"jdk/internal/exs/OS", "mkdir", "(Ljava/lang/String;)Z", os_mkdir},
    {"jdk/internal/exs/OS", "rename", "(Ljava/lang/String;Ljava/lang/String;)Z", os_rename},
    {"jdk/internal/exs/OS", "list", "(Ljava/lang/String;)[Ljava/lang/String;", os_list},
    {"jdk/internal/exs/OS", "cwd", "()Ljava/lang/String;", os_cwd},
    {"jdk/internal/exs/OS", "shortestDigits", "(DZ)Ljava/lang/String;", os_shortestDigits},
};

NativeFn find_native(const char *cls, const char *name, const char *desc) {
    for (size_t i = 0; i < sizeof natives / sizeof natives[0]; i++)
        if (!strcmp(natives[i].cls, cls) && !strcmp(natives[i].name, name) && !strcmp(natives[i].desc, desc))
            return natives[i].fn;
    return 0;
}
