// csc: the driver.
//   csc [options] file.cs...    compile to file.jar (run with java -jar file.jar)
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "csc.h"

const char *cur_file = "";
int nerrors;

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) fatal("out of memory");
    return p;
}
void *xcalloc(size_t n, size_t m) {
    void *p = calloc(n ? n : 1, m ? m : 1);
    if (!p) fatal("out of memory");
    return p;
}
void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) fatal("out of memory");
    return p;
}
char *xstrdup(const char *s) {
    return xstrndup(s, strlen(s));
}
char *xstrndup(const char *s, size_t n) {
    char *r = xmalloc(n + 1);
    memcpy(r, s, n);
    r[n] = 0;
    return r;
}
char *fmt(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    int n = vsnprintf(NULL, 0, f, ap);
    va_end(ap);
    char *r = xmalloc(n + 1);
    va_start(ap, f);
    vsnprintf(r, n + 1, f, ap);
    va_end(ap);
    return r;
}
void fatal(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    fprintf(stderr, "csc: ");
    vfprintf(stderr, f, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}
void error_at(int line, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    fprintf(stderr, "%s(%d): error: ", cur_file, line);
    vfprintf(stderr, f, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    nerrors++;
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) fatal("cannot open %s", path);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = xmalloc(n + 1);
    if (fread(s, 1, n, f) != (size_t)n) fatal("cannot read %s", path);
    s[n] = 0;
    fclose(f);
    return s;
}

static void usage(FILE *f) {
    fprintf(f, "Usage: csc [options] file.cs...\n"
               "Compiles C# to a jar for the exs JVM (java -jar file.jar).\n"
               "\n"
               "Options:\n"
               "  -o, -out:<file>    the jar to write (default: the first file's name with .jar)\n"
               "  -run               run the program after compiling (arguments after --)\n"
               "  -r <jar>           also read classes from this jar\n"
               "  -home <dir>        where lib/csc/System.jar and lib/java/rt.jar are\n"
               "  -version           print the version\n"
               "  -h, -help          print this help\n");
}

// <prefix>/bin/csc -> <prefix>
static char *home_from_argv0(const char *argv0) {
    char *env = getenv("CSC_HOME");
    if (env) return env;
    char buf[4096];
    const char *path = argv0;
    if (!strchr(argv0, '/')) {
        // search PATH
        const char *p = getenv("PATH");
        while (p && *p) {
            const char *e = strchr(p, ':');
            size_t n = e ? (size_t)(e - p) : strlen(p);
            snprintf(buf, sizeof buf, "%.*s/%s", (int)n, p, argv0);
            if (access(buf, X_OK) == 0) {
                path = buf;
                break;
            }
            p = e ? e + 1 : NULL;
        }
    }
    char *d = xstrdup(path);
    char *s = strrchr(d, '/');
    if (!s) return "/usr";
    *s = 0;
    s = strrchr(d, '/');
    if (s && !strcmp(s, "/bin")) {
        *s = 0;
        return d[0] ? d : "/";
    }
    if (!strcmp(d, "bin")) return ".";
    return "/usr";
}

int main(int argc, char **argv) {
    const char *out = NULL;
    const char *home = NULL;
    bool run = false;
    StrVec files = {0}, extra_jars = {0}, run_args = {0};
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (!strcmp(a, "--")) {
            for (i++; i < argc; i++) vpush(run_args, argv[i]);
            break;
        }
        if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strncmp(a, "-out:", 5) || !strncmp(a, "/out:", 5)) out = a + 5;
        else if (!strcmp(a, "-run")) run = true;
        else if (!strcmp(a, "-r") && i + 1 < argc) vpush(extra_jars, argv[++i]);
        else if (!strncmp(a, "-r:", 3)) vpush(extra_jars, a + 3);
        else if (!strcmp(a, "-home") && i + 1 < argc) home = argv[++i];
        else if (!strcmp(a, "-version") || !strcmp(a, "--version")) {
            printf("csc 1.0 (C# for the exs JVM)\n");
            return 0;
        } else if (!strcmp(a, "-h") || !strcmp(a, "-help") || !strcmp(a, "--help") || !strcmp(a, "-?")) {
            usage(stdout);
            return 0;
        } else if (!strcmp(a, "-nologo") || !strncmp(a, "-target:", 8) || !strncmp(a, "-langversion:", 13)) {
        } else if (a[0] == '-' && a[1]) {
            fprintf(stderr, "csc: unknown option %s\n", a);
            usage(stderr);
            return 2;
        } else vpush(files, a);
    }
    if (!files.len) {
        usage(stderr);
        return 2;
    }
    if (!home) home = home_from_argv0(argv[0]);
    add_jar(fmt("%s/lib/csc/System.jar", home));
    add_jar(fmt("%s/lib/java/rt.jar", home));
    for (int i = 0; i < extra_jars.len; i++) add_jar(extra_jars.data[i]);
    types_init();
    for (int i = 0; i < files.len; i++) parse_file(files.data[i], read_file(files.data[i]), &all_decls);
    if (nerrors) return 1;
    declare_all(&all_decls);
    if (nerrors) return 1;
    Zip *z = zip_new();
    compile_all(&all_decls, z);
    if (nerrors) return 1;
    if (!main_class) {
        cur_file = files.data[0];
        fprintf(stderr, "csc: error: the program does not contain a static Main method\n");
        return 1;
    }
    char *mainname = xstrdup(main_class);
    for (char *p = mainname; *p; p++)
        if (*p == '/') *p = '.';
    char *mf = fmt("Manifest-Version: 1.0\r\nMain-Class: %s\r\nCreated-By: csc 1.0\r\n\r\n", mainname);
    zip_add(z, "META-INF/MANIFEST.MF", (const uint8_t *)mf, strlen(mf));
    copy_runtime_into(z);
    if (!out) {
        const char *f = files.data[0];
        const char *dot = strrchr(f, '.');
        out = dot && !strchr(dot, '/') ? fmt("%.*s.jar", (int)(dot - f), f) : fmt("%s.jar", f);
    }
    if (!zip_write(z, out)) fatal("cannot write %s", out);
    if (run) {
        char **av = xcalloc(run_args.len + 4, sizeof(char *));
        int n = 0;
        char *java = fmt("%s/bin/java", home);
        av[n++] = java;
        av[n++] = "-jar";
        av[n++] = (char *)out;
        for (int i = 0; i < run_args.len; i++) av[n++] = run_args.data[i];
        av[n] = NULL;
        fflush(stdout);
        execv(java, av);
        execvp("java", av);
        fatal("cannot run %s", java);
    }
    return 0;
}
