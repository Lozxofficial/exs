// lisp: Common Lisp for exs.
//
//   lisp                      interactive REPL
//   lisp FILE [ARGS...]       run FILE as a script, then exit
//   lisp -e FORM ...          evaluate FORM (repeatable), then exit
//   lisp -l FILE ...          load FILE, then start the REPL
//
// An interpreter written from scratch in C: a reader, a mark-and-sweep
// garbage collector, an evaluator with macros (backquote, LOOP, SETF),
// non-local exits, special variables, multiple values, conditions and
// restarts, CLOS (classes, generic functions, method combination),
// structures, bignums and ratios, hash tables, FORMAT, streams and files.
// The parts of the language that are easier to write in Lisp itself (most
// macros, LOOP, DEFSTRUCT, DEFCLASS, ...) are in prelude.lisp, which is built
// into the binary.
#include "lisp.h"
#include "lisp_gc.h"
#include "lisp_obj.h"
#include "lisp_num.h"
#include "lisp_eval.h"
#include "lisp_io.h"
#include "lisp_clos.h"
#include "lisp_lib.h"
#include <dirent.h>
#include <sys/stat.h>

#define LISP_VERSION "1.0"

// prelude.lisp, embedded by the assembler (the path is relative to the
// directory the compiler runs in: the top of the exs tree)
#ifndef PRELUDE_PATH
#define PRELUDE_PATH "packages/lisp/src/prelude.lisp"
#endif
__asm__(".section .rodata\n"
        ".global lisp_prelude\n"
        "lisp_prelude:\n"
        ".incbin \"" PRELUDE_PATH "\"\n"
        ".byte 0\n"
        ".previous\n");
extern const char lisp_prelude[];

// ---------- conditions, restarts, CLOS builtins ----------
static V coerce_condition(V datum, int n, V *args, const char *dflt) {
    if (is_condition(datum)) return datum;
    if (STRINGP(datum) || (IS_PTR(datum) && datum->type == T_CLOSURE)) {
        return make_condition(dflt, list(4, intern_kw("FORMAT-CONTROL"), datum, intern_kw("FORMAT-ARGUMENTS"), list_from(n, args, NIL)));
    }
    if (SYMBOLP(datum) || (IS_PTR(datum) && datum->type == T_CLASS)) {
        V cls = find_class(datum, true);
        V initargs = list_from(n, args, NIL);
        V obj = allocate_instance(cls);
        initargs = with_default_initargs(cls, initargs);
        int m = (int)length(initargs);
        V argv[m ? m : 1];
        for (int i = 0; i < m; i++) { argv[i] = CAR(initargs); initargs = CDR(initargs); }
        init_slots(obj, m, argv);
        return obj;
    }
    type_error(datum, "(OR CONDITION SYMBOL STRING)");
}
B(f_error) { signal_error(coerce_condition(a[0], n - 1, a + 1, "SIMPLE-ERROR")); }
B(f_signal) {
    signal_condition(coerce_condition(a[0], n - 1, a + 1, "SIMPLE-CONDITION"));
    return NIL;
}
B(f_make_condition) { return coerce_condition(a[0], n - 1, a + 1, "SIMPLE-CONDITION"); }
B(f_invoke_debugger) { invoke_debugger(a[0]); return NIL; }
B(f_coerce_to_condition) { return coerce_condition(a[0], (int)FIX(a[1]) , a + 2, sym_name(a[n - 1])); }

static V find_restart(V name, V cond) {
    (void)cond;
    if (IS_PTR(name) && name->type == T_INSTANCE) return name;
    for (V l = restart_list; l != NIL; l = CDR(l))
        if (slot_value(CAR(l), intern("NAME")) == name) return CAR(l);
    return NIL;
}
B(f_find_restart) { return find_restart(a[0], n > 1 ? a[1] : NIL); }
B(f_compute_restarts) { return list_from(0, NULL, f_list(0, NULL) == NIL ? restart_list : NIL); }
B(f_invoke_restart) {
    V r = find_restart(a[0], NIL);
    if (r == NIL) signal_error(make_condition("CONTROL-ERROR", list(4, intern_kw("FORMAT-CONTROL"), mkstr("there is no restart named ~S"), intern_kw("FORMAT-ARGUMENTS"), list(1, a[0]))));
    V tag = slot_value(r, intern("TAG"));
    if (IS_PTR(tag) && tag->type == T_TAG) {
        Frame *f = tag->u.tag.frame;
        if (!f) lerror("the restart ~S is no longer active", a[0]);
        pending_args = list_from(n - 1, a + 1, NIL);
        pending_clause = (int)FIX(slot_value(r, intern("INDEX")));
        // restart-case lands on its frame and then runs the clause
        Frame *target = f;
        pending_cond = NIL;
        unwind_to(target);
    }
    // a restart made by a function (with-simple-restart in Lisp)
    return apply(tag, n - 1, a + 1);
}
B(f_restart_name) { return slot_value(a[0], intern("NAME")); }

B(f_defclass) {
    // (%defclass name supers slots kind report default-initargs)
    // slots: list of (name initargs initfn allocation)
    V name = a[0];
    V supers = NIL;
    int kind = (int)fixval(a[3]);
    for (V s = a[1]; s != NIL; s = CDR(s)) supers = cons(find_class(CAR(s), true), supers);
    supers = nreverse_list(supers);
    if (supers == NIL) supers = list(1, kind == CK_CONDITION ? C_CONDITION : kind == CK_STRUCT ? C_STRUCTURE_OBJECT : C_STANDARD_OBJECT);
    V dslots = NIL;
    for (V s = a[2]; s != NIL; s = CDR(s)) {
        V spec = CAR(s);
        V sd = make_slotdef(CAR(spec), CADR(spec), CADDR(spec));
        V alloc_kw = CADDDR(spec);
        sd->u.vec.items[SD_ALLOC] = alloc_kw;
        if (alloc_kw == intern_kw("CLASS")) {
            V initfn = CADDR(spec);
            sd->u.vec.items[SD_SHARED] = cons(initfn != NIL ? apply(initfn, 0, NULL) : UNBOUND, NIL);
        }
        dslots = cons(sd, dslots);
    }
    V cls = make_class(name, supers, kind, nreverse_list(dslots));
    cls->u.cls->report = n > 4 ? a[4] : NIL;
    cls->u.cls->initargs = n > 5 ? a[5] : NIL;
    return cls;
}
B(f_allocate_instance) { return allocate_instance(find_class(a[0], true)); }
B(f_make_instance) {
    V cls = find_class(a[0], true);
    if (cls->u.cls->kind == CK_BUILTIN) lerror("cannot make an instance of the built-in class ~S", cls->u.cls->name);
    V obj = allocate_instance(cls);
    V initargs = with_default_initargs(cls, list_from(n - 1, a + 1, NIL));
    int m = (int)length(initargs);
    V argv[m + 1];
    argv[0] = obj;
    for (int i = 0; i < m; i++) { argv[i + 1] = CAR(initargs); initargs = CDR(initargs); }
    call_gf(GF_INIT_INSTANCE, m + 1, argv);
    return obj;
}
B(f_default_initialize) {
    init_slots(a[0], n - 1, a + 1);
    return a[0];
}
B(f_reinitialize_instance) {
    // initargs only, no initforms
    V obj = a[0];
    Class *c = obj->u.inst.cls->u.cls;
    int i = 0;
    for (V s = c->slots; s != NIL; s = CDR(s), i++) {
        V *sd = CAR(s)->u.vec.items;
        for (V ia = sd[SD_INITARGS]; ia != NIL; ia = CDR(ia))
            for (int k = 1; k + 1 < n; k += 2)
                if (a[k] == CAR(ia)) obj->u.inst.slots->u.vec.items[i] = a[k + 1];
    }
    return obj;
}
B(f_slot_value) { return slot_value(a[0], a[1]); }
B(f_set_slot_value) { *slot_place(a[1], a[2]) = a[0]; return a[0]; }
B(f_slot_boundp) { return BOOL(*slot_place(a[0], a[1]) != UNBOUND); }
B(f_slot_makunbound) { *slot_place(a[0], a[1]) = UNBOUND; return a[0]; }
B(f_slot_exists_p) { return BOOL(IS_PTR(a[0]) && a[0]->type == T_INSTANCE && slot_index(a[0], a[1], NULL) >= 0); }
B(f_class_slot_names) {
    V cls = find_class(a[0], true);
    V r = NIL;
    for (V s = cls->u.cls->slots; s != NIL; s = CDR(s)) r = cons(CAR(s)->u.vec.items[SD_NAME], r);
    return nreverse_list(r);
}
B(f_class_precedence_list) { return find_class(a[0], true)->u.cls->cpl; }
B(f_class_direct_superclasses) { return find_class(a[0], true)->u.cls->supers; }
B(f_ensure_generic) { return ensure_generic(a[0], n > 1 ? a[1] : NIL); }
B(f_defmethod) {
    // (%defmethod name qualifiers specializers function)
    V g = ensure_generic(a[0], NIL);
    V specs = NIL;
    for (V s = a[2]; s != NIL; s = CDR(s)) {
        V sp = CAR(s);
        if (CONSP(sp)) specs = cons(sp, specs); // (eql value), already evaluated
        else specs = cons(find_class(sp, true), specs);
    }
    specs = nreverse_list(specs);
    if (g->u.gf->nreq == 0) g->u.gf->nreq = (int)length(specs);
    V fn = a[3];
    if (IS_PTR(fn) && fn->type == T_CLOSURE) fn->u.fn.name = a[0];
    add_method(g, a[1], specs, fn);
    return g;
}
B(f_call_next_method) {
    V chain = sym_value(DYN_NEXT);
    if (chain == NIL || (chain->u.vec.items[0] == NIL && chain->u.vec.items[2] == NIL))
        lerror("CALL-NEXT-METHOD: there is no next method");
    if (n > 0) return invoke_chain(chain, n, a);
    V args = chain->u.vec.items[4];
    int m = (int)length(args);
    V argv[m ? m : 1];
    for (int i = 0; i < m; i++) { argv[i] = CAR(args); args = CDR(args); }
    return invoke_chain(chain, m, argv);
}
B(f_next_method_p) {
    V chain = sym_value(DYN_NEXT);
    return BOOL(chain != NIL && (chain->u.vec.items[0] != NIL || chain->u.vec.items[2] != NIL));
}
B(f_generic_function_methods) {
    if (!IS_PTR(a[0]) || a[0]->type != T_GENERIC) type_error(a[0], "GENERIC-FUNCTION");
    return a[0]->u.gf->methods;
}
B(f_remove_method) {
    Generic *gf = a[0]->u.gf;
    V prev = NIL;
    for (V l = gf->methods; l != NIL; prev = l, l = CDR(l))
        if (CAR(l) == a[1]) {
            if (prev == NIL) gf->methods = CDR(l);
            else CDR(prev) = CDR(l);
            break;
        }
    return a[0];
}
B(f_find_method) {
    for (V l = a[0]->u.gf->methods; l != NIL; l = CDR(l)) {
        V *m = CAR(l)->u.vec.items;
        if (!equal(m[M_QUAL], a[1])) continue;
        V s = m[M_SPECS], t = a[2];
        bool ok = true;
        for (; s != NIL && t != NIL; s = CDR(s), t = CDR(t))
            if (CAR(s) != find_class(CAR(t), true)) ok = false;
        if (ok && s == NIL && t == NIL) return CAR(l);
    }
    return NIL;
}
B(f_method_qualifiers) { return a[0]->u.vec.items[M_QUAL]; }
B(f_method_specializers) { return a[0]->u.vec.items[M_SPECS]; }

// structures: (%make-struct name values...), (%sref obj name index), ...
B(f_make_struct) {
    V cls = find_class(a[0], true);
    V obj = allocate_instance(cls);
    int64_t ns = obj->u.inst.slots->u.vec.len;
    for (int64_t i = 0; i < ns; i++) obj->u.inst.slots->u.vec.items[i] = i + 1 < n ? a[i + 1] : NIL;
    return obj;
}
static V check_struct(V obj, V name) {
    if (!IS_PTR(obj) || obj->type != T_INSTANCE || !subclassp(obj->u.inst.cls, find_class(name, true))) {
        signal_error(make_condition("TYPE-ERROR", list(4, intern_kw("DATUM"), obj, intern_kw("EXPECTED-TYPE"), name)));
    }
    return obj;
}
B(f_sref) { return check_struct(a[0], a[1])->u.inst.slots->u.vec.items[fixval(a[2])]; }
B(f_set_sref) { check_struct(a[1], a[2])->u.inst.slots->u.vec.items[fixval(a[3])] = a[0]; return a[0]; }
B(f_copy_instance) {
    V obj = a[0];
    if (!IS_PTR(obj) || obj->type != T_INSTANCE) type_error(obj, "STRUCTURE-OBJECT");
    V copy = allocate_instance(obj->u.inst.cls);
    memcpy(copy->u.inst.slots->u.vec.items, obj->u.inst.slots->u.vec.items, obj->u.inst.slots->u.vec.len * sizeof(V));
    return copy;
}
B(f_structurep) { return BOOL(IS_PTR(a[0]) && a[0]->type == T_INSTANCE && a[0]->u.inst.cls->u.cls->kind == CK_STRUCT); }
B(f_print_unreadable) {
    // (%print-unreadable object stream type identity function)
    V obj = a[0], s = get_stream(a[1], 2);
    s_puts(s, "#<", 2);
    if (a[2] != NIL) {
        prin_obj(class_of(obj)->u.cls->name, s, true, 0);
        if (a[4] != NIL) s_putc(s, ' ');
    }
    if (a[4] != NIL) funcall1(a[4], s);
    if (a[3] != NIL) {
        char buf[32];
        snprintf(buf, sizeof buf, " {%lX}", (unsigned long)((uintptr_t)obj >> 5 & 0xFFFFFF));
        s_putstr(s, buf);
    }
    s_putc(s, '>');
    return NIL;
}
B(f_report_condition) { report_condition(a[0], get_stream(a[1], 2)); return NIL; }
B(f_default_print_object) {
    V argv[2] = {a[0], get_stream(a[1], 2)};
    return default_print_object(2, argv);
}

// ---------- streams and printing ----------
static V out_arg(int n, V *a, int i) { return get_stream(i < n ? a[i] : NIL, 2); }
static V in_arg(int n, V *a, int i) { return get_stream(i < n ? a[i] : NIL, 1); }

B(f_write_string) {
    V s = ARG_STRING(a[0]);
    V out = out_arg(n, a, 1);
    int64_t start, end;
    string_bounds(n, a, 2, s, &start, &end);
    s_puts(out, s->u.str.s + start, end - start);
    return a[0];
}
B(f_write_line) { f_write_string(n, a); s_putc(out_arg(n, a, 1), '\n'); return a[0]; }
B(f_write_char) { s_putc(out_arg(n, a, 1), check_char(a[0])); return a[0]; }
B(f_terpri) { s_putc(out_arg(n, a, 0), '\n'); return NIL; }
B(f_fresh_line) {
    V s = out_arg(n, a, 0);
    if (s->u.stream->col) { s_putc(s, '\n'); return T; }
    return NIL;
}
B(f_prin1) { prin(a[0], out_arg(n, a, 1), true); return a[0]; }
B(f_princ) { prin(a[0], out_arg(n, a, 1), false); return a[0]; }
B(f_print) {
    V s = out_arg(n, a, 1);
    s_putc(s, '\n');
    prin(a[0], s, true);
    s_putc(s, ' ');
    return a[0];
}
B(f_pprint) {
    V s = out_arg(n, a, 1);
    s_putc(s, '\n');
    prin(a[0], s, true);
    return a[0];
}
B(f_write) {
    V s = NIL;
    bool esc = sym_value(V_PRINT_ESCAPE) != NIL;
    for (int i = 1; i + 1 < n; i += 2) {
        if (a[i] == intern_kw("STREAM")) s = a[i + 1];
        else if (a[i] == intern_kw("ESCAPE")) esc = a[i + 1] != NIL;
        else if (a[i] == intern_kw("READABLY") && a[i + 1] != NIL) esc = true;
    }
    prin(a[0], get_stream(s, 2), esc);
    return a[0];
}
B(f_prin1_to_string) { return print_to_string(a[0], true); }
B(f_princ_to_string) { return print_to_string(a[0], false); }
B(f_write_to_string) {
    bool esc = sym_value(V_PRINT_ESCAPE) != NIL;
    for (int i = 1; i + 1 < n; i += 2)
        if (a[i] == intern_kw("ESCAPE") || a[i] == intern_kw("READABLY")) esc = a[i + 1] != NIL;
    return print_to_string(a[0], esc);
}
B(f_format) {
    V r = lformat(a[0], a[1], n - 2, a + 2);
    if (a[0] != NIL) fflush(stdout);
    return r;
}
B(f_finish_output) { fflush(stdout); fflush(stderr); (void)n; (void)a; return NIL; }

static V eof_or_error(V s, int n, V *a, int erri, int vali) {
    bool err = n <= erri || a[erri] != NIL;
    if (err) reader_eof(s);
    return n > vali ? a[vali] : NIL;
}
B(f_read_line) {
    V s = in_arg(n, a, 0);
    V buf = make_buffer();
    int c = s_getc(s);
    if (c < 0) return values2(eof_or_error(s, n, a, 1, 2), T);
    while (c >= 0 && c != '\n') {
        str_push(buf, c);
        c = s_getc(s);
    }
    if (buf->u.str.len && buf->u.str.s[buf->u.str.len - 1] == '\r') buf->u.str.s[--buf->u.str.len] = 0;
    buf->flags = 0;
    return values2(buf, BOOL(c < 0));
}
B(f_read_char) {
    V s = in_arg(n, a, 0);
    int c = s_getc(s);
    if (c < 0) return eof_or_error(s, n, a, 1, 2);
    return MKCHR(c);
}
B(f_read_char_no_hang) { return f_read_char(n, a); }
B(f_peek_char) {
    V s = in_arg(n, a, 1);
    int c;
    if (n > 0 && a[0] != NIL) {
        do c = s_getc(s);
        while (c >= 0 && ((a[0] == T && isspace(c)) || (IS_CHR(a[0]) && c != CHR(a[0]))));
    } else c = s_getc(s);
    if (c < 0) return eof_or_error(s, n, a, 2, 3);
    s_ungetc(s, c);
    return MKCHR(c);
}
B(f_unread_char) { s_ungetc(in_arg(n, a, 1), check_char(a[0])); return NIL; }
B(f_listen) { V s = in_arg(n, a, 0); return BOOL(s->u.stream->kind == ST_STRING_IN ? s->u.stream->pos < s->u.stream->end : true); }
B(f_clear_input) { (void)n; (void)a; return NIL; }
B(f_read) {
    V s = in_arg(n, a, 0);
    V x = lisp_read(s);
    if (x == EOF_MARK) return eof_or_error(s, n, a, 1, 2);
    return x;
}
B(f_read_preserving_whitespace) { return f_read(n, a); }
B(f_read_from_string) {
    V str = ARG_STRING(a[0]);
    int64_t start = 0, end = str->u.str.len;
    int k = 1;
    // optional eof-error-p eof-value come before the keywords
    V errp = T, eofv = NIL;
    if (k < n && !(SYMBOLP(a[k]) && (SYM(a[k])->flags & SYM_KEYWORD) && (a[k] == KW_START || a[k] == KW_END))) { errp = a[k++]; }
    if (k < n && !(SYMBOLP(a[k]) && (a[k] == KW_START || a[k] == KW_END))) { eofv = a[k++]; }
    for (; k + 1 < n; k += 2) {
        if (a[k] == KW_START) start = fixval(a[k + 1]);
        else if (a[k] == KW_END && a[k + 1] != NIL) end = fixval(a[k + 1]);
    }
    V s = make_string_input(str, start, end);
    V x = lisp_read(s);
    if (x == EOF_MARK) {
        if (errp != NIL) reader_eof(s);
        x = eofv;
    }
    size_t pos = s->u.stream->pos - s->u.stream->unread;
    return values2(x, MKFIX(pos));
}
B(f_make_string_output_stream) {
    V s = make_stream(ST_STRING_OUT, 2);
    s->u.stream->str = make_buffer();
    return s;
}
B(f_get_output_stream_string) {
    Stream *st = a[0]->u.stream;
    V str = st->str;
    st->str = make_buffer();
    str->flags = 0;
    return str;
}
B(f_make_string_input_stream) {
    V str = ARG_STRING(a[0]);
    int64_t start = n > 1 ? fixval(a[1]) : 0, end = n > 2 && a[2] != NIL ? fixval(a[2]) : (int64_t)str->u.str.len;
    return make_string_input(str, start, end);
}
B(f_streamp) { return BOOL(IS_PTR(a[0]) && a[0]->type == T_STREAM); }
B(f_input_stream_p) { return BOOL(get_stream(a[0], 2)->u.stream->dir & 1); }
B(f_output_stream_p) { return BOOL(get_stream(a[0], 2)->u.stream->dir & 2); }
B(f_open_stream_p) { return BOOL(get_stream(a[0], 2)->u.stream->open); }

static V path_string(V p) {
    if (STRINGP(p)) return p;
    if (IS_PTR(p) && p->type == T_STREAM && p->u.stream->name != NIL) return p->u.stream->name;
    if (SYMBOLP(p)) return SYM(p)->name;
    type_error(p, "PATHNAME");
}
static _Noreturn void file_error(V path, const char *what) {
    char msg[256];
    snprintf(msg, sizeof msg, "%s ~S: %s", what, strerror(errno));
    signal_error(make_condition("FILE-ERROR", list(6, intern_kw("PATHNAME"), path, intern_kw("FORMAT-CONTROL"), mkstr(msg), intern_kw("FORMAT-ARGUMENTS"), list(1, path))));
}
B(f_open) {
    V path = path_string(a[0]);
    const char *dir = "INPUT", *if_exists = "SUPERSEDE", *if_missing = NULL;
    for (int i = 1; i + 1 < n; i += 2) {
        const char *k = sym_name(a[i]);
        const char *v = SYMBOLP(a[i + 1]) ? sym_name(a[i + 1]) : "";
        if (!strcmp(k, "DIRECTION")) dir = v;
        else if (!strcmp(k, "IF-EXISTS")) if_exists = a[i + 1] == NIL ? "NIL" : v;
        else if (!strcmp(k, "IF-DOES-NOT-EXIST")) if_missing = a[i + 1] == NIL ? "NIL" : v;
    }
    int d = !strcmp(dir, "OUTPUT") ? 2 : !strcmp(dir, "IO") ? 3 : !strcmp(dir, "PROBE") ? 0 : 1;
    const char *mode = "r";
    if (d & 2) {
        struct stat st;
        bool exists = stat(path->u.str.s, &st) == 0;
        if (exists && !strcmp(if_exists, "NIL")) return NIL;
        if (exists && !strcmp(if_exists, "ERROR")) { errno = EEXIST; file_error(path, "cannot open"); }
        if (!exists && if_missing && !strcmp(if_missing, "NIL")) return NIL;
        if (!exists && if_missing && !strcmp(if_missing, "ERROR")) { errno = ENOENT; file_error(path, "cannot open"); }
        mode = !strcmp(if_exists, "APPEND") ? (d == 3 ? "a+" : "a") : (d == 3 ? (exists ? "r+" : "w+") : "w");
    }
    FILE *f = fopen(path->u.str.s, mode);
    if (!f) {
        if (d == 0 || (if_missing && !strcmp(if_missing, "NIL"))) return NIL;
        file_error(path, "cannot open");
    }
    V s = make_stream(ST_FILE, d ? d : 1);
    s->u.stream->f = f;
    s->u.stream->name = path;
    if (d == 0) { fclose(f); s->u.stream->open = 0; }
    return s;
}
B(f_close) {
    Stream *st = get_stream(a[0], 2)->u.stream;
    if (st->kind == ST_FILE && st->open) fclose(st->f);
    if (st->kind == ST_FILE || st->kind <= ST_STRING_OUT) st->open = 0;
    return T;
}
B(f_probe_file) {
    V path = path_string(a[0]);
    struct stat st;
    if (stat(path->u.str.s, &st)) return NIL;
    char *full = realpath(path->u.str.s, NULL);
    if (!full) return path;
    V r = mkstr(full);
    free(full);
    return r;
}
B(f_delete_file) {
    V path = path_string(a[0]);
    if (unlink(path->u.str.s)) file_error(path, "cannot delete");
    return T;
}
B(f_rename_file) {
    V from = path_string(a[0]), to = path_string(a[1]);
    if (rename(from->u.str.s, to->u.str.s)) file_error(from, "cannot rename");
    return to;
}
B(f_file_length) {
    Stream *st = a[0]->u.stream;
    if (st->kind != ST_FILE) return NIL;
    long pos = ftell(st->f);
    fseek(st->f, 0, SEEK_END);
    long len = ftell(st->f);
    fseek(st->f, pos, SEEK_SET);
    return MKFIX(len);
}
B(f_file_position) {
    Stream *st = a[0]->u.stream;
    if (st->kind != ST_FILE) return MKFIX(st->kind == ST_STRING_IN ? (int64_t)st->pos : (int64_t)st->str->u.str.len);
    if (n > 1) {
        long p = a[1] == intern_kw("START") ? 0 : a[1] == intern_kw("END") ? -1 : (long)fixval(a[1]);
        if (p < 0) fseek(st->f, 0, SEEK_END);
        else fseek(st->f, p, SEEK_SET);
        st->unread = 0;
        return T;
    }
    return MKFIX(ftell(st->f));
}
B(f_directory) {
    // (directory "dir/*.ext"): files in dir matching a simple * pattern
    V path = path_string(a[0]);
    char dirbuf[1024];
    snprintf(dirbuf, sizeof dirbuf, "%s", path->u.str.s);
    char *slash = strrchr(dirbuf, '/');
    const char *pattern = "*";
    const char *dirname = ".";
    char prefix[1024] = "";
    if (slash) {
        *slash = 0;
        pattern = slash + 1;
        dirname = dirbuf[0] ? dirbuf : "/";
        snprintf(prefix, sizeof prefix, "%s/", dirbuf);
    } else pattern = dirbuf;
    if (!*pattern) pattern = "*";
    DIR *d = opendir(dirname);
    if (!d) return NIL;
    V r = NIL;
    struct dirent *e;
    const char *star = strchr(pattern, '*');
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        bool match;
        if (!star) match = !strcmp(e->d_name, pattern);
        else {
            size_t pre = star - pattern, post = strlen(star + 1), len = strlen(e->d_name);
            match = len >= pre + post && !strncmp(e->d_name, pattern, pre) && !strcmp(e->d_name + len - post, star + 1);
        }
        if (!match) continue;
        V full = mkstr(prefix);
        str_append(full, e->d_name, strlen(e->d_name));
        r = cons(full, r);
    }
    closedir(d);
    V args[2] = {r, intern("STRING<")};
    args[1] = SYM(intern("STRING<"))->fn;
    return f_sort(2, args);
}
B(f_ensure_directories_exist) {
    V path = path_string(a[0]);
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", path->u.str.s);
    for (char *p = buf + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(buf, 0755); *p = '/'; }
    return values2(path, T);
}

static V V_LOAD_PATHNAME, V_LOAD_VERBOSE;
static V load_stream(V s) {
    V r = NIL;
    for (;;) {
        V x = lisp_read(s);
        if (x == EOF_MARK) break;
        r = eval(x, NIL, NIL);
    }
    return r;
}
static V load_file(V path, bool must_exist) {
    FILE *f = fopen(path->u.str.s, "r");
    if (!f) {
        if (!must_exist) return NIL;
        file_error(path, "cannot load");
    }
    V s = make_stream(ST_FILE, 1);
    s->u.stream->f = f;
    s->u.stream->name = path;
    // skip a #! line
    int c = s_getc(s);
    if (c == '#' && s_peek(s) == '!') { while (c >= 0 && c != '\n') c = s_getc(s); }
    else s_ungetc(s, c);
    size_t sd = sdepth;
    bind_special(V_LOAD_PATHNAME, path);
    bind_special(V_PACKAGE, sym_value(V_PACKAGE));
    load_stream(s);
    unbind_to(sd);
    fclose(f);
    s->u.stream->open = 0;
    return T;
}
B(f_load) {
    if (IS_PTR(a[0]) && a[0]->type == T_STREAM) { load_stream(a[0]); return T; }
    V path = path_string(a[0]);
    bool must = true;
    for (int i = 1; i + 1 < n; i += 2)
        if (a[i] == intern_kw("IF-DOES-NOT-EXIST")) must = a[i + 1] != NIL;
    struct stat st;
    if (stat(path->u.str.s, &st) && !strchr(path->u.str.s, '.')) {
        V p2 = make_string(path->u.str.s, path->u.str.len);
        str_append(p2, ".lisp", 5);
        if (!stat(p2->u.str.s, &st)) path = p2;
    }
    return load_file(path, must);
}

// compile-file: this implementation interprets, so the "compiled" file is
// the source with every top-level form checked by the reader.
B(f_compile_file) {
    V path = path_string(a[0]);
    V out = NIL;
    for (int i = 1; i + 1 < n; i += 2)
        if (a[i] == intern_kw("OUTPUT-FILE")) out = path_string(a[i + 1]);
    FILE *f = fopen(path->u.str.s, "r");
    if (!f) file_error(path, "cannot compile");
    V s = make_stream(ST_FILE, 1);
    s->u.stream->f = f;
    s->u.stream->name = path;
    int forms = 0;
    for (;;) {
        V x = lisp_read(s);
        if (x == EOF_MARK) break;
        forms++;
    }
    fclose(f);
    s->u.stream->open = 0;
    if (out == NIL) {
        out = make_string(path->u.str.s, path->u.str.len);
        char *dot = strrchr(out->u.str.s, '.');
        if (dot && !strchr(dot, '/')) { out->u.str.len = dot - out->u.str.s; out->u.str.s[out->u.str.len] = 0; }
        str_append(out, ".fasl", 5);
    }
    FILE *in = fopen(path->u.str.s, "r"), *o = fopen(out->u.str.s, "w");
    if (!in || !o) {
        if (in) fclose(in);
        if (o) fclose(o);
        file_error(out, "cannot write");
    }
    char buf[4096];
    size_t k;
    while ((k = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, k, o);
    fclose(in);
    fclose(o);
    mv[0] = out;
    mv[1] = NIL;
    mv[2] = NIL;
    mv_n = 3;
    (void)forms;
    return out;
}
B(f_compile) {
    // (compile name [definition]): functions are already in their final form
    if (n > 1 && a[1] != NIL) {
        V f = IS_PTR(a[1]) && a[1]->type == T_CONS ? eval(list(2, FUNCTION, a[1]), NIL, NIL) : a[1];
        if (a[0] != NIL) SYM(a[0])->fn = f;
        return values_n(3, (V[]){a[0] != NIL ? a[0] : f, NIL, NIL});
    }
    return values_n(3, (V[]){a[0], NIL, NIL});
}

// ---------- system ----------
static struct timespec start_time;
static int64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)(t.tv_sec - start_time.tv_sec) * 1000000 + (t.tv_nsec - start_time.tv_nsec) / 1000;
}
B(f_get_internal_real_time) { (void)n; (void)a; return MKFIX(now_us()); }
B(f_get_internal_run_time) { (void)n; (void)a; return MKFIX((int64_t)clock() * 1000000 / CLOCKS_PER_SEC); }
#define UNIX_TO_UNIVERSAL 2208988800LL
B(f_get_universal_time) { (void)n; (void)a; return MKFIX((int64_t)time(NULL) + UNIX_TO_UNIVERSAL); }
B(f_decode_universal_time) {
    time_t t = (time_t)(fixval(a[0]) - UNIX_TO_UNIVERSAL);
    struct tm tm;
    gmtime_r(&t, &tm);
    V vals[9] = {MKFIX(tm.tm_sec), MKFIX(tm.tm_min), MKFIX(tm.tm_hour), MKFIX(tm.tm_mday), MKFIX(tm.tm_mon + 1),
                 MKFIX(tm.tm_year + 1900), MKFIX((tm.tm_wday + 6) % 7), NIL, MKFIX(0)};
    return values_n(9, vals);
}
B(f_encode_universal_time) {
    struct tm tm = {0};
    tm.tm_sec = (int)fixval(a[0]);
    tm.tm_min = (int)fixval(a[1]);
    tm.tm_hour = (int)fixval(a[2]);
    tm.tm_mday = (int)fixval(a[3]);
    tm.tm_mon = (int)fixval(a[4]) - 1;
    tm.tm_year = (int)fixval(a[5]) - 1900;
    return MKFIX((int64_t)timegm(&tm) + UNIX_TO_UNIVERSAL);
}
B(f_sleep) {
    double s = to_double(a[0]);
    struct timespec ts = {(time_t)s, (long)((s - (time_t)s) * 1e9)};
    nanosleep(&ts, NULL);
    return NIL;
}
B(f_exit) {
    int code = 0;
    for (int i = 0; i < n; i++) {
        if (IS_FIX(a[i])) code = (int)FIX(a[i]);
        else if (a[i] == intern_kw("CODE") && i + 1 < n) code = (int)fixval(a[++i]);
    }
    fflush(stdout);
    fflush(stderr);
    exit(code);
}
B(f_getenv) {
    const char *v = getenv(string_des(a[0])->u.str.s);
    return v ? mkstr(v) : NIL;
}
B(f_run_program) {
    // (run-program "cmd" args): runs it through the shell, returns the exit status
    V cmd = make_buffer();
    V prog = string_des(a[0]);
    str_append(cmd, prog->u.str.s, prog->u.str.len);
    if (n > 1)
        for (V l = a[1]; CONSP(l); l = CDR(l)) {
            V s = string_des(CAR(l));
            str_append(cmd, " '", 2);
            str_append(cmd, s->u.str.s, s->u.str.len);
            str_push(cmd, '\'');
        }
    fflush(stdout);
    int st = system(cmd->u.str.s);
    return MKFIX(st);
}
B(f_gc) { (void)n; (void)a; gc_wanted = true; return NIL; }
B(f_room) {
    (void)n; (void)a;
    char buf[200];
    snprintf(buf, sizeof buf, "Heap: %d blocks of %d cells, %zu cells live, %zu collections\n", nblocks, BLOCK_CELLS, live_cells, gc_count);
    s_putstr(sym_value(V_STANDARD_OUTPUT), buf);
    return NIL;
}
B(f_lisp_implementation_type) { (void)n; (void)a; return mkstr("exs Common Lisp"); }
B(f_lisp_implementation_version) { (void)n; (void)a; return mkstr(LISP_VERSION); }
B(f_software_type) { (void)n; (void)a; return mkstr("exs"); }
B(f_machine_type) { (void)n; (void)a; return mkstr("X86-64"); }
B(f_identity_nil) { (void)n; (void)a; return NIL; }

// ---------- macros written in C: backquote and setf ----------
static V S_LIST, S_APPEND, S_CONS_SYM, S_LIST_STAR, S_VECTOR_FROM, S_CALL_SETF;

static bool constant_form(V x) {
    if (CONSP(x)) return CAR(x) == QUOTE;
    if (SYMBOLP(x)) return x == NIL || x == T || (SYM(x)->flags & SYM_KEYWORD);
    return true;
}

static V qq(V x, int depth);

// Turns a list template into (append seg1 seg2 ...) where each segment is a form.
static V qq_list(V x, int depth) {
    V segs = NIL;   // reversed list of segment forms
    V pending = NIL; // reversed items for the current (list ...) segment
    for (;;) {
        if (!CONSP(x)) {
            if (pending != NIL) { segs = cons(cons(S_LIST, nreverse_list(pending)), segs); pending = NIL; }
            if (x != NIL) segs = cons(qq(x, depth), segs);
            break;
        }
        // a dotted unquote: `(a . ,b)
        if (CAR(x) == UNQUOTE && CONSP(CDR(x)) && CDR(CDR(x)) == NIL) {
            if (pending != NIL) { segs = cons(cons(S_LIST, nreverse_list(pending)), segs); pending = NIL; }
            segs = cons(qq(x, depth), segs);
            break;
        }
        V item = CAR(x);
        if (CONSP(item) && CAR(item) == UNQUOTE_SPLICING) {
            if (depth == 0) {
                if (pending != NIL) { segs = cons(cons(S_LIST, nreverse_list(pending)), segs); pending = NIL; }
                // copy unless it is the last segment
                V e = CADR(item);
                if (CDR(x) != NIL) e = list(2, intern("COPY-LIST"), e);
                segs = cons(e, segs);
            } else pending = cons(list(3, S_LIST, list(2, QUOTE, UNQUOTE_SPLICING), qq(CADR(item), depth - 1)), pending);
        } else pending = cons(qq(item, depth), pending);
        x = CDR(x);
    }
    segs = nreverse_list(segs);
    if (segs == NIL) return NIL;
    if (CDR(segs) == NIL) {
        V only = CAR(segs);
        // (copy-list e) alone is just e
        return only;
    }
    // (append (list a b) tail) -> (list* a b tail)
    if (CDR(CDR(segs)) == NIL && CONSP(CAR(segs)) && CAR(CAR(segs)) == S_LIST)
        return cons(S_LIST_STAR, list_from(0, NULL, f_append(2, (V[]){CDR(CAR(segs)), list(1, CADR(segs))})));
    return cons(S_APPEND, segs);
}

static V qq(V x, int depth) {
    if (!CONSP(x)) {
        if (VECTORP(x)) {
            V l = NIL;
            for (size_t i = x->u.vec.len; i-- > 0;) l = cons(x->u.vec.items[i], l);
            return list(3, intern("COERCE"), qq_list(l, depth), list(2, QUOTE, intern("SIMPLE-VECTOR")));
        }
        if (constant_form(x) && !SYMBOLP(x)) return x;
        return list(2, QUOTE, x);
    }
    if (CAR(x) == UNQUOTE) {
        if (depth == 0) return CADR(x);
        return list(3, S_LIST, list(2, QUOTE, UNQUOTE), qq(CADR(x), depth - 1));
    }
    if (CAR(x) == QUASIQUOTE) return list(3, S_LIST, list(2, QUOTE, QUASIQUOTE), qq(CADR(x), depth + 1));
    if (CAR(x) == UNQUOTE_SPLICING) {
        if (depth == 0) lerror(",@ after `: ~S", x);
        return list(3, S_LIST, list(2, QUOTE, UNQUOTE_SPLICING), qq(CADR(x), depth - 1));
    }
    return qq_list(x, depth);
}

B(m_quasiquote) { return qq(CADR(a[0]), 0); }

static V setf1(V place, V val) {
    for (;;) {
        if (SYMBOLP(place)) return list(3, intern("SETQ"), place, val);
        if (!CONSP(place)) lerror("SETF: ~S is not a place", place);
        V head = CAR(place);
        if (!SYMBOLP(head)) lerror("SETF: ~S is not a place", place);
        if (head == intern("THE")) { place = CADDR(place); continue; }
        if (head == intern("GETF")) {
            V g = f_gensym(0, NULL);
            V def = CDDR(CDR(place)) != NIL ? NIL : NIL;
            (void)def;
            return list(3, LET, list(1, list(2, g, val)),
                        list(3, PROGN, setf1(CADR(place), list(4, intern("%PUTF"), CADR(place), CADDR(place), g)), g));
        }
        if (head == intern("VALUES")) {
            // (setf (values a b) form)
            V vars = NIL, sets = NIL;
            for (V p = CDR(place); p != NIL; p = CDR(p)) {
                V g = f_gensym(0, NULL);
                vars = cons(g, vars);
                sets = cons(setf1(CAR(p), g), sets);
            }
            vars = nreverse_list(vars);
            return list(4, intern("MULTIPLE-VALUE-BIND"), vars, val,
                        cons(PROGN, f_append(2, (V[]){nreverse_list(sets), list(1, cons(intern("VALUES"), vars))})));
        }
        V sf = SYM(head)->setf;
        if (sf != NIL && sf->type == T_MACRO) return funcall2(sf->u.mac.fn, CDR(place), val);
        if (sf == NIL) {
            V m = macro_of(head, NIL);
            if (m) { place = call_macro(m, place, NIL); continue; }
        }
        // (%call-setf #'(setf head) args... val)
        return cons(S_CALL_SETF, cons(list(2, FUNCTION, list(2, SETF, head)),
                                      f_append(2, (V[]){CDR(place), list(1, val)})));
    }
}

B(m_setf) {
    V args = CDR(a[0]);
    if (args == NIL) return NIL;
    if (CDDR(args) == NIL) return setf1(CAR(args), CADR(args));
    V forms = NIL;
    for (; args != NIL; args = CDDR(args)) {
        if (CDR(args) == NIL) lerror("SETF: odd number of arguments in ~S", a[0]);
        forms = cons(setf1(CAR(args), CADR(args)), forms);
    }
    return cons(PROGN, nreverse_list(forms));
}
B(f_call_setf) {
    // (%call-setf fn args... val) -> (fn val args...)
    V argv[n - 1];
    argv[0] = a[n - 1];
    for (int i = 1; i < n - 1; i++) argv[i] = a[i];
    return apply(a[0], n - 1, argv);
}
B(f_set_setf_expander) { SYM(check_symbol(a[0]))->setf = make_macro(a[1]); return a[0]; }
B(f_setf_function_p) { V s = SYM(check_symbol(a[0]))->setf; return BOOL(s != NIL); }

// ---------- registration ----------
static void defn(const char *name, cfn_t f, int min, int max) {
    V s = intern(name);
    SYM(s)->fn = make_builtin(name, f, min, max);
}
static void defn_mv(const char *name, cfn_t f, int min, int max) {
    defn(name, f, min, max);
    SYM(intern(name))->fn->flags |= 1;
}
static void defsetf_c(const char *name, cfn_t f, int min, int max) {
    char buf[80];
    snprintf(buf, sizeof buf, "(SETF %s)", name);
    V b = make_builtin(NULL, f, min, max);
    b->u.bi.name = list(2, SETF, intern(name));
    SYM(intern(name))->setf = b;
}
static void defmacro_c(const char *name, cfn_t f) {
    V s = intern(name);
    SYM(s)->fn = make_macro(make_builtin(name, f, 2, 2));
}

static void init_builtins(void) {
    // numbers
    defn("+", f_add, 0, -1); defn("*", f_mul, 0, -1); defn("-", f_sub, 1, -1); defn("/", f_div, 1, -1);
    defn("=", f_numeq, 1, -1); defn("/=", f_numne, 1, -1); defn("<", f_lt, 1, -1); defn(">", f_gt, 1, -1);
    defn("<=", f_le, 1, -1); defn(">=", f_ge, 1, -1); defn("MAX", f_max, 1, -1); defn("MIN", f_min, 1, -1);
    defn("1+", f_1plus, 1, 1); defn("1-", f_1minus, 1, 1); defn("ABS", f_abs, 1, 1);
    defn("ZEROP", f_zerop, 1, 1); defn("PLUSP", f_plusp, 1, 1); defn("MINUSP", f_minusp, 1, 1);
    defn("EVENP", f_evenp, 1, 1); defn("ODDP", f_oddp, 1, 1); defn("NUMBERP", f_numberp, 1, 1);
    defn("INTEGERP", f_integerp, 1, 1); defn("RATIONALP", f_rationalp, 1, 1); defn("FLOATP", f_floatp, 1, 1);
    defn("REALP", f_realp, 1, 1); defn("COMPLEXP", f_complexp, 1, 1);
    defn_mv("FLOOR", f_floor, 1, 2); defn_mv("CEILING", f_ceiling, 1, 2); defn_mv("TRUNCATE", f_truncate, 1, 2);
    defn_mv("ROUND", f_round, 1, 2); defn_mv("FFLOOR", f_ffloor, 1, 2); defn_mv("FCEILING", f_fceiling, 1, 2);
    defn_mv("FTRUNCATE", f_ftruncate, 1, 2); defn_mv("FROUND", f_fround, 1, 2);
    defn("MOD", f_mod, 2, 2); defn("REM", f_rem, 2, 2); defn("GCD", f_gcd, 0, -1); defn("LCM", f_lcm, 0, -1);
    defn("EXPT", f_expt, 2, 2); defn("SQRT", f_sqrt, 1, 1); defn("ISQRT", f_isqrt, 1, 1); defn("EXP", f_exp, 1, 1);
    defn("LOG", f_log, 1, 2); defn("SIN", f_sin, 1, 1); defn("COS", f_cos, 1, 1); defn("TAN", f_tan, 1, 1);
    defn("ASIN", f_asin, 1, 1); defn("ACOS", f_acos, 1, 1); defn("ATAN", f_atan, 1, 2);
    defn("SINH", f_sinh, 1, 1); defn("COSH", f_cosh, 1, 1); defn("TANH", f_tanh, 1, 1);
    defn("ASINH", f_asinh, 1, 1); defn("ACOSH", f_acosh, 1, 1); defn("ATANH", f_atanh, 1, 1);
    defn("FLOAT", f_float, 1, 2); defn("RATIONAL", f_rational, 1, 1); defn("RATIONALIZE", f_rational, 1, 1);
    defn("NUMERATOR", f_numerator, 1, 1); defn("DENOMINATOR", f_denominator, 1, 1); defn("SIGNUM", f_signum, 1, 1);
    defn("LOGAND", f_logand, 0, -1); defn("LOGIOR", f_logior, 0, -1); defn("LOGXOR", f_logxor, 0, -1);
    defn("LOGNOT", f_lognot, 1, 1); defn("ASH", f_ash, 2, 2); defn("LOGBITP", f_logbitp, 2, 2);
    defn("LOGTEST", f_logtest, 2, 2); defn("INTEGER-LENGTH", f_integer_length, 1, 1); defn("LOGCOUNT", f_logcount, 1, 1);
    defn("RANDOM", f_random, 1, 2); defn("MAKE-RANDOM-STATE", f_make_random_state, 0, 1);
    defn_mv("PARSE-INTEGER", f_parse_integer, 1, -1);
    // lists
    defn("CONS", f_cons, 2, 2); defn("CAR", f_car, 1, 1); defn("CDR", f_cdr, 1, 1); defn("LIST", f_list, 0, -1);
    defn("LIST*", f_list_star, 1, -1); defn("CONSP", f_consp, 1, 1); defn("LISTP", f_listp, 1, 1);
    defn("ATOM", f_atom, 1, 1); defn("NULL", f_null, 1, 1); defn("ENDP", f_endp, 1, 1);
    defn("RPLACA", f_rplaca, 2, 2); defn("RPLACD", f_rplacd, 2, 2);
    defsetf_c("CAR", f_set_car, 2, 2); defsetf_c("CDR", f_set_cdr, 2, 2);
    defsetf_c("FIRST", f_set_car, 2, 2); defsetf_c("REST", f_set_cdr, 2, 2);
    defn("NTH", f_nth, 2, 2); defsetf_c("NTH", f_set_nth, 3, 3); defn("NTHCDR", f_nthcdr, 2, 2);
    defn("APPEND", f_append, 0, -1); defn("NCONC", f_nconc, 0, -1); defn("REVAPPEND", f_revappend, 2, 2);
    defn("NRECONC", f_nreconc, 2, 2); defn("LAST", f_last, 1, 2); defn("BUTLAST", f_butlast, 1, 2);
    defn("NBUTLAST", f_nbutlast, 1, 2); defn("COPY-LIST", f_copy_list, 1, 1); defn("COPY-TREE", f_copy_tree, 1, 1);
    defn("COPY-ALIST", f_copy_tree, 1, 1);
    defn("MAKE-LIST", f_make_list, 1, -1); defn("LIST-LENGTH", f_list_length, 1, 1);
    defn("MEMBER", f_member, 2, -1); defn("MEMBER-IF", f_member_if, 2, -1); defn("MEMBER-IF-NOT", f_member_if_not, 2, -1);
    defn("ASSOC", f_assoc, 2, -1); defn("ASSOC-IF", f_assoc_if, 2, -1); defn("ASSOC-IF-NOT", f_assoc_if_not, 2, -1);
    defn("RASSOC", f_rassoc, 2, -1); defn("RASSOC-IF", f_rassoc_if, 2, -1);
    defn("ACONS", f_acons, 3, 3); defn("PAIRLIS", f_pairlis, 2, 3);
    defn("GETF", f_getf, 2, 3); defn("%PUTF", f_putf, 3, 3); defn_mv("%REMF", f_remf, 2, 2);
    defn_mv("GET-PROPERTIES", f_get_properties, 2, 2);
    defn("GET", f_get, 2, 3); defsetf_c("GET", f_set_get, 3, 4); defn("REMPROP", f_remprop, 2, 2);
    defn("SYMBOL-PLIST", f_symbol_plist, 1, 1); defsetf_c("SYMBOL-PLIST", f_set_symbol_plist, 2, 2);
    defn("SUBST", f_subst, 3, -1); defn("SUBST-IF", f_subst_if, 3, -1); defn("NSUBST", f_subst, 3, -1);
    defn("SUBLIS", f_sublis, 2, -1); defn("NSUBLIS", f_sublis, 2, -1); defn("TREE-EQUAL", f_tree_equal, 2, -1);
    defn("LDIFF", f_ldiff, 2, 2); defn("TAILP", f_tailp, 2, 2);
    defn("ADJOIN", f_adjoin, 2, -1); defn("UNION", f_union, 2, -1); defn("NUNION", f_union, 2, -1);
    defn("INTERSECTION", f_intersection, 2, -1); defn("NINTERSECTION", f_intersection, 2, -1);
    defn("SET-DIFFERENCE", f_set_difference, 2, -1); defn("NSET-DIFFERENCE", f_set_difference, 2, -1);
    defn("SET-EXCLUSIVE-OR", f_set_exclusive_or, 2, -1); defn("SUBSETP", f_subsetp, 2, -1);
    // sequences
    defn("LENGTH", f_length, 1, 1); defn("ELT", f_elt, 2, 2); defsetf_c("ELT", f_set_elt, 3, 3);
    defn("SUBSEQ", f_subseq, 2, 3); defsetf_c("SUBSEQ", f_set_subseq, 3, 4); defn("COPY-SEQ", f_copy_seq, 1, 1);
    defn("REVERSE", f_reverse, 1, 1); defn("NREVERSE", f_nreverse, 1, 1);
    defn("FIND", f_find, 2, -1); defn("FIND-IF", f_find_if, 2, -1); defn("FIND-IF-NOT", f_find_if_not, 2, -1);
    defn("POSITION", f_position, 2, -1); defn("POSITION-IF", f_position_if, 2, -1); defn("POSITION-IF-NOT", f_position_if_not, 2, -1);
    defn("COUNT", f_count, 2, -1); defn("COUNT-IF", f_count_if, 2, -1); defn("COUNT-IF-NOT", f_count_if_not, 2, -1);
    defn("REMOVE", f_remove, 2, -1); defn("REMOVE-IF", f_remove_if, 2, -1); defn("REMOVE-IF-NOT", f_remove_if_not, 2, -1);
    defn("DELETE", f_remove, 2, -1); defn("DELETE-IF", f_remove_if, 2, -1); defn("DELETE-IF-NOT", f_remove_if_not, 2, -1);
    defn("SUBSTITUTE", f_substitute, 3, -1); defn("SUBSTITUTE-IF", f_substitute_if, 3, -1); defn("SUBSTITUTE-IF-NOT", f_substitute_if_not, 3, -1);
    defn("NSUBSTITUTE", f_substitute, 3, -1); defn("NSUBSTITUTE-IF", f_substitute_if, 3, -1);
    defn("REMOVE-DUPLICATES", f_remove_duplicates, 1, -1); defn("DELETE-DUPLICATES", f_remove_duplicates, 1, -1);
    defn("FILL", f_fill, 2, -1); defn("REPLACE", f_replace, 2, -1); defn("SEARCH", f_search, 2, -1);
    defn("MISMATCH", f_mismatch, 2, -1); defn("SORT", f_sort, 2, 4); defn("STABLE-SORT", f_sort, 2, 4);
    defn("MERGE", f_merge, 4, 6); defn("REDUCE", f_reduce, 2, -1); defn("MAP", f_map, 3, -1);
    defn("MAP-INTO", f_map_into, 2, -1); defn("MAPCAR", f_mapcar, 2, -1); defn("MAPC", f_mapc, 2, -1);
    defn("MAPCAN", f_mapcan, 2, -1); defn("MAPLIST", f_maplist, 2, -1); defn("MAPL", f_mapl, 2, -1);
    defn("MAPCON", f_mapcon, 2, -1); defn("EVERY", f_every, 2, -1); defn("SOME", f_some, 2, -1);
    defn("NOTANY", f_notany, 2, -1); defn("NOTEVERY", f_notevery, 2, -1); defn("CONCATENATE", f_concatenate, 1, -1);
    // characters and strings
    defn("CHAR-CODE", f_char_code, 1, 1); defn("CHAR-INT", f_char_code, 1, 1); defn("CODE-CHAR", f_code_char, 1, 1);
    defn("CHAR-UPCASE", f_char_upcase, 1, 1); defn("CHAR-DOWNCASE", f_char_downcase, 1, 1);
    defn("ALPHA-CHAR-P", f_alpha_char_p, 1, 1); defn("ALPHANUMERICP", f_alphanumericp, 1, 1);
    defn("UPPER-CASE-P", f_upper_case_p, 1, 1); defn("LOWER-CASE-P", f_lower_case_p, 1, 1);
    defn("BOTH-CASE-P", f_both_case_p, 1, 1); defn("GRAPHIC-CHAR-P", f_graphic_char_p, 1, 1);
    defn("CHARACTERP", f_characterp, 1, 1); defn("DIGIT-CHAR-P", f_digit_char_p, 1, 2); defn("DIGIT-CHAR", f_digit_char, 1, 2);
    defn("CHAR-NAME", f_char_name, 1, 1); defn("NAME-CHAR", f_name_char, 1, 1);
    defn("CHAR=", f_char_eq, 1, -1); defn("CHAR<", f_char_lt, 1, -1); defn("CHAR>", f_char_gt, 1, -1);
    defn("CHAR<=", f_char_le, 1, -1); defn("CHAR>=", f_char_ge, 1, -1); defn("CHAR/=", f_char_ne, 1, -1);
    defn("CHAR-EQUAL", f_char_equal, 1, -1); defn("CHAR-LESSP", f_char_lessp, 1, -1); defn("CHAR-GREATERP", f_char_greaterp, 1, -1);
    defn("STRINGP", f_stringp, 1, 1); defn("STRING", f_string, 1, 1);
    defn("CHAR", f_char, 2, 2); defn("SCHAR", f_char, 2, 2); defsetf_c("CHAR", f_set_char, 3, 3); defsetf_c("SCHAR", f_set_char, 3, 3);
    defn("MAKE-STRING", f_make_string, 1, -1);
    defn("STRING-UPCASE", f_string_upcase, 1, -1); defn("STRING-DOWNCASE", f_string_downcase, 1, -1);
    defn("STRING-CAPITALIZE", f_string_capitalize, 1, -1); defn("NSTRING-UPCASE", f_nstring_upcase, 1, -1);
    defn("NSTRING-DOWNCASE", f_nstring_downcase, 1, -1); defn("NSTRING-CAPITALIZE", f_nstring_capitalize, 1, -1);
    defn("STRING-TRIM", f_string_trim, 2, 2); defn("STRING-LEFT-TRIM", f_string_left_trim, 2, 2);
    defn("STRING-RIGHT-TRIM", f_string_right_trim, 2, 2);
    defn("STRING=", f_string_eq, 2, -1); defn("STRING<", f_string_lt, 2, -1); defn("STRING>", f_string_gt, 2, -1);
    defn("STRING<=", f_string_le, 2, -1); defn("STRING>=", f_string_ge, 2, -1); defn("STRING/=", f_string_ne, 2, -1);
    defn("STRING-EQUAL", f_string_equal, 2, -1); defn("STRING-LESSP", f_string_lessp, 2, -1);
    defn("STRING-GREATERP", f_string_greaterp, 2, -1); defn("STRING-NOT-GREATERP", f_string_not_greaterp, 2, -1);
    defn("STRING-NOT-LESSP", f_string_not_lessp, 2, -1); defn("STRING-NOT-EQUAL", f_string_not_equal, 2, -1);
    // symbols
    defn("SYMBOLP", f_symbolp, 1, 1); defn("KEYWORDP", f_keywordp, 1, 1); defn("SYMBOL-NAME", f_symbol_name, 1, 1);
    defn("SYMBOL-PACKAGE", f_symbol_package, 1, 1); defn("MAKE-SYMBOL", f_make_symbol, 1, 1);
    defn("GENSYM", f_gensym, 0, 1); defn("GENTEMP", f_gensym, 0, 2); defn_mv("INTERN", f_intern, 1, 2);
    defn_mv("FIND-SYMBOL", f_find_symbol, 1, 2);
    defn("SYMBOL-VALUE", f_symbol_value, 1, 1); defsetf_c("SYMBOL-VALUE", f_set_symbol_value, 2, 2);
    defn("SET", f_set, 2, 2); defn("BOUNDP", f_boundp, 1, 1); defn("MAKUNBOUND", f_makunbound, 1, 1);
    defn("FBOUNDP", f_fboundp, 1, 1); defn("FMAKUNBOUND", f_fmakunbound, 1, 1);
    defn("SYMBOL-FUNCTION", f_symbol_function, 1, 1); defsetf_c("SYMBOL-FUNCTION", f_set_symbol_function, 2, 2);
    defn("FDEFINITION", f_symbol_function, 1, 1); defsetf_c("FDEFINITION", f_set_symbol_function, 2, 2);
    defn("MACRO-FUNCTION", f_macro_function, 1, 2); defsetf_c("MACRO-FUNCTION", f_set_macro_function, 2, 3);
    defn("SPECIAL-OPERATOR-P", f_special_operator_p, 1, 1); defn("%PROCLAIM-SPECIAL", f_proclaim_special, 0, -1);
    defn("%DEFCONSTANT", f_proclaim_constant, 2, 2); defn("CONSTANTP", f_constantp, 1, 2);
    defn("%DEFTYPE", f_set_deftype, 2, 2);
    // equality, types, evaluation
    defn("EQ", f_eq, 2, 2); defn("EQL", f_eql, 2, 2); defn("EQUAL", f_equal, 2, 2); defn("EQUALP", f_equalp, 2, 2);
    defn("NOT", f_not, 1, 1); defn("IDENTITY", f_identity, 1, 1);
    defn_mv("VALUES", f_values, 0, -1); defn_mv("VALUES-LIST", f_values_list, 1, 1);
    defn_mv("FUNCALL", f_funcall, 1, -1); defn_mv("APPLY", f_apply, 2, -1);
    defn("FUNCTIONP", f_functionp, 1, 1); defn("TYPEP", f_typep, 2, 3); defn("TYPE-OF", f_type_of, 1, 1);
    defn("CLASS-OF", f_class_of, 1, 1); defn("FIND-CLASS", f_find_class, 1, 3); defn("CLASS-NAME", f_class_name, 1, 1);
    defn_mv("SUBTYPEP", f_subtypep, 2, 3); defn_mv("EVAL", f_eval, 1, 1);
    defn_mv("MACROEXPAND-1", f_macroexpand_1, 1, 2); defn_mv("MACROEXPAND", f_macroexpand, 1, 2);
    // arrays and hash tables
    defn("VECTOR", f_vector, 0, -1); defn("VECTORP", f_vectorp, 1, 1); defn("SIMPLE-VECTOR-P", f_simple_vector_p, 1, 1);
    defn("ARRAYP", f_arrayp, 1, 1); defn("MAKE-ARRAY", f_make_array, 1, -1);
    defn("AREF", f_aref, 1, -1); defsetf_c("AREF", f_set_aref, 2, -1);
    defn("ROW-MAJOR-AREF", f_row_major_aref, 2, 2); defsetf_c("ROW-MAJOR-AREF", f_set_row_major_aref, 3, 3);
    defn("SVREF", f_svref, 2, 2); defsetf_c("SVREF", f_set_svref, 3, 3);
    defn("ARRAY-DIMENSIONS", f_array_dimensions, 1, 1); defn("ARRAY-RANK", f_array_rank, 1, 1);
    defn("ARRAY-DIMENSION", f_array_dimension, 2, 2); defn("ARRAY-TOTAL-SIZE", f_array_total_size, 1, 1);
    defn("ARRAY-IN-BOUNDS-P", f_array_in_bounds_p, 1, -1);
    defn("FILL-POINTER", f_fill_pointer, 1, 1); defsetf_c("FILL-POINTER", f_set_fill_pointer, 2, 2);
    defn("ARRAY-HAS-FILL-POINTER-P", f_array_has_fill_pointer_p, 1, 1); defn("ADJUSTABLE-ARRAY-P", f_adjustable_array_p, 1, 1);
    defn("VECTOR-PUSH", f_vector_push, 2, 2); defn("VECTOR-PUSH-EXTEND", f_vector_push_extend, 2, 3);
    defn("VECTOR-POP", f_vector_pop, 1, 1); defn("ADJUST-ARRAY", f_adjust_array, 2, -1);
    defn("MAKE-HASH-TABLE", f_make_hash_table, 0, -1); defn_mv("GETHASH", f_gethash, 2, 3);
    defsetf_c("GETHASH", f_set_gethash, 3, 4); defn("REMHASH", f_remhash, 2, 2); defn("CLRHASH", f_clrhash, 1, 1);
    defn("HASH-TABLE-COUNT", f_hash_table_count, 1, 1); defn("HASH-TABLE-P", f_hash_table_p, 1, 1);
    defn("HASH-TABLE-TEST", f_hash_table_test, 1, 1); defn("HASH-TABLE-SIZE", f_hash_table_size, 1, 1);
    defn("%HASH-ENTRIES", f_hash_entries, 1, 1); defn("MAPHASH", f_maphash, 2, 2); defn("SXHASH", f_sxhash, 1, 1);
    // conditions and CLOS
    defn("ERROR", f_error, 1, -1); defn("SIGNAL", f_signal, 1, -1); defn("MAKE-CONDITION", f_make_condition, 1, -1);
    defn("INVOKE-DEBUGGER", f_invoke_debugger, 1, 1);
    defn("FIND-RESTART", f_find_restart, 1, 2); defn("COMPUTE-RESTARTS", f_compute_restarts, 0, 1);
    defn_mv("INVOKE-RESTART", f_invoke_restart, 1, -1); defn("RESTART-NAME", f_restart_name, 1, 1);
    defn("%DEFCLASS", f_defclass, 4, 6); defn("ALLOCATE-INSTANCE", f_allocate_instance, 1, -1);
    defn("MAKE-INSTANCE", f_make_instance, 1, -1); defn("%DEFAULT-INITIALIZE", f_default_initialize, 1, -1);
    defn("REINITIALIZE-INSTANCE", f_reinitialize_instance, 1, -1);
    defn("SLOT-VALUE", f_slot_value, 2, 2); defsetf_c("SLOT-VALUE", f_set_slot_value, 3, 3);
    defn("SLOT-BOUNDP", f_slot_boundp, 2, 2); defn("SLOT-MAKUNBOUND", f_slot_makunbound, 2, 2);
    defn("SLOT-EXISTS-P", f_slot_exists_p, 2, 2); defn("%CLASS-SLOT-NAMES", f_class_slot_names, 1, 1);
    defn("CLASS-PRECEDENCE-LIST", f_class_precedence_list, 1, 1);
    defn("CLASS-DIRECT-SUPERCLASSES", f_class_direct_superclasses, 1, 1);
    defn("ENSURE-GENERIC-FUNCTION", f_ensure_generic, 1, 2); defn("%DEFMETHOD", f_defmethod, 4, 4);
    defn_mv("CALL-NEXT-METHOD", f_call_next_method, 0, -1); defn("NEXT-METHOD-P", f_next_method_p, 0, 0);
    defn("GENERIC-FUNCTION-METHODS", f_generic_function_methods, 1, 1); defn("REMOVE-METHOD", f_remove_method, 2, 2);
    defn("FIND-METHOD", f_find_method, 3, 4); defn("METHOD-QUALIFIERS", f_method_qualifiers, 1, 1);
    defn("METHOD-SPECIALIZERS", f_method_specializers, 1, 1);
    defn("%MAKE-STRUCT", f_make_struct, 1, -1); defn("%SREF", f_sref, 3, 3); defn("%SET-SREF", f_set_sref, 4, 4);
    defn("%COPY-INSTANCE", f_copy_instance, 1, 1); defn("%STRUCTUREP", f_structurep, 1, 1);
    defn("%PRINT-UNREADABLE", f_print_unreadable, 5, 5); defn("%REPORT-CONDITION", f_report_condition, 2, 2);
    defn("%DEFAULT-PRINT-OBJECT", f_default_print_object, 2, 2);
    // streams
    defn("WRITE-STRING", f_write_string, 1, -1); defn("WRITE-LINE", f_write_line, 1, -1);
    defn("WRITE-CHAR", f_write_char, 1, 2); defn("TERPRI", f_terpri, 0, 1); defn("FRESH-LINE", f_fresh_line, 0, 1);
    defn("PRIN1", f_prin1, 1, 2); defn("PRINC", f_princ, 1, 2); defn("PRINT", f_print, 1, 2); defn("PPRINT", f_pprint, 1, 2);
    defn("WRITE", f_write, 1, -1); defn("PRIN1-TO-STRING", f_prin1_to_string, 1, 1);
    defn("PRINC-TO-STRING", f_princ_to_string, 1, 1); defn("WRITE-TO-STRING", f_write_to_string, 1, -1);
    defn("FORMAT", f_format, 2, -1); defn("FINISH-OUTPUT", f_finish_output, 0, 1);
    defn("FORCE-OUTPUT", f_finish_output, 0, 1); defn("CLEAR-OUTPUT", f_finish_output, 0, 1);
    defn_mv("READ-LINE", f_read_line, 0, 4); defn("READ-CHAR", f_read_char, 0, 4);
    defn("READ-CHAR-NO-HANG", f_read_char_no_hang, 0, 4); defn("PEEK-CHAR", f_peek_char, 0, 5);
    defn("UNREAD-CHAR", f_unread_char, 1, 2); defn("LISTEN", f_listen, 0, 1); defn("CLEAR-INPUT", f_clear_input, 0, 1);
    defn("READ", f_read, 0, 4); defn("READ-PRESERVING-WHITESPACE", f_read_preserving_whitespace, 0, 4);
    defn_mv("READ-FROM-STRING", f_read_from_string, 1, -1);
    defn("MAKE-STRING-OUTPUT-STREAM", f_make_string_output_stream, 0, -1);
    defn("GET-OUTPUT-STREAM-STRING", f_get_output_stream_string, 1, 1);
    defn("MAKE-STRING-INPUT-STREAM", f_make_string_input_stream, 1, 3);
    defn("STREAMP", f_streamp, 1, 1); defn("INPUT-STREAM-P", f_input_stream_p, 1, 1);
    defn("OUTPUT-STREAM-P", f_output_stream_p, 1, 1); defn("OPEN-STREAM-P", f_open_stream_p, 1, 1);
    defn("OPEN", f_open, 1, -1); defn("CLOSE", f_close, 1, -1); defn("PROBE-FILE", f_probe_file, 1, 1);
    defn("TRUENAME", f_probe_file, 1, 1);
    defn("DELETE-FILE", f_delete_file, 1, 1); defn("RENAME-FILE", f_rename_file, 2, 2);
    defn("FILE-LENGTH", f_file_length, 1, 1); defn("FILE-POSITION", f_file_position, 1, 2);
    defn("DIRECTORY", f_directory, 1, -1); defn_mv("ENSURE-DIRECTORIES-EXIST", f_ensure_directories_exist, 1, -1);
    defn("LOAD", f_load, 1, -1); defn_mv("COMPILE-FILE", f_compile_file, 1, -1); defn_mv("COMPILE", f_compile, 1, 2);
    // system
    defn("GET-INTERNAL-REAL-TIME", f_get_internal_real_time, 0, 0);
    defn("GET-INTERNAL-RUN-TIME", f_get_internal_run_time, 0, 0);
    defn("GET-UNIVERSAL-TIME", f_get_universal_time, 0, 0);
    defn_mv("DECODE-UNIVERSAL-TIME", f_decode_universal_time, 1, 2);
    defn("ENCODE-UNIVERSAL-TIME", f_encode_universal_time, 6, 7);
    defn("SLEEP", f_sleep, 1, 1); defn("EXIT", f_exit, 0, -1); defn("QUIT", f_exit, 0, -1);
    defn("GETENV", f_getenv, 1, 1); defn("POSIX-GETENV", f_getenv, 1, 1); defn("RUN-PROGRAM", f_run_program, 1, -1);
    defn("GC", f_gc, 0, -1); defn("ROOM", f_room, 0, 1);
    defn("LISP-IMPLEMENTATION-TYPE", f_lisp_implementation_type, 0, 0);
    defn("LISP-IMPLEMENTATION-VERSION", f_lisp_implementation_version, 0, 0);
    defn("SOFTWARE-TYPE", f_software_type, 0, 0); defn("MACHINE-TYPE", f_machine_type, 0, 0);
    defn("SOFTWARE-VERSION", f_lisp_implementation_version, 0, 0); defn("MACHINE-VERSION", f_identity_nil, 0, 0);
    // C macros
    defmacro_c("QUASIQUOTE", m_quasiquote);
    defmacro_c("SETF", m_setf);
    defn_mv("%CALL-SETF", f_call_setf, 2, -1);
    defn("%SET-SETF-EXPANDER", f_set_setf_expander, 2, 2);
    defn("%SETF-FUNCTION-P", f_setf_function_p, 1, 1);
}

static void init_special_forms(void) {
    def_sf("QUOTE", SF_QUOTE); def_sf("IF", SF_IF); def_sf("PROGN", SF_PROGN); def_sf("LET", SF_LET);
    def_sf("LET*", SF_LETSTAR); def_sf("SETQ", SF_SETQ); def_sf("FUNCTION", SF_FUNCTION); def_sf("LAMBDA", SF_LAMBDA);
    def_sf("FLET", SF_FLET); def_sf("LABELS", SF_LABELS); def_sf("MACROLET", SF_MACROLET);
    def_sf("SYMBOL-MACROLET", SF_SYMBOL_MACROLET); def_sf("BLOCK", SF_BLOCK); def_sf("RETURN-FROM", SF_RETURN_FROM);
    def_sf("TAGBODY", SF_TAGBODY); def_sf("GO", SF_GO); def_sf("CATCH", SF_CATCH); def_sf("THROW", SF_THROW);
    def_sf("UNWIND-PROTECT", SF_UNWIND_PROTECT); def_sf("MULTIPLE-VALUE-CALL", SF_MVCALL);
    def_sf("MULTIPLE-VALUE-PROG1", SF_MVPROG1); def_sf("THE", SF_THE); def_sf("LOCALLY", SF_LOCALLY);
    def_sf("EVAL-WHEN", SF_EVAL_WHEN); def_sf("LOAD-TIME-VALUE", SF_LOAD_TIME_VALUE); def_sf("PROGV", SF_PROGV);
    def_sf("HANDLER-CASE", SF_HANDLER_CASE); def_sf("HANDLER-BIND", SF_HANDLER_BIND);
    def_sf("RESTART-CASE", SF_RESTART_CASE); def_sf("DEFUN", SF_DEFUN); def_sf("DEFMACRO", SF_DEFMACRO);
    def_sf("MULTIPLE-VALUE-BIND", SF_MVBIND); def_sf("DESTRUCTURING-BIND", SF_DBIND); def_sf("AND", SF_AND);
    def_sf("OR", SF_OR); def_sf("COND", SF_COND); def_sf("WHEN", SF_WHEN); def_sf("UNLESS", SF_UNLESS);
    def_sf("RETURN", SF_RETURN); def_sf("PSETQ", SF_PSETQ); def_sf("DECLARE", SF_DECLARE);
}

static void init_classes(void) {
    C_T = builtin_class("T", 0);
    C_STANDARD_OBJECT = builtin_class("STANDARD-OBJECT", 1, C_T);
    C_STANDARD_OBJECT->u.cls->kind = CK_STANDARD;
    C_STRUCTURE_OBJECT = builtin_class("STRUCTURE-OBJECT", 1, C_T);
    C_STRUCTURE_OBJECT->u.cls->kind = CK_STRUCT;
    C_NUMBER = builtin_class("NUMBER", 1, C_T);
    V real = builtin_class("REAL", 1, C_NUMBER);
    V rational = builtin_class("RATIONAL", 1, real);
    C_INTEGER = builtin_class("INTEGER", 1, rational);
    C_FIXNUM = builtin_class("FIXNUM", 1, C_INTEGER);
    C_BIGNUM = builtin_class("BIGNUM", 1, C_INTEGER);
    C_RATIO = builtin_class("RATIO", 1, rational);
    V flt = builtin_class("FLOAT", 1, real);
    C_FLOAT = builtin_class("DOUBLE-FLOAT", 1, flt);
    C_CHARACTER = builtin_class("CHARACTER", 1, C_T);
    C_SYMBOL = builtin_class("SYMBOL", 1, C_T);
    C_KEYWORD = builtin_class("KEYWORD", 1, C_SYMBOL);
    C_SEQUENCE = builtin_class("SEQUENCE", 1, C_T);
    C_LIST = builtin_class("LIST", 1, C_SEQUENCE);
    C_CONS = builtin_class("CONS", 1, C_LIST);
    C_NULL = builtin_class("NULL", 2, C_SYMBOL, C_LIST);
    C_ARRAY = builtin_class("ARRAY", 1, C_T);
    C_VECTOR = builtin_class("VECTOR", 2, C_ARRAY, C_SEQUENCE);
    C_SIMPLE_VECTOR = builtin_class("SIMPLE-VECTOR", 1, C_VECTOR);
    C_STRING = builtin_class("STRING", 1, C_VECTOR);
    C_HASH = builtin_class("HASH-TABLE", 1, C_T);
    C_FUNCTION = builtin_class("FUNCTION", 1, C_T);
    V gfc = builtin_class("GENERIC-FUNCTION", 1, C_FUNCTION);
    C_GENERIC = builtin_class("STANDARD-GENERIC-FUNCTION", 1, gfc);
    C_STREAM = builtin_class("STREAM", 1, C_T);
    C_STRING_STREAM = builtin_class("STRING-STREAM", 1, C_STREAM);
    C_FILE_STREAM = builtin_class("FILE-STREAM", 1, C_STREAM);
    C_CLASS = builtin_class("CLASS", 1, C_STANDARD_OBJECT);
    C_STANDARD_CLASS = builtin_class("STANDARD-CLASS", 1, C_CLASS);
    C_BUILTIN_CLASS = builtin_class("BUILT-IN-CLASS", 1, C_CLASS);
    C_STRUCTURE_CLASS = builtin_class("STRUCTURE-CLASS", 1, C_CLASS);

    // conditions
    C_CONDITION = make_class(intern("CONDITION"), list(1, C_T), CK_CONDITION, NIL);
#define CC(name, slots, ...) condition_class(name, list(__VA_ARGS__), slots)
#define FC(name) find_class(intern(name), true)
    CC("SIMPLE-CONDITION", "FORMAT-CONTROL FORMAT-ARGUMENTS", 1, C_CONDITION);
    CC("SERIOUS-CONDITION", NULL, 1, C_CONDITION);
    CC("ERROR", NULL, 1, FC("SERIOUS-CONDITION"));
    CC("WARNING", NULL, 1, C_CONDITION);
    CC("STYLE-WARNING", NULL, 1, FC("WARNING"));
    CC("SIMPLE-ERROR", NULL, 2, FC("SIMPLE-CONDITION"), FC("ERROR"));
    CC("SIMPLE-WARNING", NULL, 2, FC("SIMPLE-CONDITION"), FC("WARNING"));
    CC("STORAGE-CONDITION", NULL, 2, FC("SIMPLE-CONDITION"), FC("SERIOUS-CONDITION"));
    CC("TYPE-ERROR", "DATUM EXPECTED-TYPE", 1, FC("ERROR"));
    CC("SIMPLE-TYPE-ERROR", NULL, 2, FC("SIMPLE-CONDITION"), FC("TYPE-ERROR"));
    CC("PROGRAM-ERROR", NULL, 2, FC("SIMPLE-CONDITION"), FC("ERROR"));
    CC("CONTROL-ERROR", NULL, 2, FC("SIMPLE-CONDITION"), FC("ERROR"));
    CC("PARSE-ERROR", NULL, 2, FC("SIMPLE-CONDITION"), FC("ERROR"));
    CC("CELL-ERROR", "NAME", 1, FC("ERROR"));
    CC("UNBOUND-VARIABLE", NULL, 1, FC("CELL-ERROR"));
    CC("UNDEFINED-FUNCTION", NULL, 1, FC("CELL-ERROR"));
    CC("UNBOUND-SLOT", "INSTANCE", 1, FC("CELL-ERROR"));
    CC("ARITHMETIC-ERROR", "OPERATION OPERANDS", 1, FC("ERROR"));
    CC("DIVISION-BY-ZERO", NULL, 1, FC("ARITHMETIC-ERROR"));
    CC("FLOATING-POINT-OVERFLOW", NULL, 1, FC("ARITHMETIC-ERROR"));
    CC("FLOATING-POINT-UNDERFLOW", NULL, 1, FC("ARITHMETIC-ERROR"));
    CC("STREAM-ERROR", "STREAM", 1, FC("ERROR"));
    CC("END-OF-FILE", NULL, 1, FC("STREAM-ERROR"));
    CC("READER-ERROR", NULL, 1, FC("PARSE-ERROR"));
    CC("FILE-ERROR", "PATHNAME", 2, FC("SIMPLE-CONDITION"), FC("ERROR"));
    CC("PACKAGE-ERROR", "PACKAGE", 1, FC("ERROR"));
    CC("PRINT-NOT-READABLE", "OBJECT", 1, FC("ERROR"));
#undef CC
#undef FC
    // restarts are ordinary objects
    V rslots = NIL;
    const char *rs[] = {"NAME", "TAG", "INDEX", "REPORT"};
    for (int i = 3; i >= 0; i--) rslots = cons(make_slotdef(intern(rs[i]), list(1, intern_kw(rs[i])), NIL), rslots);
    make_class(intern("RESTART"), list(1, C_STANDARD_OBJECT), CK_STANDARD, rslots);

    // generic functions the system uses
    GF_PRINT_OBJECT = ensure_generic(intern("PRINT-OBJECT"), list(2, intern("OBJECT"), intern("STREAM")));
    add_method(GF_PRINT_OBJECT, NIL, list(2, C_T, C_T), make_builtin("%DEFAULT-PRINT-OBJECT", default_print_object, 2, 2));
    GF_INIT_INSTANCE = ensure_generic(intern("INITIALIZE-INSTANCE"), list(3, intern("INSTANCE"), K_REST, intern("INITARGS")));
    add_method(GF_INIT_INSTANCE, NIL, list(1, C_T), SYM(intern("%DEFAULT-INITIALIZE"))->fn);
    add_root(&GF_PRINT_OBJECT, 1);
    add_root(&GF_INIT_INSTANCE, 1);
}

static Obj unbound_o;

static void init(void) {
    UNBOUND = &unbound_o;
    unbound_o.type = T_SYMBOL; // never printed; just a unique object
    nil_sym.name = NULL;
    // NIL first: intern() special-cases it
    nil_sym.value = NIL;
    nil_sym.fn = UNBOUND;
    nil_sym.plist = NIL;
    nil_sym.setf = NIL;
    nil_sym.cls = NIL;
    nil_sym.type = NIL;
    nil_sym.flags = SYM_CONSTANT | SYM_SPECIAL;
    nil_sym.interned = 1;
    nil_sym.name = mkstr("NIL");
    static V nil_name_root;
    nil_name_root = nil_sym.name;
    add_root(&nil_name_root, 1);
    unbound_o.u.sym = &nil_sym;

    T = intern("T");
    SYM(T)->value = T;
    SYM(T)->flags |= SYM_CONSTANT | SYM_SPECIAL;
    QUOTE = intern("QUOTE"); FUNCTION = intern("FUNCTION"); LAMBDA = intern("LAMBDA");
    QUASIQUOTE = intern("QUASIQUOTE"); UNQUOTE = intern("UNQUOTE"); UNQUOTE_SPLICING = intern("UNQUOTE-SPLICING");
    K_OPTIONAL = intern("&OPTIONAL"); K_REST = intern("&REST"); K_BODY = intern("&BODY"); K_KEY = intern("&KEY");
    K_AUX = intern("&AUX"); K_ALLOW = intern("&ALLOW-OTHER-KEYS"); K_WHOLE = intern("&WHOLE");
    K_ENVIRONMENT = intern("&ENVIRONMENT"); KW_ALLOW = intern_kw("ALLOW-OTHER-KEYS");
    DECLARE = intern("DECLARE"); SPECIAL = intern("SPECIAL"); SETF = intern("SETF"); BLOCK = intern("BLOCK");
    PROGN = intern("PROGN"); LET = intern("LET"); OTHERWISE = intern("OTHERWISE");
    KW_TEST = intern_kw("TEST"); KW_TEST_NOT = intern_kw("TEST-NOT"); KW_KEY = intern_kw("KEY");
    KW_FROM_END = intern_kw("FROM-END"); KW_START = intern_kw("START"); KW_END = intern_kw("END");
    KW_COUNT = intern_kw("COUNT"); KW_INITIAL_VALUE = intern_kw("INITIAL-VALUE");
    KW_START1 = intern_kw("START1"); KW_END1 = intern_kw("END1"); KW_START2 = intern_kw("START2"); KW_END2 = intern_kw("END2");
    KW_AROUND = intern_kw("AROUND"); KW_BEFORE = intern_kw("BEFORE"); KW_AFTER = intern_kw("AFTER");
    S_LIST = intern("LIST"); S_APPEND = intern("APPEND"); S_CONS_SYM = intern("CONS"); S_LIST_STAR = intern("LIST*");
    S_VECTOR_FROM = intern("VECTOR"); S_CALL_SETF = intern("%CALL-SETF");
    handler_list = NIL;
    restart_list = NIL;
    pending_go = pending_cond = pending_args = NIL;
    sort_pred = sort_key = NIL;
    for (int i = 0; i < MV_MAX; i++) mv[i] = NIL;
    add_root(&sort_pred, 1);
    add_root(&sort_key, 1);
    block_mark_o.type = tagbody_mark_o.type = symmac_mark_o.type = special_mark_o.type = T_TAG;
    close_paren_o.type = dot_o.type = eof_o.type = T_TAG;

    S_STDOUT = make_stream(ST_CONSOLE_OUT, 2);
    S_STDOUT->u.stream->fd = 1;
    S_STDERR = make_stream(ST_CONSOLE_OUT, 2);
    S_STDERR->u.stream->fd = 2;
    S_STDIN = make_stream(ST_CONSOLE_IN, 1);
    V term = make_stream(ST_BROADCAST, 3);
    add_root(&S_STDOUT, 1);
    add_root(&S_STDERR, 1);
    add_root(&S_STDIN, 1);
    V_STANDARD_OUTPUT = defvar("*STANDARD-OUTPUT*", S_STDOUT);
    V_STANDARD_INPUT = defvar("*STANDARD-INPUT*", S_STDIN);
    V_ERROR_OUTPUT = defvar("*ERROR-OUTPUT*", S_STDERR);
    V_TERMINAL_IO = defvar("*TERMINAL-IO*", term);
    V_TRACE_OUTPUT = defvar("*TRACE-OUTPUT*", S_STDOUT);
    defvar("*QUERY-IO*", term);
    defvar("*DEBUG-IO*", term);
    V_PRINT_ESCAPE = defvar("*PRINT-ESCAPE*", T);
    V_PRINT_READABLY = defvar("*PRINT-READABLY*", NIL);
    V_PRINT_BASE = defvar("*PRINT-BASE*", MKFIX(10));
    V_PRINT_CIRCLE = defvar("*PRINT-CIRCLE*", NIL);
    V_PRINT_PRETTY = defvar("*PRINT-PRETTY*", NIL);
    V_PRINT_LENGTH = defvar("*PRINT-LENGTH*", NIL);
    V_PRINT_LEVEL = defvar("*PRINT-LEVEL*", NIL);
    defvar("*PRINT-RADIX*", NIL);
    defvar("*PRINT-CASE*", intern_kw("UPCASE"));
    defvar("*PRINT-GENSYM*", T);
    defvar("*PRINT-ARRAY*", T);
    defvar("*PRINT-RIGHT-MARGIN*", NIL);
    defvar("*READ-BASE*", MKFIX(10));
    defvar("*READ-DEFAULT-FLOAT-FORMAT*", intern("DOUBLE-FLOAT"));
    defvar("*READ-SUPPRESS*", NIL);
    V_READ_EVAL = defvar("*READ-EVAL*", T);
    V_PACKAGE = defvar("*PACKAGE*", mkstr("COMMON-LISP-USER"));
    V_FEATURES = defvar("*FEATURES*", list(6, intern_kw("COMMON-LISP"), intern_kw("ANSI-CL"), intern_kw("EXS"),
                                           intern_kw("EXS-LISP"), intern_kw("X86-64"), intern_kw("64-BIT")));
    V_LOAD_PATHNAME = defvar("*LOAD-PATHNAME*", NIL);
    defvar("*LOAD-TRUENAME*", NIL);
    V_LOAD_VERBOSE = defvar("*LOAD-VERBOSE*", NIL);
    defvar("*COMPILE-FILE-PATHNAME*", NIL);
    defvar("*MODULES*", NIL);
    defvar("*GENSYM-COUNTER*", MKFIX(1));
    defvar("*RANDOM-STATE*", T);
    defvar("*BREAK-ON-SIGNALS*", NIL);
    defvar("*DEBUGGER-HOOK*", NIL);
    defvar("*MACROEXPAND-HOOK*", intern("FUNCALL"));
    DYN_NEXT = defvar("*%NEXT-METHODS*", NIL);
    defconst("MOST-POSITIVE-FIXNUM", MKFIX(FIX_MAX));
    defconst("MOST-NEGATIVE-FIXNUM", MKFIX(FIX_MIN));
    defconst("PI", make_float(M_PI));
    defconst("INTERNAL-TIME-UNITS-PER-SECOND", MKFIX(1000000));
    defconst("CALL-ARGUMENTS-LIMIT", MKFIX(1 << 20));
    defconst("LAMBDA-PARAMETERS-LIMIT", MKFIX(1 << 20));
    defconst("MULTIPLE-VALUES-LIMIT", MKFIX(MV_MAX));
    defconst("ARRAY-DIMENSION-LIMIT", MKFIX(FIX_MAX));
    defconst("ARRAY-TOTAL-SIZE-LIMIT", MKFIX(FIX_MAX));
    defconst("CHAR-CODE-LIMIT", MKFIX(0x110000));
    defconst("MOST-POSITIVE-DOUBLE-FLOAT", make_float(1.7976931348623157e308));
    defconst("MOST-NEGATIVE-DOUBLE-FLOAT", make_float(-1.7976931348623157e308));
    defconst("MOST-POSITIVE-SINGLE-FLOAT", make_float(1.7976931348623157e308));
    defconst("MOST-NEGATIVE-SINGLE-FLOAT", make_float(-1.7976931348623157e308));
    defconst("DOUBLE-FLOAT-EPSILON", make_float(1.1102230246251568e-16));
    defconst("SINGLE-FLOAT-EPSILON", make_float(1.1102230246251568e-16));
    defconst("LEAST-POSITIVE-DOUBLE-FLOAT", make_float(4.9406564584124654e-324));
    defconst("BOOLE-AND", MKFIX(1));
    init_special_forms();
    init_builtins();
    init_classes();
}

// ---------- the REPL and main ----------
static int g_argc;
static char **g_argv;
static int exit_code;

static V eval_string(const char *src) {
    V s = make_string_input(mkstr(src), 0, strlen(src));
    return load_stream(s);
}

static void print_values(V r) {
    V out = S_STDOUT;
    int n = mv_n;
    V vals[MV_MAX];
    if (n == 1) vals[0] = r;
    else memcpy(vals, mv, sizeof vals);
    s_fresh_line(out);
    for (int i = 0; i < n; i++) {
        prin(vals[i], out, true);
        s_putc(out, '\n');
    }
    V star = intern("*"), s2 = intern("**"), s3 = intern("***");
    SYM(s3)->value = SYM(s2)->value;
    SYM(s2)->value = SYM(star)->value;
    SYM(star)->value = n ? vals[0] : NIL;
    V slash = intern("/");
    SYM(intern("///"))->value = SYM(intern("//"))->value;
    SYM(intern("//"))->value = SYM(slash)->value;
    SYM(slash)->value = list_from(n, vals, NIL);
}

static void repl(void) {
    bool tty = isatty(0);
    for (const char *v[] = {"*", "**", "***", "/", "//", "///", "+", "++", "+++", "-"}, **p = v; p < v + 10; p++) defvar(*p, NIL);
    if (tty) {
        printf("exs Common Lisp %s. Type (exit) or press Ctrl+D to leave.\n", LISP_VERSION);
    }
    Frame top;
    for (;;) {
        push_frame(&top, FR_TOP);
        toplevel_frame = &top;
        if (setjmp(top.jb)) {
            land(&top);
            continue;
        }
        if (tty) {
            s_fresh_line(S_STDOUT);
            fputs("* ", stdout);
            S_STDOUT->u.stream->col = 2;
            fflush(stdout);
        }
        V x = lisp_read(S_STDIN);
        if (x == EOF_MARK) {
            pop_frame(&top);
            if (tty) putchar('\n');
            break;
        }
        // skip the rest of the line after a complete form
        SYM(intern("+++"))->value = SYM(intern("++"))->value;
        SYM(intern("++"))->value = SYM(intern("+"))->value;
        SYM(intern("+"))->value = x;
        V r = eval(x, NIL, NIL);
        print_values(r);
        S_STDOUT->u.stream->col = 0;
        pop_frame(&top);
    }
}

static void usage(void) {
    puts("usage: lisp [options] [FILE [ARGS...]]\n"
         "  (no arguments)     start the interactive REPL\n"
         "  FILE [ARGS...]     run FILE as a script; ARGS are in *POSIX-ARGV*\n"
         "  -e, --eval FORM    evaluate FORM (can be repeated)\n"
         "  -l, --load FILE    load FILE (can be repeated)\n"
         "  -i, --interactive  start the REPL after -e/-l/FILE\n"
         "  -q, --quiet        no banner\n"
         "  -v, --version      print the version\n"
         "  -h, --help         show this help");
}

static void lisp_main(void) {
    init();
    // the prelude: macros and functions written in Lisp
    {
        Frame top;
        push_frame(&top, FR_TOP);
        toplevel_frame = NULL;
        script_mode = true;
        eval_string(lisp_prelude);
        pop_frame(&top);
        script_mode = false;
    }
    V argvl = NIL;
    for (int i = g_argc - 1; i >= 0; i--) argvl = cons(mkstr(g_argv[i]), argvl);
    defvar("*POSIX-ARGV*", argvl);
    defvar("*COMMAND-LINE-ARGUMENTS*", argvl);
    bool interactive = g_argc < 2, did = false;
    for (int i = 1; i < g_argc; i++) {
        const char *arg = g_argv[i];
        if (!strcmp(arg, "-h") || !strcmp(arg, "--help")) { usage(); return; }
        if (!strcmp(arg, "-v") || !strcmp(arg, "--version")) { printf("exs Common Lisp %s\n", LISP_VERSION); return; }
        if (!strcmp(arg, "-i") || !strcmp(arg, "--interactive")) { interactive = true; continue; }
        if (!strcmp(arg, "-q") || !strcmp(arg, "--quiet") || !strcmp(arg, "--noinform") || !strcmp(arg, "--non-interactive")) continue;
        if ((!strcmp(arg, "-e") || !strcmp(arg, "--eval")) && i + 1 < g_argc) {
            script_mode = !interactive;
            Frame top;
            push_frame(&top, FR_TOP);
            toplevel_frame = NULL;
            eval_string(g_argv[++i]);
            pop_frame(&top);
            did = true;
            continue;
        }
        if ((!strcmp(arg, "-l") || !strcmp(arg, "--load")) && i + 1 < g_argc) {
            script_mode = true;
            load_file(mkstr(g_argv[++i]), true);
            interactive = interactive || !did;
            did = true;
            continue;
        }
        if (!strcmp(arg, "--script") && i + 1 < g_argc) arg = g_argv[++i];
        // a script: the rest are its arguments
        V rest = NIL;
        for (int k = g_argc - 1; k > i; k--) rest = cons(mkstr(g_argv[k]), rest);
        SYM(intern("*POSIX-ARGV*"))->value = cons(mkstr(arg), rest);
        script_mode = true;
        if (!strcmp(arg, "-")) {
            load_stream(S_STDIN);
        } else load_file(mkstr(arg), true);
        did = true;
        interactive = false;
        break;
    }
    fflush(stdout);
    if (interactive) {
        script_mode = false;
        repl();
    }
    fflush(stdout);
}

// Runs lisp_main on a large stack of its own: the process stack is small
// and deep recursion in Lisp code needs room.
#define LISP_STACK (16u << 20)
static void *new_stack;

static void __attribute__((noinline)) on_new_stack(void) {
    volatile char here;
    stack_bottom = (void *)&here + 256;
    stack_limit = (char *)new_stack + 512 * 1024;
    lisp_main();
    fflush(stdout);
    fflush(stderr);
    exit(exit_code);
}

int main(int argc, char **argv) {
    g_argc = argc;
    g_argv = argv;
    clock_gettime(CLOCK_MONOTONIC, &start_time);
    rng_state ^= (uint64_t)time(NULL) * 0x9E3779B97F4A7C15ull;
    if (getenv("LISP_GC_TORTURE")) gc_torture = atoi(getenv("LISP_GC_TORTURE"));
    new_stack = malloc(LISP_STACK);
    if (!new_stack) {
        fputs("lisp: out of memory\n", stderr);
        return 70;
    }
    char *top = (char *)new_stack + LISP_STACK - 64;
    top = (char *)((uintptr_t)top & ~(uintptr_t)15);
    __asm__ volatile("mov %%rsp, %%rbx\n\t"
                     "mov %0, %%rsp\n\t"
                     "call *%1\n\t"
                     "mov %%rbx, %%rsp"
                     :
                     : "r"(top), "r"(on_new_stack)
                     : "rbx", "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "memory", "cc");
    return 0;
}
