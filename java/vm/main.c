// java: the launcher. Runs a class's main method, or a jar's Main-Class.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "jvm.h"

void vm_init(size_t heap_initial, size_t heap_max, int max_depth, size_t stack_slots);

const char *java_home = "/usr";
// -D settings, as key/value pairs for System.initProperties
const char **user_props;
int nuser_props;

static void usage(FILE *f) {
    fprintf(f, "Usage: java [options] <mainclass> [args...]\n"
               "           (to run a class)\n"
               "   or  java [options] -jar <jarfile> [args...]\n"
               "           (to run a jar file)\n"
               "\n"
               "Options:\n"
               "    -cp, -classpath, --class-path <paths>\n"
               "                  directories and jar files to load classes from, separated by :\n"
               "    -D<name>=<value>\n"
               "                  set a system property\n"
               "    -Xmx<size>    the largest the heap may grow (default 128m)\n"
               "    -Xms<size>    the heap to start with (default 8m)\n"
               "    -Xss<frames>  Java call depth (default 8192)\n"
               "    -Xbootclasspath:<paths>\n"
               "                  the class library (default <java home>/lib/java/rt.jar)\n"
               "    -verbose:class, -verbose:gc\n"
               "                  report class loading or garbage collection on stderr\n"
               "    -version, --version, -showversion\n"
               "                  print the version\n"
               "    -help, -h, -?, --help\n"
               "                  print this help\n");
}

static void version(FILE *f) {
    fprintf(f, "java version \"25\" 2025-09-16\n"
               "exs Java Runtime (build 25+exs-%s)\n"
               "exs JVM (build %s, interpreted mode)\n",
            JVM_VERSION, JVM_VERSION);
}

static size_t parse_size(const char *s) {
    char *end;
    double v = strtod(s, &end);
    switch (*end) {
    case 'k':
    case 'K': v *= 1024; break;
    case 'm':
    case 'M': v *= 1024 * 1024; break;
    case 'g':
    case 'G': v *= 1024.0 * 1024 * 1024; break;
    }
    return (size_t)v;
}

static void add_paths(const char *list, bool boot) {
    char *copy = strdup(list), *save = 0;
    for (char *p = strtok_r(copy, ":", &save); p; p = strtok_r(0, ":", &save)) {
        if (boot) bootpath_add(p);
        else classpath_add(p);
    }
    free(copy);
}

// <home>/bin/java: the directory above the one the program is in.
static void find_home(const char *argv0) {
    char path[1024];
    if (strchr(argv0, '/')) {
        snprintf(path, sizeof path, "%s", argv0);
    } else {
        const char *p = getenv("PATH");
        path[0] = 0;
        while (p && *p) {
            const char *colon = strchr(p, ':');
            size_t n = colon ? (size_t)(colon - p) : strlen(p);
            snprintf(path, sizeof path, "%.*s/%s", (int)n, p, argv0);
            if (!access(path, X_OK)) break;
            path[0] = 0;
            p = colon ? colon + 1 : 0;
        }
        if (!path[0]) return;
    }
    char *slash = strrchr(path, '/');
    if (!slash) return;
    *slash = 0;
    slash = strrchr(path, '/');
    if (slash && !strcmp(slash, "/bin")) {
        *slash = 0;
        java_home = strdup(path[0] ? path : "/");
    } else if (!slash && !strcmp(path, "bin")) {
        java_home = ".";
    }
}

static char *manifest_main_class(const char *jarfile) {
    Jar *j = jar_open(jarfile);
    if (!j) {
        fprintf(stderr, "Error: Unable to access jarfile %s\n", jarfile);
        exit(1);
    }
    size_t len;
    uint8_t *mf = jar_get(j, "META-INF/MANIFEST.MF", &len);
    char *main = 0;
    if (mf) {
        mf = xrealloc(mf, len + 1);
        mf[len] = 0;
        for (char *line = (char *)mf; line && *line;) {
            char *next = strpbrk(line, "\r\n");
            if (next) {
                *next++ = 0;
                if (*next == '\n') next++;
            }
            if (!strncmp(line, "Main-Class:", 11)) {
                char *v = line + 11;
                while (*v == ' ') v++;
                main = strdup(v);
            }
            line = next;
        }
        free(mf);
    }
    if (!main) {
        fprintf(stderr, "no main manifest attribute, in %s\n", jarfile);
        exit(1);
    }
    return main;
}

int main(int argc, char **argv) {
    int stack_marker;
    heap_set_stack_base(&stack_marker);
    size_t heap_initial = 8 << 20, heap_max = 128 << 20;
    int max_depth = 8192;
    const char *cp = getenv("CLASSPATH"), *boot = 0, *jar = 0, *main_class = 0;
    bool show_version = false, verbose_gc = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-cp") || !strcmp(a, "-classpath") || !strcmp(a, "--class-path")) {
            if (++i >= argc) {
                fprintf(stderr, "Error: %s requires class path specification\n", a);
                return 1;
            }
            cp = argv[i];
        } else if (!strncmp(a, "--class-path=", 13)) {
            cp = a + 13;
        } else if (!strcmp(a, "-jar")) {
            if (++i >= argc) {
                fprintf(stderr, "Error: -jar requires jar file specification\n");
                return 1;
            }
            jar = argv[i];
            i++;
            break;
        } else if (!strncmp(a, "-D", 2)) {
            const char *eq = strchr(a + 2, '=');
            user_props = xrealloc(user_props, (nuser_props + 2) * sizeof(char *));
            user_props[nuser_props++] = eq ? strndup(a + 2, eq - a - 2) : a + 2;
            user_props[nuser_props++] = eq ? eq + 1 : "";
        } else if (!strncmp(a, "-Xmx", 4)) {
            heap_max = parse_size(a + 4);
        } else if (!strncmp(a, "-Xms", 4)) {
            heap_initial = parse_size(a + 4);
        } else if (!strncmp(a, "-Xss", 4)) {
            max_depth = atoi(a + 4);
            if (max_depth < 256) max_depth = 256;
        } else if (!strncmp(a, "-Xbootclasspath:", 16)) {
            boot = a + 16;
        } else if (!strcmp(a, "-verbose:class")) {
            vm.verbose = true;
        } else if (!strcmp(a, "-verbose:gc")) {
            verbose_gc = true;
        } else if (!strcmp(a, "-version") || !strcmp(a, "--version")) {
            version(!strcmp(a, "-version") ? stderr : stdout);
            return 0;
        } else if (!strcmp(a, "-showversion")) {
            show_version = true;
        } else if (!strcmp(a, "-help") || !strcmp(a, "-h") || !strcmp(a, "-?") || !strcmp(a, "--help")) {
            usage(stdout);
            return 0;
        } else if (!strcmp(a, "-ea") || !strcmp(a, "-da") || !strncmp(a, "-ea:", 4) || !strcmp(a, "-server") ||
                   !strcmp(a, "-client") || !strncmp(a, "-XX:", 4) || !strcmp(a, "--enable-preview")) {
            // accepted and ignored
        } else {
            fprintf(stderr, "Unrecognized option: %s\nError: Could not create the Java Virtual Machine.\n", a);
            return 1;
        }
    }
    if (show_version) version(stderr);
    if (!jar) {
        if (i >= argc) {
            usage(stderr);
            return 1;
        }
        main_class = argv[i++];
    }
    find_home(argv[0]);
    if (boot) {
        add_paths(boot, true);
    } else {
        char rt[1100];
        snprintf(rt, sizeof rt, "%s/lib/java/rt.jar", java_home);
        bootpath_add(rt);
    }
    if (jar) {
        classpath_add(jar);
        main_class = manifest_main_class(jar);
        setenv("EXS_JAVA_CLASSPATH", jar, 1);
    } else {
        add_paths(cp ? cp : ".", false);
        setenv("EXS_JAVA_CLASSPATH", cp ? cp : ".", 1);
    }
    vm_init(heap_initial, heap_max, max_depth, (size_t)max_depth * 64);
    if (verbose_gc) vm.verbose = true;

    char *name = strdup(main_class);
    size_t n = strlen(name);
    if (n > 6 && !strcmp(name + n - 6, ".class")) name[n - 6] = 0;
    for (char *p = name; *p; p++)
        if (*p == '.') *p = '/';
    Class *c = load_class(name);
    if (!c) {
        vm.exc = 0;
        fprintf(stderr, "Error: Could not find or load main class %s\nCaused by: java.lang.ClassNotFoundException: %s\n",
                main_class, main_class);
        return 1;
    }
    // The launch protocol of Java 25 (JEP 512): main(String[]), or else
    // main(), either static or an instance method (inherited ones too) that
    // is not private; an instance main runs on a new object made with the
    // class's constructor that takes no arguments.
    const char *main_sym = sym("main");
    Method *m = 0;
    const char *descs[2] = {sym("([Ljava/lang/String;)V"), sym("()V")};
    for (int d = 0; d < 2 && !m; d++) {
        Method *f = resolve_method(c, main_sym, descs[d]);
        if (f && !(f->access & ACC_PRIVATE) && !(f->access & ACC_ABSTRACT)) m = f;
    }
    Method *ctor = 0;
    if (m && !(m->access & ACC_STATIC)) {
        ctor = find_method(c, sym("<init>"), sym("()V"));
        if (!ctor || (ctor->access & ACC_PRIVATE) || (c->access & (ACC_ABSTRACT | ACC_INTERFACE))) {
            const char *simple = strrchr(name, '/');
            fprintf(stderr,
                    "Error: no non-private zero argument constructor found in class %s\n"
                    "remove private from existing constructor or define as:\n"
                    "   public %s()\n",
                    main_class, simple ? simple + 1 : name);
            return 1;
        }
    }
    if (!m) {
        fprintf(stderr,
                "Error: Main method not found in class %s, please define the main method as:\n"
                "   public static void main(String[] args)\n",
                main_class);
        return 1;
    }
    int status = 0;
    if (init_class(c)) {
        Slot a[2];
        int n = 0;
        if (ctor) {
            Object *o = alloc_object(c);
            if (o) {
                a[0].l = o;
                call(ctor, a);
                n = 1;
            }
        }
        if (!vm.exc && (!ctor || n)) {
            if (m->desc == descs[0]) {
                Object *args = new_object_array(vm.c_string, argc - i);
                for (int k = 0; args && k < argc - i; k++) ADATA(args, Object *)[k] = new_string(argv[i + k]);
                a[n++].l = args;
            }
            if (!vm.exc) call(m, a);
        }
    }
    if (vm.exc) {
        print_exception(vm.exc);
        status = 1;
    }
    // shutdown hooks, then flushing System.out and System.err
    Class *sh = load_class("java/lang/Shutdown");
    Method *exit_m = sh ? find_method(sh, sym("shutdown"), sym("()V")) : 0;
    if (exit_m && init_class(sh)) call(exit_m, 0);
    if (vm.exc) {
        print_exception(vm.exc);
        status = 1;
    }
    fflush(stdout);
    return status;
}
