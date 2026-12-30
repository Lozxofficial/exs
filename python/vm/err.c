// Exceptions: the built-in exception classes, raising, matching, printing.
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "py.h"

Type *BaseException, *Exception, *StopIteration, *ArithmeticError, *ZeroDivisionError,
    *OverflowError, *AssertionError, *AttributeError, *LookupError, *IndexError, *KeyError,
    *NameError, *UnboundLocalError, *TypeError, *ValueError, *RuntimeError, *RecursionError,
    *NotImplementedError, *ImportError, *ModuleNotFoundError, *OSError, *FileNotFoundError,
    *SyntaxError, *IndentationError, *KeyboardInterrupt, *SystemExit, *EOFError,
    *UnicodeError, *UnicodeDecodeError, *MemoryError, *GeneratorExit, *StopAsyncIteration,
    *FileExistsError, *IsADirectoryError, *NotADirectoryError, *PermissionError,
    *UnicodeEncodeError, *FloatingPointError, *BufferError, *EnvironmentError, *IOError,
    *ConnectionError, *TimeoutError, *BrokenPipeError, *ProcessLookupError, *ChildProcessError,
    *InterruptedError, *BlockingIOError, *ReferenceError, *SystemError, *TabError,
    *Warning, *UserWarning, *DeprecationWarning, *RuntimeWarning, *SyntaxWarning,
    *FutureWarning, *PendingDeprecationWarning, *ImportWarning, *UnicodeWarning,
    *BytesWarning, *ResourceWarning, *EncodingWarning;

Obj *exc_args(Obj *exc) {
    if (LAYOUT(exc) != L_INSTANCE) return new_tuple(0);
    Obj *a = dict_get_str(((InstanceObj *)exc)->dict, "args");
    if (vm.exc) clear_exc();
    return a && IS(a, tuple) ? a : new_tuple(0);
}

Obj *new_exception(Type *t, Obj *msg) {
    Obj *e = new_instance(t);
    dict_set_str(((InstanceObj *)e)->dict, "args", msg ? tuple_pack(1, msg) : new_tuple(0));
    if (is_subtype(t, StopIteration)) dict_set_str(((InstanceObj *)e)->dict, "value", msg ? msg : None);
    if (is_subtype(t, SystemExit)) dict_set_str(((InstanceObj *)e)->dict, "code", msg ? msg : None);
    return e;
}

Obj *raise_obj(Obj *exc) {
    vm.exc = exc;
    vm.tb_fresh = 1;
    return NULL;
}

static Obj *vraise(Type *t, const char *fmt, va_list ap) {
    char buf[1024];
    vsnprintf(buf, sizeof buf, fmt, ap);
    Obj *e = new_exception(t, new_strz(buf));
    // an exception raised while handling another one remembers it
    if (vm.nexc) dict_set_str(((InstanceObj *)e)->dict, "__context__", vm.excstack[vm.nexc - 1]);
    return raise_obj(e);
}

Obj *raise(Type *t, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vraise(t, fmt, ap);
    va_end(ap);
    return NULL;
}

int raise_i(Type *t, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vraise(t, fmt, ap);
    va_end(ap);
    return -1;
}

void clear_exc(void) { vm.exc = NULL; }

int exc_matches(Obj *exc, Obj *t) {
    if (IS(t, tuple)) {
        for (int64_t i = 0; i < T(t)->n; i++)
            if (exc_matches(exc, T(t)->items[i])) return 1;
        return 0;
    }
    if (!is_type(t)) return 0;
    return is_subtype(TYPE(exc), TY(t));
}

int exc_is(Type *t) { return vm.exc && is_subtype(TYPE(vm.exc), t); }

// --- the methods every exception has ---

static Obj *exc_init(Obj *self, int argc, Obj **argv, Obj *kw) {
    if (LAYOUT(self) != L_INSTANCE) return None;
    Obj *args = new_tuple(argc);
    for (int i = 0; i < argc; i++) T(args)->items[i] = argv[i];
    Obj *d = ((InstanceObj *)self)->dict;
    dict_set_str(d, "args", args);
    if (is_subtype(TYPE(self), OSError) && argc >= 2 && is_int(argv[0])) {
        dict_set_str(d, "errno", argv[0]);
        dict_set_str(d, "strerror", argv[1]);
        if (argc >= 3) dict_set_str(d, "filename", argv[2]);
    }
    if (is_subtype(TYPE(self), SystemExit)) dict_set_str(d, "code", argc ? argv[0] : None);
    if (is_subtype(TYPE(self), StopIteration)) dict_set_str(d, "value", argc ? argv[0] : None);
    if (is_subtype(TYPE(self), KeyError) || is_subtype(TYPE(self), ImportError)) {
        Obj *n = kwarg(argc, argv, kw, "name");
        if (n) dict_set_str(d, "name", n);
    }
    return None;
}

static Obj *exc_str(Obj *self, int argc, Obj **argv, Obj *kw) {
    Obj *args = exc_args(self);
    Obj *d = LAYOUT(self) == L_INSTANCE ? ((InstanceObj *)self)->dict : NULL;
    if (d && is_subtype(TYPE(self), OSError)) {
        Obj *en = dict_get_str(d, "errno"), *se = dict_get_str(d, "strerror"), *fn = dict_get_str(d, "filename");
        if (en && se && en != None) {
            Obj *ss = str(se);
            if (!ss) return NULL;
            if (fn && fn != None) {
                Obj *r = repr(fn);
                if (!r) return NULL;
                return new_strf("[Errno %s] %s: %s", S(str(en))->s, S(ss)->s, S(r)->s);
            }
            return new_strf("[Errno %s] %s", S(str(en))->s, S(ss)->s);
        }
    }
    if (is_subtype(TYPE(self), KeyError) && T(args)->n == 1) return repr(T(args)->items[0]);
    if (T(args)->n == 0) return new_str("", 0);
    if (T(args)->n == 1) return str(T(args)->items[0]);
    return repr(args);
}

static Obj *exc_repr(Obj *self, int argc, Obj **argv, Obj *kw) {
    Obj *args = exc_args(self);
    const char *name = S(TYPE(self)->name)->s;
    if (T(args)->n == 1) {
        Obj *r = repr(T(args)->items[0]);
        if (!r) return NULL;
        return new_strf("%s(%s)", name, S(r)->s);
    }
    Obj *r = repr(args);
    if (!r) return NULL;
    if (T(args)->n == 0) return new_strf("%s()", name);
    return new_strf("%s%s", name, S(r)->s);
}

static Obj *exc_with_traceback(Obj *self, int argc, Obj **argv, Obj *kw) { return self; }

static Obj *exc_add_note(Obj *self, int argc, Obj **argv, Obj *kw) {
    if (check_args("add_note", argc, 1, 1)) return NULL;
    Obj *d = ((InstanceObj *)self)->dict;
    Obj *notes = dict_get_str(d, "__notes__");
    if (!notes) {
        notes = new_list(0);
        dict_set_str(d, "__notes__", notes);
    }
    list_append(notes, argv[0]);
    return None;
}

static Type *mk(const char *name, Type *base) {
    Obj *bases = tuple_pack(1, (Obj *)base);
    Obj *t = new_type(intern(name), bases, new_dict());
    TY(t)->builtin = 1;
    TY(t)->module = intern("builtins");
    dict_set_str(vm.builtins, name, t);
    return TY(t);
}

void exceptions_init(void) {
    BaseException = mk("BaseException", &object_type);
    add_method(BaseException, "__init__", exc_init);
    add_method(BaseException, "__str__", exc_str);
    add_method(BaseException, "__repr__", exc_repr);
    add_method(BaseException, "with_traceback", exc_with_traceback);
    add_method(BaseException, "add_note", exc_add_note);
    SystemExit = mk("SystemExit", BaseException);
    KeyboardInterrupt = mk("KeyboardInterrupt", BaseException);
    GeneratorExit = mk("GeneratorExit", BaseException);
    Exception = mk("Exception", BaseException);
    StopIteration = mk("StopIteration", Exception);
    StopAsyncIteration = mk("StopAsyncIteration", Exception);
    ArithmeticError = mk("ArithmeticError", Exception);
    FloatingPointError = mk("FloatingPointError", ArithmeticError);
    OverflowError = mk("OverflowError", ArithmeticError);
    ZeroDivisionError = mk("ZeroDivisionError", ArithmeticError);
    AssertionError = mk("AssertionError", Exception);
    AttributeError = mk("AttributeError", Exception);
    BufferError = mk("BufferError", Exception);
    EOFError = mk("EOFError", Exception);
    ImportError = mk("ImportError", Exception);
    ModuleNotFoundError = mk("ModuleNotFoundError", ImportError);
    LookupError = mk("LookupError", Exception);
    IndexError = mk("IndexError", LookupError);
    KeyError = mk("KeyError", LookupError);
    MemoryError = mk("MemoryError", Exception);
    NameError = mk("NameError", Exception);
    UnboundLocalError = mk("UnboundLocalError", NameError);
    OSError = mk("OSError", Exception);
    EnvironmentError = OSError;
    IOError = OSError;
    dict_set_str(vm.builtins, "EnvironmentError", (Obj *)OSError);
    dict_set_str(vm.builtins, "IOError", (Obj *)OSError);
    BlockingIOError = mk("BlockingIOError", OSError);
    ChildProcessError = mk("ChildProcessError", OSError);
    ConnectionError = mk("ConnectionError", OSError);
    BrokenPipeError = mk("BrokenPipeError", ConnectionError);
    mk("ConnectionAbortedError", ConnectionError);
    mk("ConnectionRefusedError", ConnectionError);
    mk("ConnectionResetError", ConnectionError);
    FileExistsError = mk("FileExistsError", OSError);
    FileNotFoundError = mk("FileNotFoundError", OSError);
    InterruptedError = mk("InterruptedError", OSError);
    IsADirectoryError = mk("IsADirectoryError", OSError);
    NotADirectoryError = mk("NotADirectoryError", OSError);
    PermissionError = mk("PermissionError", OSError);
    ProcessLookupError = mk("ProcessLookupError", OSError);
    TimeoutError = mk("TimeoutError", OSError);
    ReferenceError = mk("ReferenceError", Exception);
    RuntimeError = mk("RuntimeError", Exception);
    NotImplementedError = mk("NotImplementedError", RuntimeError);
    RecursionError = mk("RecursionError", RuntimeError);
    SyntaxError = mk("SyntaxError", Exception);
    IndentationError = mk("IndentationError", SyntaxError);
    TabError = mk("TabError", IndentationError);
    SystemError = mk("SystemError", Exception);
    TypeError = mk("TypeError", Exception);
    ValueError = mk("ValueError", Exception);
    UnicodeError = mk("UnicodeError", ValueError);
    UnicodeDecodeError = mk("UnicodeDecodeError", UnicodeError);
    UnicodeEncodeError = mk("UnicodeEncodeError", UnicodeError);
    mk("UnicodeTranslateError", UnicodeError);
    Warning = mk("Warning", Exception);
    UserWarning = mk("UserWarning", Warning);
    DeprecationWarning = mk("DeprecationWarning", Warning);
    PendingDeprecationWarning = mk("PendingDeprecationWarning", Warning);
    RuntimeWarning = mk("RuntimeWarning", Warning);
    SyntaxWarning = mk("SyntaxWarning", Warning);
    FutureWarning = mk("FutureWarning", Warning);
    ImportWarning = mk("ImportWarning", Warning);
    UnicodeWarning = mk("UnicodeWarning", Warning);
    BytesWarning = mk("BytesWarning", Warning);
    ResourceWarning = mk("ResourceWarning", Warning);
    EncodingWarning = mk("EncodingWarning", Warning);
}

// --- printing an uncaught exception ---

extern Obj *source_cache;   // filename -> source text

static void print_source_line(Obj *file, int line) {
    if (!source_cache) return;
    Obj *src = dict_get(source_cache, file);
    if (vm.exc) clear_exc();
    if (!src) {
        // read it from the file
        FILE *f = fopen(S(file)->s, "r");
        if (!f) return;
        Buf b = {0};
        char tmp[4096];
        size_t n;
        while ((n = fread(tmp, 1, sizeof tmp, f)) > 0) buf_add(&b, tmp, n);
        fclose(f);
        src = buf_str(&b);
        dict_set(source_cache, file, src);
    }
    const char *s = S(src)->s;
    for (int l = 1; l < line && *s; s++)
        if (*s == '\n') l++;
    while (*s == ' ' || *s == '\t') s++;
    const char *e = strchr(s, '\n');
    int n = e ? (int)(e - s) : (int)strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\r')) n--;
    if (n) fprintf(stderr, "    %.*s\n", n, s);
}

static void print_one(Obj *exc, Obj *tb) {
    if (tb && L(tb)->n) {
        fprintf(stderr, "Traceback (most recent call last):\n");
        for (int64_t i = L(tb)->n - 1; i >= 0; i--) {
            Obj *e = L(tb)->items[i];
            Obj *file = T(e)->items[0];
            int line = (int)I(T(e)->items[1])->v;
            fprintf(stderr, "  File \"%s\", line %d, in %s\n", S(file)->s, line, S(T(e)->items[2])->s);
            print_source_line(file, line);
        }
    }
    Type *t = TYPE(exc);
    const char *name = S(t->name)->s;
    Obj *mod = t->module;
    char prefix[256] = "";
    if (mod && IS(mod, str) && !str_eqz(mod, "builtins") && !str_eqz(mod, "__main__"))
        snprintf(prefix, sizeof prefix, "%s.", S(mod)->s);
    if (is_subtype(t, SyntaxError) && LAYOUT(exc) == L_INSTANCE) {
        Obj *d = ((InstanceObj *)exc)->dict;
        Obj *file = dict_get_str(d, "filename"), *line = dict_get_str(d, "lineno"), *text = dict_get_str(d, "text");
        Obj *msg = dict_get_str(d, "msg");
        if (file && line) fprintf(stderr, "  File \"%s\", line %ld\n", S(file)->s, (long)I(line)->v);
        if (text && IS(text, str)) {
            const char *s = S(text)->s;
            while (*s == ' ' || *s == '\t') s++;
            fprintf(stderr, "    %s\n", s);
        }
        fprintf(stderr, "%s: %s\n", name, msg && IS(msg, str) ? S(msg)->s : "invalid syntax");
        return;
    }
    Obj *s = str(exc);
    if (!s) {
        clear_exc();
        s = new_strz("<exception str() failed>");
    }
    if (S(s)->len) fprintf(stderr, "%s%s: %s\n", prefix, name, S(s)->s);
    else fprintf(stderr, "%s%s\n", prefix, name);
    if (LAYOUT(exc) == L_INSTANCE) {
        Obj *notes = dict_get_str(((InstanceObj *)exc)->dict, "__notes__");
        if (notes && IS(notes, list))
            for (int64_t i = 0; i < L(notes)->n; i++)
                if (IS(L(notes)->items[i], str)) fprintf(stderr, "%s\n", S(L(notes)->items[i])->s);
    }
}

void print_exception(Obj *exc) {
    fflush(stdout);
    Obj *tb = vm.tb;
    if (LAYOUT(exc) == L_INSTANCE) {
        Obj *d = ((InstanceObj *)exc)->dict;
        Obj *cause = dict_get_str(d, "__cause__");
        Obj *ctx = dict_get_str(d, "__context__");
        Obj *ctb = dict_get_str(d, "__tb__");
        if (cause && cause != None && cause != exc) {
            Obj *ctb2 = LAYOUT(cause) == L_INSTANCE ? dict_get_str(((InstanceObj *)cause)->dict, "__tb__") : NULL;
            print_one(cause, ctb2);
            fprintf(stderr, "\nThe above exception was the direct cause of the following exception:\n\n");
        } else if (ctx && ctx != None && ctx != exc && !dict_get_str(d, "__suppress_context__")) {
            Obj *ctb2 = LAYOUT(ctx) == L_INSTANCE ? dict_get_str(((InstanceObj *)ctx)->dict, "__tb__") : NULL;
            print_one(ctx, ctb2);
            fprintf(stderr, "\nDuring handling of the above exception, another exception occurred:\n\n");
        }
        if (ctb && IS(ctb, list)) tb = ctb;
    }
    if (vm.exc) clear_exc();
    print_one(exc, tb);
    fflush(stderr);
}
