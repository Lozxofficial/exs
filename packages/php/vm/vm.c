// The virtual machine: runs compiled functions.
#include "php.h"
#include "ops.h"

VM *g_vm;

#define STACK_VALUES (512 * 1024)

static int run(VM *vm, Frame *fr);
static bool invoke(VM *vm, Func *f, Value this_v, Class *called, Value *args, int argc, Arr *named, Obj *closure,
                   Value *ret);

// --- output -------------------------------------------------------------------------------------

static char outbuf[16384];
static size_t outlen;

void out_flush(VM *vm) {
    if (outlen) {
        fwrite(outbuf, 1, outlen, stdout);
        outlen = 0;
    }
    fflush(stdout);
}

void out_write(VM *vm, const char *s, size_t n) {
    if (vm->nob) {
        OutBuf *b = &vm->ob[vm->nob - 1];
        if (b->len + n + 1 > b->cap) {
            b->cap = (b->len + n + 1) * 2;
            b->s = xrealloc(b->s, b->cap);
        }
        memcpy(b->s + b->len, s, n);
        b->len += n;
        return;
    }
    if (outlen + n > sizeof(outbuf)) {
        fwrite(outbuf, 1, outlen, stdout);
        outlen = 0;
        if (n > sizeof(outbuf)) {
            fwrite(s, 1, n, stdout);
            return;
        }
    }
    memcpy(outbuf + outlen, s, n);
    outlen += n;
}

void out_str(VM *vm, Str *s) { out_write(vm, s->data, s->len); }
void out_cs(VM *vm, const char *s) { out_write(vm, s, strlen(s)); }

void out_printf(VM *vm, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof(tmp)) n = sizeof(tmp) - 1;
    out_write(vm, tmp, n);
}

// --- errors -------------------------------------------------------------------------------------

int cur_line(VM *vm) {
    Frame *f = vm->frame;
    while (f && f->fn->native) f = f->prev;
    if (!f || !f->fn->lines || f->pc < 0 || f->pc >= f->fn->ncode) return 0;
    return f->fn->lines[f->pc];
}

static const char *cur_file(VM *vm) {
    Frame *f = vm->frame;
    while (f && (f->fn->native || !f->fn->file)) f = f->prev;
    return f ? f->fn->file : vm->script;
}

static void diag(VM *vm, const char *kind, const char *fmt, va_list ap) {
    if (vm->silence) return;
    char msg[1024];
    vsnprintf(msg, sizeof(msg), fmt, ap);
    out_printf(vm, "\n%s: %s in %s on line %d\n", kind, msg, cur_file(vm), cur_line(vm));
}

void php_warning(VM *vm, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag(vm, "Warning", fmt, ap);
    va_end(ap);
}

void php_notice(VM *vm, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag(vm, "Notice", fmt, ap);
    va_end(ap);
}

void php_deprecated(VM *vm, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    diag(vm, "Deprecated", fmt, ap);
    va_end(ap);
}

void php_fatal(VM *vm, const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    out_printf(vm, "\nFatal error: %s in %s on line %d\n", msg, cur_file(vm), cur_line(vm));
    out_flush(vm);
    exit(255);
}

Value make_exception(VM *vm, const char *cls, Str *msg) {
    Class *c = class_findc(vm, cls);
    if (!c) php_fatal(vm, "%s: %s", cls, msg->data);
    Obj *o = obj_new(vm, c);
    if (o->props->rc > 1) {
        Arr *n = arr_dup(o->props);
        o->props->rc--;
        o->props = n;
    }
    arr_set_cs(o->props, "message", v_str(msg));
    return v_obj(o);
}

void throw_error(VM *vm, const char *cls, const char *fmt, ...) {
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (vm->exception.t != T_UNDEF) return; // keep the first
    vm->exception = make_exception(vm, cls, str_c(msg));
}

void vm_throw(VM *vm, Value exc) {
    if (vm->exception.t != T_UNDEF) decref(vm->exception);
    vm->exception = exc;
}

// --- classes and objects ------------------------------------------------------------------------

static Str *lower_base(const char *s) {
    if (s[0] == '\\') s++;
    const char *sl = strrchr(s, '\\');
    if (sl) s = sl + 1;
    Str *l = str_c(s);
    for (size_t i = 0; i < l->len; i++) l->data[i] = (char)tolower((uint8_t)l->data[i]);
    return l;
}

Class *class_find(VM *vm, Str *name, bool autoload) {
    Str *l = lower_base(name->data);
    Value *v = arr_get_str(vm->classes, l);
    if (!v && autoload) {
        Value *al = arr_get_cs(vm->shutdown, "\x01autoload");
        if (al && al->t == T_ARR) {
            ARR_FOREACH(al->a, i, bk) {
                const char *s = name->data;
                if (s[0] == '\\') s++;
                Value arg = v_str(str_c(s));
                Value r;
                bool ok = vm_call(vm, bk->v, 1, &arg, &r);
                decref(arg);
                if (!ok) break;
                decref(r);
                v = arr_get_str(vm->classes, l);
                if (v) break;
            }
        }
    }
    decref(v_str(l));
    return v ? v->p : NULL;
}

Class *class_findc(VM *vm, const char *name) {
    Str *s = str_c(name);
    Class *c = class_find(vm, s, false);
    decref(v_str(s));
    return c;
}

bool class_is(Class *c, Class *of) {
    if (!of) return false;
    for (Class *k = c; k; k = k->parent) {
        if (k == of) return true;
        for (int i = 0; i < k->nifaces; i++)
            if (k->ifaces[i] == of) return true;
    }
    return false;
}

bool instance_of(Value v, Class *c) {
    v = deref(v);
    return v.t == T_OBJ && c && class_is(v.o->cls, c);
}

Func *class_method(Class *c, Str *lname) {
    Value *v = arr_get_str(c->methods, lname);
    return v ? v->p : NULL;
}

Func *class_methodc(Class *c, const char *lname) {
    Value *v = arr_get_cs(c->methods, lname);
    return v ? v->p : NULL;
}

static void add_iface(Class *c, Class *i) {
    for (int j = 0; j < c->nifaces; j++)
        if (c->ifaces[j] == i) return;
    c->ifaces = xrealloc(c->ifaces, sizeof(Class *) * (c->nifaces + 1));
    c->ifaces[c->nifaces++] = i;
    for (int j = 0; j < i->nifaces; j++) add_iface(c, i->ifaces[j]);
}

static Func *func_clone_for(Func *f, Class *scope) {
    Func *n = xmalloc(sizeof(Func));
    *n = *f;
    n->scope = scope;
    n->statics = xcalloc(f->nstatics + 1, sizeof(Ref *));
    n->cache = xcalloc(f->ncache + 1, sizeof(void *));
    return n;
}

static bool class_link(VM *vm, Class *c) {
    if (c->linked) return true;
    c->linked = true;
    if (c->parent_name) {
        Class *p = class_find(vm, c->parent_name, true);
        if (!p) {
            throw_error(vm, "Error", "Class \"%s\" not found", c->parent_name->data);
            return false;
        }
        if (!class_init(vm, p)) return false;
        c->parent = p;
        for (int i = 0; i < p->nifaces; i++) add_iface(c, p->ifaces[i]);
        ARR_FOREACH(p->consts, i, bk) if (!arr_get_str(c->consts, bk->key)) arr_set_str(c->consts, bk->key, copy_val(bk->v));
        ARR_FOREACH(p->methods, i, bk) if (!arr_get_str(c->methods, bk->key)) arr_set_str(c->methods, bk->key, bk->v);
        c->is_throwable = p->is_throwable;
        c->free_native = p->free_native;
    }
    for (int i = 0; i < c->niface_names; i++) {
        Class *ic = class_find(vm, c->iface_names[i], true);
        if (!ic) {
            throw_error(vm, "Error", "Interface \"%s\" not found", c->iface_names[i]->data);
            return false;
        }
        if (!class_init(vm, ic)) return false;
        add_iface(c, ic);
        ARR_FOREACH(ic->consts, j, bk) if (!arr_get_str(c->consts, bk->key)) arr_set_str(c->consts, bk->key, copy_val(bk->v));
        if (c->flags & C_INTERFACE)
            ARR_FOREACH(ic->methods, j, bk) if (!arr_get_str(c->methods, bk->key)) arr_set_str(c->methods, bk->key, bk->v);
    }
    for (int i = 0; i < c->ntraits; i++) {
        Class *t = class_find(vm, c->trait_names[i], true);
        if (!t) {
            throw_error(vm, "Error", "Trait \"%s\" not found", c->trait_names[i]->data);
            return false;
        }
        if (!class_init(vm, t)) return false;
        ARR_FOREACH(t->methods, j, bk) {
            Value *own = arr_get_str(c->methods, bk->key);
            if (own && ((Func *)own->p)->scope == c) continue;
            arr_set_str(c->methods, bk->key, v_ptr(func_clone_for(bk->v.p, c)));
        }
        ARR_FOREACH(t->sprops, j, bk) if (!arr_get_str(c->sprops, bk->key)) {
            Ref *r = xmalloc(sizeof(Ref));
            r->rc = 1;
            r->v = copy_val(bk->v);
            arr_set_str(c->sprops, bk->key, (Value){.t = T_REF, .r = r});
        }
        ARR_FOREACH(t->consts, j, bk) if (!arr_get_str(c->consts, bk->key)) arr_set_str(c->consts, bk->key, copy_val(bk->v));
        c->props = xrealloc(c->props, sizeof(PropDecl) * (c->nprops + t->nprops + 1));
        for (int j = 0; j < t->nprops; j++) c->props[c->nprops++] = t->props[j];
    }
    if (c->flags & C_ENUM) {
        if (vm->unitenum) add_iface(c, vm->unitenum);
        if (c->backed && vm->backedenum) add_iface(c, vm->backedenum);
    }
    return true;
}

bool class_init(VM *vm, Class *c) {
    if (c->inited || c->initing) return true;
    c->initing = true;
    if (!class_link(vm, c)) {
        c->initing = false;
        return false;
    }
    if (c->init) {
        Value r;
        if (!invoke(vm, c->init, v_undef(), c, vm->sp, 0, NULL, NULL, &r)) {
            c->initing = false;
            return false;
        }
        decref(r);
    }
    // inherited properties come first, then the class's own (own defaults win)
    if (c->parent) {
        Arr *d = arr_dup(c->parent->defaults);
        ARR_FOREACH(c->defaults, i, bk) arr_set(d, v_str(bk->key), copy_val(bk->v));
        decref(v_arr(c->defaults));
        c->defaults = d;
        ARR_FOREACH(c->parent->sprops, i, bk) if (!arr_get_str(c->sprops, bk->key)) {
            incref(bk->v);
            arr_set_str(c->sprops, bk->key, bk->v);
        }
    }
    for (int i = 0; i < c->ntraits; i++) {
        Class *t = class_find(vm, c->trait_names[i], false);
        if (t) ARR_FOREACH(t->defaults, j, bk) if (!arr_get_str(c->defaults, bk->key)) arr_set_str(c->defaults, bk->key, copy_val(bk->v));
    }
    c->ctor = class_methodc(c, "__construct");
    c->tostring = class_methodc(c, "__tostring");
    c->get = class_methodc(c, "__get");
    c->set = class_methodc(c, "__set");
    c->call = class_methodc(c, "__call");
    c->callstatic = class_methodc(c, "__callstatic");
    c->invoke = class_methodc(c, "__invoke");
    c->destruct = class_methodc(c, "__destruct");
    c->isset_m = class_methodc(c, "__isset");
    c->unset_m = class_methodc(c, "__unset");
    c->inited = true;
    c->initing = false;
    return true;
}

// --- stack traces -------------------------------------------------------------------------------

static void trace_arg(Buf *b, Value v) {
    v = deref(v);
    switch (v.t) {
    case T_UNDEF:
    case T_NULL: buf_puts(b, "NULL"); break;
    case T_BOOL: buf_puts(b, v.b ? "true" : "false"); break;
    case T_INT: buf_printf(b, "%lld", (long long)v.i); break;
    case T_FLOAT: {
        size_t at = b->len;
        fmt_double(b, v.d, -1);
        if (!memchr(b->s + at, '.', b->len - at) && !memchr(b->s + at, 'E', b->len - at) && isfinite(v.d)) buf_puts(b, ".0");
        break;
    }
    case T_STR:
        buf_putc(b, '\'');
        buf_put(b, v.s->data, v.s->len > 15 ? 15 : v.s->len);
        buf_puts(b, v.s->len > 15 ? "...'" : "'");
        break;
    case T_ARR: buf_puts(b, "Array"); break;
    case T_OBJ: buf_printf(b, "Object(%s)", v.o->cls->name->data); break;
    case T_RES: buf_printf(b, "Resource id #%d", v.res->id); break;
    default: buf_puts(b, "NULL");
    }
}

// the call stack as getTraceAsString() shows it
static Str *build_trace(VM *vm) {
    Buf b = {0};
    int n = 0;
    for (Frame *f = vm->frame; f && f != vm->main_frame; f = f->prev) {
        Frame *caller = f->prev;
        while (caller && caller->fn->native && caller != vm->main_frame) {
            // called back from a built-in function
            break;
        }
        buf_printf(&b, "#%d ", n++);
        if (!caller || caller->fn->native) buf_puts(&b, "[internal function]: ");
        else {
            int line = caller->fn->lines && caller->pc >= 0 && caller->pc < caller->fn->ncode ? caller->fn->lines[caller->pc] : 0;
            buf_printf(&b, "%s(%d): ", caller->fn->file ? caller->fn->file : vm->script, line);
        }
        Func *fn = f->fn;
        if (!strcmp(fn->name->data, "{main}")) {
            buf_puts(&b, "include()\n");
            continue;
        }
        if ((fn->flags & F_CLOSURE) && fn->scope)
            buf_printf(&b, "%s%s{closure}", fn->scope->name->data, f->this_v.t == T_OBJ ? "->" : "::");
        else if (fn->flags & F_CLOSURE) buf_puts(&b, "{closure}");
        else if (fn->scope) buf_printf(&b, "%s%s%s", fn->scope->name->data, (fn->flags & F_STATIC) ? "::" : "->", fn->name->data);
        else buf_puts(&b, fn->name->data);
        buf_putc(&b, '(');
        int shown = 0;
        if (fn->native) {
            for (int i = 0; i < f->argc; i++, shown++) {
                if (shown) buf_puts(&b, ", ");
                trace_arg(&b, f->locals[i]);
            }
        } else {
            int np = fn->nparams - ((fn->flags & F_VARIADIC) ? 1 : 0);
            for (int i = 0; i < f->argc && i < np; i++, shown++) {
                if (shown) buf_puts(&b, ", ");
                trace_arg(&b, f->locals[i]);
            }
            for (int i = 0; i < f->nextra; i++, shown++) {
                if (shown) buf_puts(&b, ", ");
                trace_arg(&b, f->extra[i]);
            }
            if ((fn->flags & F_VARIADIC) && f->locals[fn->nparams - 1].t == T_ARR) {
                Arr *rest = f->locals[fn->nparams - 1].a;
                ARR_FOREACH(rest, i, bk) {
                    if (shown++) buf_puts(&b, ", ");
                    trace_arg(&b, bk->v);
                }
            }
        }
        buf_puts(&b, ")\n");
    }
    buf_printf(&b, "#%d {main}", n);
    return buf_str(&b);
}

void throwable_free(Obj *o) {
    if (o->native) decref(v_str((Str *)o->native));
    o->native = NULL;
}

Str *throwable_trace(Obj *o) {
    if (o->native) {
        ((Str *)o->native)->rc++;
        return o->native;
    }
    return str_c("#0 {main}");
}


static uint32_t obj_id_new(VM *vm) {
    if (vm->nfree_ids) return vm->free_ids[--vm->nfree_ids];
    return ++vm->next_obj_id;
}

Obj *obj_new(VM *vm, Class *c) {
    class_init(vm, c);
    Obj *o = xcalloc(1, sizeof(Obj));
    o->rc = 1;
    o->id = obj_id_new(vm);
    o->cls = c;
    o->props = c->defaults;
    c->defaults->rc++;
    o->bound_this = v_undef();
    if (c->is_throwable) {
        Arr *n = arr_dup(o->props);
        o->props->rc--;
        o->props = n;
        arr_set_cs(n, "file", v_str(str_c(cur_file(vm))));
        arr_set_cs(n, "line", v_int(cur_line(vm)));
        if (!o->native) o->native = build_trace(vm);
    }
    return o;
}

static Arr *obj_props_w(Obj *o) {
    if (o->props->rc > 1) {
        Arr *n = arr_dup(o->props);
        o->props->rc--;
        o->props = n;
    }
    return o->props;
}

Value *obj_prop(Obj *o, Str *name) { return arr_get_str(o->props, name); }

Ref *class_sprop(VM *vm, Class *c, Str *name) {
    if (!class_init(vm, c)) return NULL;
    Value *v = arr_get_str(c->sprops, name);
    return v ? v->r : NULL;
}

static void obj_free(Obj *o) {
    VM *vm = g_vm;
    if (o->cls->destruct && !o->destructed && vm->exception.t == T_UNDEF) {
        o->destructed = true;
        o->rc = 1;
        Value r;
        if (vm_call_func(vm, o->cls->destruct, v_obj(o), o->cls, 0, NULL, &r, NULL)) decref(r);
        if (--o->rc > 0) return; // resurrected
    }
    if (o->cls->free_native) o->cls->free_native(o);
    decref(v_arr(o->props));
    if (o->fn) {
        decref(o->bound_this);
        for (int i = 0; i < o->fn->nuses; i++) decref(o->uses[i]);
        free(o->uses);
    }
    if (vm->nfree_ids == vm->capfree_ids) {
        vm->capfree_ids = vm->capfree_ids ? vm->capfree_ids * 2 : 64;
        vm->free_ids = xrealloc(vm->free_ids, sizeof(uint32_t) * vm->capfree_ids);
    }
    vm->free_ids[vm->nfree_ids++] = o->id;
    free(o);
}

void val_free(Value v) {
    switch (v.t) {
    case T_ARR: {
        Arr *a = v.a;
        if (--a->rc > 0) return;
        for (uint32_t i = 0; i < a->used; i++) {
            Bucket *bk = &a->b[i];
            if (bk->v.t == T_UNDEF) continue;
            if (bk->key) decref(v_str(bk->key));
            decref(bk->v);
        }
        free(a->b);
        free(a->hash);
        free(a);
        return;
    }
    case T_OBJ:
        if (--v.o->rc > 0) return;
        obj_free(v.o);
        return;
    case T_REF:
        if (--v.r->rc > 0) return;
        decref(v.r->v);
        free(v.r);
        return;
    case T_RES:
        if (--v.res->rc > 0) return;
        if (v.res->f && !v.res->closed && v.res->f != stdin && v.res->f != stdout && v.res->f != stderr)
            fclose(v.res->f);
        free(v.res);
        return;
    case T_ITER: {
        Iter *it = v.it;
        decref(it->subject);
        if (it->ref) decref((Value){.t = T_REF, .r = it->ref});
        free(it);
        return;
    }
    default: return;
    }
}

// --- the stack ----------------------------------------------------------------------------------

#define PUSH(x) (*vm->sp++ = (x))
#define POP() (*--vm->sp)
#define TOP() (vm->sp[-1])

static void assign_slot(Value *slot, Value v) { // takes v (dereferenced)
    if (slot->t == T_REF) slot = &slot->r->v;
    Value old = *slot;
    *slot = v;
    decref(old);
}

static Value *slot_target(Value *slot) { return slot->t == T_REF ? &slot->r->v : slot; }

// makes *slot a reference and returns it (a new reference)
static Value make_ref(Value *slot) {
    if (slot->t != T_REF) {
        Ref *r = xmalloc(sizeof(Ref));
        r->rc = 1;
        r->v = slot->t == T_UNDEF ? v_null() : *slot;
        slot->t = T_REF;
        slot->r = r;
    }
    slot->r->rc++;
    return *slot;
}

// --- conversions that may call PHP code ---------------------------------------------------------

bool val_to_str_obj(VM *vm, Value v, Str **out) {
    v = deref(v);
    if (v.t == T_OBJ) {
        if (v.o->cls->tostring) {
            Value r;
            if (!vm_call_func(vm, v.o->cls->tostring, v, v.o->cls, 0, NULL, &r, NULL)) return false;
            *out = to_str(r);
            decref(r);
            return true;
        }
        throw_error(vm, "Error", "Object of class %s could not be converted to string", v.o->cls->name->data);
        return false;
    }
    if (v.t == T_ARR) php_warning(vm, "Array to string conversion");
    *out = to_str(v);
    return true;
}

Str *vm_to_str(VM *vm, Value v) {
    Str *s;
    if (!val_to_str_obj(vm, v, &s)) return str_c("");
    return s;
}

// --- arithmetic ---------------------------------------------------------------------------------

static bool num_operand(VM *vm, Value v, Value *out, const char *op, Value other, bool left) {
    v = deref(v);
    if (v.t == T_ARR || v.t == T_OBJ) {
        Value a = left ? v : deref(other), b = left ? deref(other) : v;
        throw_error(vm, "TypeError", "Unsupported operand types: %s %s %s", type_name(a), op, type_name(b));
        return false;
    }
    if (v.t == T_STR) {
        int64_t i;
        double d;
        int r = numeric_str(v.s->data, v.s->len, &i, &d, false);
        if (!r) {
            r = numeric_str(v.s->data, v.s->len, &i, &d, true);
            if (!r) {
                throw_error(vm, "TypeError", "Unsupported operand types: string %s %s", op, type_name(deref(other)));
                decref(vm->exception);
                vm->exception = v_undef();
                php_warning(vm, "A non-numeric value encountered");
                *out = v_int(0);
                return true;
            }
            php_warning(vm, "A non-numeric value encountered");
        }
        *out = r == 1 ? v_int(i) : v_float(d);
        return true;
    }
    *out = to_number(v, NULL);
    return true;
}

static bool arith(VM *vm, int op, Value a, Value b, Value *res) {
    a = deref(a);
    b = deref(b);
    if (op == OP_ADD && a.t == T_ARR && b.t == T_ARR) {
        Arr *r = arr_dup(a.a);
        ARR_FOREACH(b.a, i, bk) {
            Value k = bk->key ? v_str(bk->key) : v_int(bk->ik);
            if (!arr_get(r, k)) arr_set(r, k, copy_val(bk->v));
        }
        *res = v_arr(r);
        return true;
    }
    static const char *names[] = {[OP_ADD] = "+", [OP_SUB] = "-", [OP_MUL] = "*", [OP_DIV] = "/", [OP_MOD] = "%",
                                  [OP_POW] = "**"};
    Value x, y;
    if (!num_operand(vm, a, &x, names[op], b, true)) return false;
    if (!num_operand(vm, b, &y, names[op], a, false)) return false;
    if (op == OP_MOD) {
        int64_t p = to_int(x), q = to_int(y);
        if (q == 0) {
            throw_error(vm, "DivisionByZeroError", "Modulo by zero");
            return false;
        }
        *res = v_int(q == -1 ? 0 : p % q);
        return true;
    }
    if (x.t == T_INT && y.t == T_INT) {
        int64_t r;
        switch (op) {
        case OP_ADD:
            if (!__builtin_add_overflow(x.i, y.i, &r)) { *res = v_int(r); return true; }
            break;
        case OP_SUB:
            if (!__builtin_sub_overflow(x.i, y.i, &r)) { *res = v_int(r); return true; }
            break;
        case OP_MUL:
            if (!__builtin_mul_overflow(x.i, y.i, &r)) { *res = v_int(r); return true; }
            break;
        case OP_DIV:
            if (y.i == 0) {
                throw_error(vm, "DivisionByZeroError", "Division by zero");
                return false;
            }
            if (!(x.i == INT64_MIN && y.i == -1) && x.i % y.i == 0) { *res = v_int(x.i / y.i); return true; }
            break;
        case OP_POW:
            if (y.i >= 0) {
                int64_t base = x.i, e = y.i, acc = 1;
                bool over = false;
                while (e > 0) {
                    if ((e & 1) && __builtin_mul_overflow(acc, base, &acc)) { over = true; break; }
                    e >>= 1;
                    if (e && __builtin_mul_overflow(base, base, &base)) { over = true; break; }
                }
                if (!over) { *res = v_int(acc); return true; }
            }
            break;
        }
    }
    double p = x.t == T_INT ? (double)x.i : x.d, q = y.t == T_INT ? (double)y.i : y.d;
    switch (op) {
    case OP_ADD: *res = v_float(p + q); break;
    case OP_SUB: *res = v_float(p - q); break;
    case OP_MUL: *res = v_float(p * q); break;
    case OP_DIV:
        if (q == 0) {
            throw_error(vm, "DivisionByZeroError", "Division by zero");
            return false;
        }
        *res = v_float(p / q);
        break;
    case OP_POW: *res = v_float(pow(p, q)); break;
    }
    return true;
}

static bool int_operand(VM *vm, Value v, int64_t *out, const char *op, Value other, bool left) {
    Value n;
    if (!num_operand(vm, v, &n, op, other, left)) return false;
    *out = n.t == T_INT ? n.i : to_int(n);
    return true;
}

static bool binop(VM *vm, int op, Value a, Value b, Value *res) {
    switch (op) {
    case OP_ADD:
    case OP_SUB:
    case OP_MUL:
    case OP_DIV:
    case OP_MOD:
    case OP_POW: return arith(vm, op, a, b, res);
    case OP_CONCAT: {
        Str *x, *y;
        if (!val_to_str_obj(vm, a, &x)) return false;
        if (!val_to_str_obj(vm, b, &y)) {
            decref(v_str(x));
            return false;
        }
        Str *r = str_alloc(x->len + y->len);
        memcpy(r->data, x->data, x->len);
        memcpy(r->data + x->len, y->data, y->len);
        decref(v_str(x));
        decref(v_str(y));
        *res = v_str(r);
        return true;
    }
    case OP_BAND:
    case OP_BOR:
    case OP_BXOR:
    case OP_SHL:
    case OP_SHR: {
        Value da = deref(a), db = deref(b);
        if (da.t == T_STR && db.t == T_STR && op != OP_SHL && op != OP_SHR) {
            size_t n = op == OP_BOR ? (da.s->len > db.s->len ? da.s->len : db.s->len)
                                    : (da.s->len < db.s->len ? da.s->len : db.s->len);
            Str *r = str_alloc(n);
            for (size_t i = 0; i < n; i++) {
                uint8_t x = i < da.s->len ? da.s->data[i] : 0, y = i < db.s->len ? db.s->data[i] : 0;
                r->data[i] = op == OP_BAND ? x & y : op == OP_BOR ? x | y : x ^ y;
            }
            *res = v_str(r);
            return true;
        }
        static const char *nm[] = {[OP_BAND] = "&", [OP_BOR] = "|", [OP_BXOR] = "^", [OP_SHL] = "<<", [OP_SHR] = ">>"};
        int64_t x, y;
        if (!int_operand(vm, a, &x, nm[op], b, true) || !int_operand(vm, b, &y, nm[op], a, false)) return false;
        switch (op) {
        case OP_BAND: *res = v_int(x & y); break;
        case OP_BOR: *res = v_int(x | y); break;
        case OP_BXOR: *res = v_int(x ^ y); break;
        default:
            if (y < 0) {
                throw_error(vm, "ArithmeticError", "Bit shift by negative number");
                return false;
            }
            if (op == OP_SHL) *res = v_int(y >= 64 ? 0 : (int64_t)((uint64_t)x << y));
            else *res = v_int(y >= 64 ? (x < 0 ? -1 : 0) : x >> y);
            break;
        }
        return true;
    }
    case OP_EQ: *res = v_bool(loose_eq(a, b)); return true;
    case OP_NE: *res = v_bool(!loose_eq(a, b)); return true;
    case OP_IDENT: *res = v_bool(strict_eq(a, b)); return true;
    case OP_NIDENT: *res = v_bool(!strict_eq(a, b)); return true;
    case OP_LT: *res = v_bool(compare(a, b) == -1); return true;
    case OP_LE: { int c = compare(a, b); *res = v_bool(c == -1 || c == 0); return true; }
    case OP_GT: *res = v_bool(compare(b, a) == -1); return true;
    case OP_GE: { int c = compare(b, a); *res = v_bool(c == -1 || c == 0); return true; }
    case OP_CMP: { int c = compare(a, b); *res = v_int(c > 1 ? 1 : c); return true; }
    }
    return false;
}

static Value str_increment(Str *s) {
    if (s->len == 0) return v_str(str_c("1"));
    int64_t i;
    double d;
    int r = numeric_str(s->data, s->len, &i, &d, false);
    if (r == 1) return i == INT64_MAX ? v_float((double)i + 1) : v_int(i + 1);
    if (r == 2) return v_float(d + 1);
    Str *n = str_new(s->data, s->len);
    long p = (long)n->len - 1;
    for (; p >= 0; p--) {
        char c = n->data[p];
        if (c == 'z') n->data[p] = 'a';
        else if (c == 'Z') n->data[p] = 'A';
        else if (c == '9') n->data[p] = '0';
        else if ((c >= 'a' && c < 'z') || (c >= 'A' && c < 'Z') || (c >= '0' && c < '9')) {
            n->data[p] = c + 1;
            return v_str(n);
        } else
            return v_str(n);
    }
    char first = s->data[0];
    char add = first >= 'a' && first <= 'z' ? 'a' : first >= 'A' && first <= 'Z' ? 'A' : '1';
    Str *m = str_alloc(n->len + 1);
    m->data[0] = add;
    memcpy(m->data + 1, n->data, n->len);
    free(n);
    return v_str(m);
}

static bool incdec(VM *vm, Value *slot, bool inc, Value *old_out) {
    Value *t = slot_target(slot);
    Value v = *t;
    if (old_out) *old_out = copy_val(v);
    Value nv;
    switch (v.t) {
    case T_UNDEF:
    case T_NULL: nv = inc ? v_int(1) : v_null(); break;
    case T_INT:
        if (inc) nv = v.i == INT64_MAX ? v_float((double)v.i + 1) : v_int(v.i + 1);
        else nv = v.i == INT64_MIN ? v_float((double)v.i - 1) : v_int(v.i - 1);
        break;
    case T_FLOAT: nv = v_float(v.d + (inc ? 1 : -1)); break;
    case T_BOOL: nv = v; break;
    case T_STR:
        if (inc) nv = str_increment(v.s);
        else {
            int64_t i;
            double d;
            int r = numeric_str(v.s->data, v.s->len, &i, &d, false);
            if (r == 1) nv = v_int(i - 1);
            else if (r == 2) nv = v_float(d - 1);
            else if (v.s->len == 0) nv = v_int(-1);
            else nv = (incref(v), v);
        }
        break;
    default:
        throw_error(vm, "TypeError", "Cannot %s %s", inc ? "increment" : "decrement", type_name(v));
        if (old_out) decref(*old_out);
        return false;
    }
    *t = nv;
    decref(v);
    return true;
}

// --- arrays, properties -------------------------------------------------------------------------

static void undefined_key(VM *vm, Value k) {
    Value n;
    if (!key_normalize(deref(k), &n)) return;
    if (n.t == T_INT) php_warning(vm, "Undefined array key %lld", (long long)n.i);
    else php_warning(vm, "Undefined array key \"%s\"", n.s->data);
}

// container[key] for reading; returns an owned value
static Value fetch_dim(VM *vm, Value base, Value key, bool quiet) {
    base = deref(base);
    key = deref(key);
    switch (base.t) {
    case T_ARR: {
        if (key.t == T_ARR || key.t == T_OBJ) {
            throw_error(vm, "TypeError", "Illegal offset type");
            return v_null();
        }
        Value *e = arr_get(base.a, key);
        if (!e) {
            if (!quiet) undefined_key(vm, key);
            return v_null();
        }
        return copy_val(*e);
    }
    case T_STR: {
        int64_t i;
        if (key.t == T_INT) i = key.i;
        else if (key.t == T_STR) {
            double d;
            if (numeric_str(key.s->data, key.s->len, &i, &d, false) != 1) {
                if (quiet) return v_null();
                throw_error(vm, "TypeError", "Cannot access offset of type %s on string", type_name(key));
                return v_null();
            }
        } else
            i = to_int(key);
        int64_t orig = i;
        if (i < 0) i += (int64_t)base.s->len;
        if (i < 0 || i >= (int64_t)base.s->len) {
            if (!quiet) php_warning(vm, "Uninitialized string offset %lld", (long long)orig);
            return quiet ? v_null() : v_str(str_new("", 0));
        }
        return v_str(str_new(base.s->data + i, 1));
    }
    case T_OBJ:
        if (class_is(base.o->cls, vm->arrayaccess)) {
            Value r;
            if (quiet) {
                if (!vm_call_method(vm, base, "offsetexists", 1, &key, &r)) return v_null();
                bool ex = to_bool(r);
                decref(r);
                if (!ex) return v_null();
            }
            if (!vm_call_method(vm, base, "offsetget", 1, &key, &r)) return v_null();
            return r;
        }
        throw_error(vm, "Error", "Cannot use object of type %s as array", base.o->cls->name->data);
        return v_null();
    case T_UNDEF:
    case T_NULL:
        if (!quiet) php_warning(vm, "Trying to access array offset on null");
        return v_null();
    default:
        if (!quiet) php_warning(vm, "Trying to access array offset on %s", type_name(base));
        return v_null();
    }
}

static Value fetch_prop(VM *vm, Value obj, Str *name, bool quiet) {
    obj = deref(obj);
    if (obj.t != T_OBJ) {
        if (!quiet) php_warning(vm, "Attempt to read property \"%s\" on %s", name->data, type_name(obj));
        return v_null();
    }
    Value *p = arr_get_str(obj.o->props, name);
    if (p && p->t != T_UNDEF) return copy_val(*p);
    Class *c = obj.o->cls;
    if (c->get) {
        Value r, arg = v_str(name);
        if (quiet && c->isset_m) {
            if (!vm_call_func(vm, c->isset_m, obj, c, 1, &arg, &r, NULL)) return v_null();
            bool set = to_bool(r);
            decref(r);
            if (!set) return v_null();
        }
        if (!vm_call_func(vm, c->get, obj, c, 1, &arg, &r, NULL)) return v_null();
        return r;
    }
    if (!quiet) php_warning(vm, "Undefined property: %s::$%s", c->name->data, name->data);
    return v_null();
}

// pointer to container[key] for writing; NULL with vm->lvk set for special targets
static Value *lv_dim(VM *vm, Value *container, Value key, bool append) {
    Value *c = slot_target(container);
    if (c->t == T_UNDEF || c->t == T_NULL) {
        *c = v_arr(arr_new(4));
    } else if (c->t == T_BOOL && !c->b) {
        php_deprecated(vm, "Automatic conversion of false to array is deprecated");
        *c = v_arr(arr_new(4));
    }
    if (c->t == T_ARR) {
        Arr *a = arr_sep(c);
        if (append) {
            if (a->next_index == INT64_MAX && a->count) {
                throw_error(vm, "Error", "Cannot add element to the array as the next element is already occupied");
                return NULL;
            }
            return arr_lookup_or_add(a, v_int(a->next_index), NULL);
        }
        Value k;
        if (!key_normalize(key, &k)) {
            throw_error(vm, "TypeError", "Illegal offset type");
            return NULL;
        }
        return arr_lookup_or_add(a, k, NULL);
    }
    if (c->t == T_OBJ && class_is(c->o->cls, vm->arrayaccess)) {
        vm->lvk = 2;
        decref(vm->lv_base);
        decref(vm->lv_key);
        vm->lv_base = copy_val(*c);
        vm->lv_key = append ? v_null() : copy_val(key);
        return NULL;
    }
    if (c->t == T_STR && !append) {
        vm->lvk = 1;
        decref(vm->lv_base);
        vm->lv_base = v_ptr(c);
        decref(vm->lv_key);
        vm->lv_key = copy_val(key);
        return NULL;
    }
    if (c->t == T_STR) throw_error(vm, "Error", "[] operator not supported for strings");
    else if (c->t == T_OBJ) throw_error(vm, "Error", "Cannot use object of type %s as array", c->o->cls->name->data);
    else throw_error(vm, "Error", "Cannot use a scalar value as an array");
    return NULL;
}

static Value *lv_prop(VM *vm, Value *container, Str *name) {
    Value *c = slot_target(container);
    if (c->t != T_OBJ) {
        throw_error(vm, "Error", "Attempt to assign property \"%s\" on %s", name->data, type_name(*c));
        return NULL;
    }
    Obj *o = c->o;
    Value *p = arr_get_str(o->props, name);
    if (!p && o->cls->set) {
        vm->lvk = 3;
        decref(vm->lv_base);
        decref(vm->lv_key);
        vm->lv_base = copy_val(*c);
        name->rc++;
        vm->lv_key = v_str(name);
        return NULL;
    }
    if (o->cls->flags & C_ENUM) {
        throw_error(vm, "Error", "Cannot modify readonly property %s::$%s", o->cls->name->data, name->data);
        return NULL;
    }
    return arr_lookup_or_add(obj_props_w(o), v_str(name), NULL);
}

// reads the current value of a special lvalue (owned)
static Value lv_special_get(VM *vm) {
    switch (vm->lvk) {
    case 1: return fetch_dim(vm, *(Value *)vm->lv_base.p, vm->lv_key, false);
    case 2: return fetch_dim(vm, vm->lv_base, vm->lv_key, false);
    case 3: return fetch_prop(vm, vm->lv_base, vm->lv_key.s, false);
    }
    return v_null();
}

static void lv_special_clear(VM *vm) {
    vm->lvk = 0;
    if (vm->lv_base.t != T_PTR) decref(vm->lv_base);
    decref(vm->lv_key);
    vm->lv_base = vm->lv_key = v_undef();
}

// stores v (owned) into a special lvalue
static void lv_special_set(VM *vm, Value v) {
    int k = vm->lvk;
    vm->lvk = 0;
    switch (k) {
    case 1: {
        Value *sv = vm->lv_base.p;
        int64_t i = to_int(vm->lv_key);
        Str *s = sv->s;
        if (i < 0) i += (int64_t)s->len;
        if (i < 0) {
            php_warning(vm, "Illegal string offset %lld", (long long)to_int(vm->lv_key));
            decref(v);
            break;
        }
        Str *ch = to_str(v);
        size_t nl = (size_t)i + 1 > s->len ? (size_t)i + 1 : s->len;
        Str *n = str_alloc(nl);
        memcpy(n->data, s->data, s->len);
        for (size_t j = s->len; j < nl; j++) n->data[j] = ' ';
        n->data[i] = ch->len ? ch->data[0] : ' ';
        decref(v_str(ch));
        decref(*sv);
        *sv = v_str(n);
        decref(v);
        break;
    }
    case 2: {
        Value args[2] = {vm->lv_key, v}, r;
        if (vm_call_method(vm, vm->lv_base, "offsetset", 2, args, &r)) decref(r);
        decref(v);
        break;
    }
    case 3: {
        Value args[2] = {vm->lv_key, v}, r;
        Obj *o = vm->lv_base.o;
        if (vm_call_func(vm, o->cls->set, vm->lv_base, o->cls, 2, args, &r, NULL)) decref(r);
        decref(v);
        break;
    }
    }
    vm->lvk = k;
    lv_special_clear(vm);
}

static Class *resolve_class(VM *vm, Frame *fr, int cls, Value *dyn) {
    Class *c = NULL;
    switch (cls) {
    case CLS_SELF:
        c = fr->fn->scope;
        if (!c) throw_error(vm, "Error", "Cannot use \"self\" when no class scope is active");
        break;
    case CLS_PARENT:
        c = fr->fn->scope ? (class_init(vm, fr->fn->scope), fr->fn->scope->parent) : NULL;
        if (!c) throw_error(vm, "Error", "Cannot use \"parent\" when current class scope has no parent");
        break;
    case CLS_STATIC:
        c = fr->called ? fr->called : fr->fn->scope;
        if (!c) throw_error(vm, "Error", "Cannot use \"static\" when no class scope is active");
        break;
    case CLS_DYN: {
        Value v = deref(*dyn);
        if (v.t == T_OBJ) c = v.o->cls;
        else if (v.t == T_STR) {
            c = class_find(vm, v.s, true);
            if (!c) throw_error(vm, "Error", "Class \"%s\" not found", v.s->data);
        } else
            throw_error(vm, "Error", "Cannot use value of type %s as class name", type_name(v));
        break;
    }
    default: {
        Str *name = fr->fn->consts[cls].s;
        c = class_find(vm, name, true);
        if (!c) throw_error(vm, "Error", "Class \"%s\" not found", name->data);
    }
    }
    if (c && !class_init(vm, c)) return NULL;
    return c;
}

static Value class_const(VM *vm, Class *c, Str *name) {
    if (str_eqc(name, "class")) return v_str((c->name->rc++, c->name));
    Value *v = arr_get_str(c->consts, name);
    if (!v) {
        throw_error(vm, "Error", "Undefined constant %s::%s", c->name->data, name->data);
        return v_null();
    }
    return copy_val(*v);
}

// --- variables by name --------------------------------------------------------------------------

static Value *var_by_name(VM *vm, Frame *fr, Str *name, bool create) {
    for (int i = 0; i < fr->fn->nlocals; i++)
        if (str_eq(fr->fn->local_names[i], name)) return &fr->locals[i];
    if (fr == vm->main_frame) {
        Value *v = arr_get_str(vm->globals_extra, name);
        if (v || !create) return v;
        return arr_lookup_or_add(vm->globals_extra, v_str(name), NULL);
    }
    return NULL;
}

// --- calls --------------------------------------------------------------------------------------

Func *func_find(VM *vm, Str *name) {
    Str *l = lower_base(name->data);
    Value *v = arr_get_str(vm->functions, l);
    decref(v_str(l));
    return v ? v->p : NULL;
}

static Value gen_create(VM *vm, Func *f, Value this_v, Class *called, Obj *closure, Value *locals, int nlocals,
                        Value *extra, int nextra, int argc);

static void pop_to(VM *vm, Value *p) {
    while (vm->sp > p) decref(POP());
}

// Runs f with args (already on the VM stack at args, owned by it). Consumes
// the arguments; leaves vm->sp at args.
static bool invoke(VM *vm, Func *f, Value this_v, Class *called, Value *args, int argc, Arr *named, Obj *closure,
                   Value *ret) {
    *ret = v_null();
    if (vm->depth > 20000) {
        throw_error(vm, "Error", "Maximum function nesting level of '20000' reached, aborting!");
        pop_to(vm, args);
        return false;
    }
    if (f->native) {
        Frame fr = {0};
        fr.fn = f;
        fr.prev = vm->frame;
        fr.this_v = this_v;
        fr.called = called;
        fr.locals = args;
        fr.argc = argc;
        fr.pc = -1;
        if (named && named->count) {
            ARR_FOREACH(named, i, bk) PUSH(copy_val(bk->v));
            argc += named->count;
        }
        vm->frame = &fr;
        vm->depth++;
        Value r = f->native(vm, argc, args);
        vm->depth--;
        vm->frame = fr.prev;
        pop_to(vm, args);
        if (vm->exception.t != T_UNDEF) {
            decref(r);
            return false;
        }
        *ret = r;
        return true;
    }
    if (f->flags & F_ABSTRACT) {
        throw_error(vm, "Error", "Cannot call abstract method %s::%s()", f->scope ? f->scope->name->data : "",
                    f->name->data);
        pop_to(vm, args);
        return false;
    }
    if (vm->sp + f->nlocals + argc + 4096 > vm->stack_end) {
        throw_error(vm, "Error", "Stack overflow: too much recursion");
        pop_to(vm, args);
        return false;
    }
    int np = f->nparams;
    bool variadic = f->flags & F_VARIADIC;
    int fixed = variadic ? np - 1 : np;
    Value *extra = NULL;
    int nextra = 0;
    Arr *rest = variadic ? arr_new(4) : NULL;
    if (argc > fixed) {
        if (variadic) {
            bool byref = f->params[np - 1].byref;
            for (int i = fixed; i < argc; i++) {
                Value a = args[i];
                if (!byref && a.t == T_REF) {
                    Value c = copy_val(a);
                    decref(a);
                    a = c;
                }
                arr_push(rest, a);
            }
        } else {
            nextra = argc - fixed;
            extra = xmalloc(sizeof(Value) * nextra);
            memcpy(extra, args + fixed, sizeof(Value) * nextra);
        }
        vm->sp = args + fixed;
    }
    Value *locals = args;
    int passed = argc < fixed ? argc : fixed;
    for (int i = 0; i < passed; i++) {
        Value a = locals[i];
        if (f->params[i].byref) {
            if (a.t != T_REF) {
                Ref *r = xmalloc(sizeof(Ref));
                r->rc = 1;
                r->v = a;
                locals[i].t = T_REF;
                locals[i].r = r;
            }
        } else if (a.t == T_REF) {
            locals[i] = copy_val(a);
            decref(a);
        }
    }
    for (Value *p = locals + passed; p < locals + f->nlocals; p++) *p = v_undef();
    vm->sp = locals + (f->nlocals > passed ? f->nlocals : passed);
    if (variadic) locals[np - 1] = v_arr(rest);
    if (named && named->count) {
        ARR_FOREACH(named, i, bk) {
            if (!bk->key) continue;
            int idx = -1;
            for (int j = 0; j < np; j++)
                if (str_eq(f->params[j].name, bk->key)) idx = j;
            if (idx < 0 || (variadic && idx == np - 1)) {
                if (variadic) {
                    arr_set_str(locals[np - 1].a, bk->key, copy_val(bk->v));
                    continue;
                }
                throw_error(vm, "Error", "Unknown named parameter $%s", bk->key->data);
                goto fail;
            }
            Value v = f->params[idx].byref && bk->v.t == T_REF ? (incref(bk->v), bk->v) : copy_val(bk->v);
            Value old = locals[idx];
            locals[idx] = v;
            decref(old);
        }
    }
    for (int i = 0; i < f->nrequired; i++) {
        if (locals[i].t == T_UNDEF) {
            char fname[200];
            if (f->scope && !(f->flags & F_CLOSURE))
                snprintf(fname, sizeof(fname), "%s::%s", f->scope->name->data, f->name->data);
            else
                snprintf(fname, sizeof(fname), "%s", f->name->data);
            throw_error(vm, "ArgumentCountError",
                        "Too few arguments to function %s(), %d passed in %s on line %d and %s %d expected", fname,
                        argc, cur_file(vm), cur_line(vm),
                        f->nrequired == fixed && !variadic ? "exactly" : "at least", f->nrequired);
            goto fail;
        }
    }
    if (closure) {
        for (int i = 0; i < f->nuses; i++) {
            Value u = closure->uses[i];
            incref(u);
            Value old = locals[np + i];
            locals[np + i] = u.t == T_UNDEF ? v_undef() : u;
            decref(old);
        }
    }
    if (f->flags & F_GENERATOR) {
        int nl = (int)(vm->sp - locals);
        *ret = gen_create(vm, f, this_v, called, closure, locals, nl, extra, nextra, argc);
        vm->sp = locals;
        return true;
    }
    Frame fr = {0};
    fr.fn = f;
    fr.locals = locals;
    fr.this_v = this_v;
    fr.called = called;
    fr.prev = vm->frame;
    fr.argc = argc;
    fr.extra = extra;
    fr.nextra = nextra;
    fr.closure = closure;
    vm->frame = &fr;
    vm->depth++;
    int st = run(vm, &fr);
    vm->depth--;
    vm->frame = fr.prev;
    pop_to(vm, locals);
    for (int i = 0; i < nextra; i++) decref(extra[i]);
    free(extra);
    if (st == 1) return false;
    *ret = fr.ret;
    return true;
fail:
    pop_to(vm, locals);
    for (int i = 0; i < nextra; i++) decref(extra[i]);
    free(extra);
    return false;
}

static void push_args(VM *vm, int argc, Value *argv) {
    for (int i = 0; i < argc; i++) {
        Value a = argv[i];
        incref(a);
        if (a.t == T_UNDEF) a.t = T_NULL;
        PUSH(a);
    }
}

bool vm_call_func(VM *vm, Func *f, Value this_v, Class *called, int argc, Value *argv, Value *ret, Obj *closure) {
    Value *args = vm->sp;
    push_args(vm, argc, argv);
    return invoke(vm, f, this_v, called, args, argc, NULL, closure, ret);
}

bool vm_call_method(VM *vm, Value obj, const char *lname, int argc, Value *argv, Value *ret) {
    obj = deref(obj);
    Func *m = class_methodc(obj.o->cls, lname);
    if (!m) {
        *ret = v_null();
        throw_error(vm, "Error", "Call to undefined method %s::%s()", obj.o->cls->name->data, lname);
        return false;
    }
    return vm_call_func(vm, m, obj, obj.o->cls, argc, argv, ret, NULL);
}

// Resolves a callable to a function; this/called/closure are set as needed.
static bool resolve_callable(VM *vm, Value c, Func **f, Value *this_v, Class **called, Obj **closure,
                             Str **magic_name, bool quiet) {
    c = deref(c);
    *this_v = v_undef();
    *called = NULL;
    *closure = NULL;
    *magic_name = NULL;
    if (c.t == T_OBJ) {
        if (c.o->fn) {
            *f = c.o->fn;
            *this_v = c.o->bound_this;
            *called = this_v->t == T_OBJ ? this_v->o->cls : c.o->scope;
            *closure = c.o;
            return true;
        }
        if (c.o->cls->invoke) {
            *f = c.o->cls->invoke;
            *this_v = c;
            *called = c.o->cls;
            return true;
        }
        if (!quiet) throw_error(vm, "Error", "Object of type %s is not callable", c.o->cls->name->data);
        return false;
    }
    if (c.t == T_STR) {
        const char *dc = strstr(c.s->data, "::");
        if (dc) {
            Str *cn = str_new(c.s->data, dc - c.s->data);
            Class *k = class_find(vm, cn, true);
            decref(v_str(cn));
            if (!k || !class_init(vm, k)) {
                if (!quiet) throw_error(vm, "Error", "Class \"%.*s\" not found", (int)(dc - c.s->data), c.s->data);
                return false;
            }
            Str *mn = str_c(dc + 2);
            Str *ml = str_lower(mn);
            *f = class_method(k, ml);
            decref(v_str(ml));
            *called = k;
            if (!*f) {
                if (k->callstatic) {
                    *f = k->callstatic;
                    *magic_name = mn;
                    return true;
                }
                decref(v_str(mn));
                if (!quiet) throw_error(vm, "Error", "Call to undefined method %s()", c.s->data);
                return false;
            }
            decref(v_str(mn));
            return true;
        }
        *f = func_find(vm, c.s);
        if (!*f) {
            if (!quiet) throw_error(vm, "Error", "Call to undefined function %s()", c.s->data);
            return false;
        }
        return true;
    }
    if (c.t == T_ARR && c.a->count == 2) {
        Value *o = arr_get_int(c.a, 0), *m = arr_get_int(c.a, 1);
        if (!o || !m || deref(*m).t != T_STR) goto bad;
        Value ov = deref(*o), mv = deref(*m);
        Class *k;
        if (ov.t == T_OBJ) {
            k = ov.o->cls;
            *this_v = ov;
        } else if (ov.t == T_STR) {
            k = class_find(vm, ov.s, true);
            if (!k || !class_init(vm, k)) {
                if (!quiet) throw_error(vm, "Error", "Class \"%s\" not found", ov.s->data);
                return false;
            }
        } else
            goto bad;
        const char *mname = mv.s->data;
        if (!strncasecmp(mname, "parent::", 8) && k->parent) {
            k = k->parent;
            mname += 8;
        }
        Str *ml = str_c(mname);
        Str *l = str_lower(ml);
        *f = class_method(k, l);
        decref(v_str(l));
        *called = ov.t == T_OBJ ? ov.o->cls : k;
        if (!*f) {
            if (ov.t == T_OBJ && k->call) {
                *f = k->call;
                *magic_name = ml;
                return true;
            }
            if (k->callstatic) {
                *f = k->callstatic;
                *magic_name = ml;
                return true;
            }
            decref(v_str(ml));
            if (!quiet) throw_error(vm, "Error", "Call to undefined method %s::%s()", k->name->data, mname);
            return false;
        }
        decref(v_str(ml));
        if ((*f)->flags & F_STATIC) *this_v = v_undef();
        return true;
    }
bad:
    if (!quiet) throw_error(vm, "TypeError", "Argument must be a valid callback");
    return false;
}

bool callable_ok(VM *vm, Value c) {
    Func *f;
    Value t;
    Class *k;
    Obj *cl;
    Str *mn;
    bool ok = resolve_callable(vm, c, &f, &t, &k, &cl, &mn, true);
    if (mn) decref(v_str(mn));
    return ok;
}

Str *callable_name(Value c) {
    c = deref(c);
    if (c.t == T_STR) return (c.s->rc++, c.s);
    if (c.t == T_OBJ) return c.o->fn ? str_c("Closure::__invoke") : str_fmt("%s::__invoke", c.o->cls->name->data);
    if (c.t == T_ARR && c.a->count == 2) {
        Value *o = arr_get_int(c.a, 0), *m = arr_get_int(c.a, 1);
        if (o && m) {
            Value ov = deref(*o);
            Str *ms = to_str(*m);
            Str *r = str_fmt("%s::%s", ov.t == T_OBJ ? ov.o->cls->name->data : ov.t == T_STR ? ov.s->data : "?",
                             ms->data);
            decref(v_str(ms));
            return r;
        }
    }
    return str_c("");
}

// calls a callable with args on the stack (owned there)
static bool call_callable_stack(VM *vm, Value c, Value *args, int argc, Arr *named, Value *ret) {
    Func *f;
    Value this_v;
    Class *called;
    Obj *closure;
    Str *magic;
    if (!resolve_callable(vm, c, &f, &this_v, &called, &closure, &magic, false)) {
        pop_to(vm, args);
        *ret = v_null();
        return false;
    }
    if (magic) {
        Arr *a = arr_new(argc);
        for (int i = 0; i < argc; i++) arr_push(a, copy_val(args[i]));
        pop_to(vm, args);
        PUSH(v_str(magic));
        PUSH(v_arr(a));
        return invoke(vm, f, this_v, called, args, 2, NULL, NULL, ret);
    }
    return invoke(vm, f, this_v, called, args, argc, named, closure, ret);
}

bool vm_call(VM *vm, Value callable, int argc, Value *argv, Value *ret) {
    Value *args = vm->sp;
    push_args(vm, argc, argv);
    incref(callable);
    bool ok = call_callable_stack(vm, callable, args, argc, NULL, ret);
    decref(callable);
    return ok;
}

// unpacks an argument array (spread and named) onto the stack
static int unpack_args(VM *vm, Arr *a, Arr **named) {
    int argc = 0;
    *named = NULL;
    ARR_FOREACH(a, i, bk) {
        if (bk->key) {
            if (!*named) *named = arr_new(4);
            incref(bk->v);
            arr_set_str(*named, bk->key, bk->v);
            continue;
        }
        Value v = bk->v;
        incref(v);
        PUSH(v);
        argc++;
    }
    return argc;
}

// --- closures -----------------------------------------------------------------------------------

static Obj *closure_new(VM *vm, Func *f, Value this_v, Class *scope) {
    Obj *o = obj_new(vm, vm->closure_class);
    o->fn = f;
    o->bound_this = this_v.t == T_OBJ ? this_v : v_undef();
    incref(o->bound_this);
    o->scope = scope;
    o->uses = xcalloc(f->nuses + 1, sizeof(Value));
    return o;
}

static Value closure_from_callable(VM *vm, Value c) {
    c = deref(c);
    if (c.t == T_OBJ && c.o->fn) {
        incref(c);
        return c;
    }
    Func *f;
    Value this_v;
    Class *called;
    Obj *cl;
    Str *magic;
    if (!resolve_callable(vm, c, &f, &this_v, &called, &cl, &magic, false)) return v_null();
    if (magic) decref(v_str(magic));
    return v_obj(closure_new(vm, f, this_v, called));
}

static Obj *closure_rebind(VM *vm, Obj *cl, Value nt, int argc, Value scope_arg) {
    Obj *n = closure_new(vm, cl->fn, nt, cl->scope);
    if (nt.t == T_OBJ) n->scope = nt.o->cls;
    if (argc) {
        Value sc = deref(scope_arg);
        if (sc.t == T_OBJ) n->scope = sc.o->cls;
        else if (sc.t == T_STR) n->scope = class_find(vm, sc.s, true);
    }
    for (int i = 0; i < cl->fn->nuses; i++) {
        n->uses[i] = cl->uses[i];
        incref(n->uses[i]);
    }
    return n;
}

// --- generators ---------------------------------------------------------------------------------

void gen_free(Obj *o) {
    Gen *g = o->native;
    if (!g) return;
    for (int i = 0; i < g->nsaved; i++) decref(g->saved[i]);
    free(g->saved);
    for (int i = 0; i < g->nextra; i++) decref(g->extra[i]);
    free(g->extra);
    decref(g->this_v);
    decref(g->key);
    decref(g->val);
    decref(g->sent);
    decref(g->retval);
    decref(g->delegate);
    if (g->closure) decref(v_obj(g->closure));
    free(g);
    o->native = NULL;
}

static Value gen_create(VM *vm, Func *f, Value this_v, Class *called, Obj *closure, Value *locals, int nlocals,
                        Value *extra, int nextra, int argc) {
    Obj *o = obj_new(vm, vm->generator_class);
    Gen *g = xcalloc(1, sizeof(Gen));
    g->fn = f;
    g->this_v = this_v;
    incref(this_v);
    g->called = called;
    g->closure = closure;
    if (closure) closure->rc++;
    g->saved = xmalloc(sizeof(Value) * (nlocals + 1));
    memcpy(g->saved, locals, sizeof(Value) * nlocals);
    g->nsaved = nlocals;
    g->extra = extra;
    g->nextra = nextra;
    g->argc = argc;
    g->key = g->val = g->sent = g->retval = v_null();
    g->delegate = v_undef();
    o->native = g;
    return v_obj(o);
}

// runs the generator until its next yield or its end; false on exception
static bool gen_resume(VM *vm, Gen *g, bool push_sent) {
    if (g->finished) return true;
    if (g->running) {
        throw_error(vm, "Error", "Cannot resume an already running generator");
        return false;
    }
    g->running = true;
    Value *locals = vm->sp;
    memcpy(locals, g->saved, sizeof(Value) * g->nsaved);
    vm->sp = locals + g->nsaved;
    free(g->saved);
    g->saved = NULL;
    g->nsaved = 0;
    if (g->started && push_sent && g->delegate.t == T_UNDEF) {
        PUSH(g->sent);
        g->sent = v_null();
    }
    g->started = true;
    Frame fr = {0};
    fr.fn = g->fn;
    fr.locals = locals;
    fr.this_v = g->this_v;
    fr.called = g->called;
    fr.prev = vm->frame;
    fr.argc = g->argc;
    fr.extra = g->extra;
    fr.nextra = g->nextra;
    fr.closure = g->closure;
    fr.gen = g;
    fr.pc = g->pc;
    vm->frame = &fr;
    vm->depth++;
    int st = run(vm, &fr);
    vm->depth--;
    vm->frame = fr.prev;
    g->running = false;
    if (st == 2) return true; // yielded: OP_YIELD saved the stack
    pop_to(vm, locals);
    g->finished = true;
    decref(g->key);
    decref(g->val);
    g->key = g->val = v_null();
    if (st == 1) return false;
    g->retval = fr.ret;
    return true;
}

static bool gen_ensure_started(VM *vm, Gen *g) {
    if (!g->started) return gen_resume(vm, g, false);
    return true;
}

static bool gen_method(VM *vm, Obj *o, Str *lname, Value *args, int argc, Value *ret) {
    Gen *g = o->native;
    *ret = v_null();
    const char *m = lname->data;
    if (!strcmp(m, "current")) {
        if (!gen_ensure_started(vm, g)) return false;
        *ret = copy_val(g->val);
        return true;
    }
    if (!strcmp(m, "key")) {
        if (!gen_ensure_started(vm, g)) return false;
        *ret = copy_val(g->key);
        return true;
    }
    if (!strcmp(m, "next")) {
        if (!g->started && !gen_resume(vm, g, false)) return false;
        return gen_resume(vm, g, true);
    }
    if (!strcmp(m, "valid")) {
        if (!gen_ensure_started(vm, g)) return false;
        *ret = v_bool(!g->finished);
        return true;
    }
    if (!strcmp(m, "rewind")) return gen_ensure_started(vm, g);
    if (!strcmp(m, "send")) {
        if (!g->started && !gen_resume(vm, g, false)) return false;
        decref(g->sent);
        g->sent = argc ? copy_val(args[0]) : v_null();
        if (!gen_resume(vm, g, true)) return false;
        *ret = copy_val(g->val);
        return true;
    }
    if (!strcmp(m, "getreturn")) {
        if (!g->finished) {
            throw_error(vm, "Exception", "Cannot get return value of a generator that hasn't returned");
            return false;
        }
        *ret = copy_val(g->retval);
        return true;
    }
    if (!strcmp(m, "throw")) {
        g->finished = true;
        vm_throw(vm, argc ? copy_val(args[0]) : v_null());
        return false;
    }
    throw_error(vm, "Error", "Call to undefined method Generator::%s()", m);
    return false;
}

// --- iteration ----------------------------------------------------------------------------------

static bool iter_init(VM *vm, Value subject, Iter **out) {
    Iter *it = xcalloc(1, sizeof(Iter));
    it->subject = v_undef();
    subject = deref(subject);
    for (int guard = 0; subject.t == T_OBJ && class_is(subject.o->cls, vm->aggregate_class) && guard < 32; guard++) {
        Value r;
        if (!vm_call_method(vm, subject, "getiterator", 0, NULL, &r)) {
            decref(it->subject);
            free(it);
            return false;
        }
        Value ar = deref(r);
        if (ar.t != T_OBJ && ar.t != T_ARR) {
            decref(r);
            throw_error(vm, "Exception", "Objects returned by getIterator() must be traversable or implement interface Iterator");
            decref(it->subject);
            free(it);
            return false;
        }
        decref(it->subject);
        it->subject = r;
        subject = deref(r);
    }
    if (it->subject.t == T_UNDEF) it->subject = copy_val(subject);
    if (subject.t == T_ARR) it->kind = 0;
    else if (subject.t == T_OBJ && subject.o->cls == vm->generator_class) it->kind = 3;
    else if (subject.t == T_OBJ && class_is(subject.o->cls, vm->iterator_class)) it->kind = 2;
    else if (subject.t == T_OBJ) {
        Arr *p = subject.o->props;
        p->rc++;
        decref(it->subject);
        it->subject = v_arr(p);
        it->kind = 0;
    } else {
        php_warning(vm, "foreach() argument must be of type array|object, %s given", type_name(subject));
        decref(it->subject);
        it->subject = v_arr(arr_new(0));
    }
    *out = it;
    return true;
}

// pushes the next value (and key); returns 0 at the end, 1 ok, -1 exception
static int iter_next(VM *vm, Iter *it, bool withkey) {
    switch (it->kind) {
    case 0: {
        Arr *a = it->subject.a;
        uint32_t i = arr_next_live(a, it->pos);
        if (i >= a->used) return 0;
        it->pos = i + 1;
        PUSH(copy_val(a->b[i].v));
        if (withkey) PUSH(arr_key_at(a, i));
        return 1;
    }
    case 1: {
        Value *c = &it->ref->v;
        if (c->t != T_ARR) return 0;
        Arr *a = arr_sep(c);
        uint32_t i = arr_next_live(a, it->pos);
        if (i >= a->used) return 0;
        it->pos = i + 1;
        PUSH(make_ref(&a->b[i].v));
        if (withkey) PUSH(arr_key_at(a, i));
        return 1;
    }
    case 2: {
        Value r;
        if (!it->started) {
            it->started = true;
            if (!vm_call_method(vm, it->subject, "rewind", 0, NULL, &r)) return -1;
        } else if (!vm_call_method(vm, it->subject, "next", 0, NULL, &r))
            return -1;
        decref(r);
        if (!vm_call_method(vm, it->subject, "valid", 0, NULL, &r)) return -1;
        bool valid = to_bool(r);
        decref(r);
        if (!valid) return 0;
        if (!vm_call_method(vm, it->subject, "current", 0, NULL, &r)) return -1;
        PUSH(r);
        if (withkey) {
            if (!vm_call_method(vm, it->subject, "key", 0, NULL, &r)) return -1;
            PUSH(r);
        }
        return 1;
    }
    case 3: {
        Gen *g = deref(it->subject).o->native;
        if (!it->started) {
            it->started = true;
            if (!gen_ensure_started(vm, g)) return -1;
        } else if (!gen_resume(vm, g, true))
            return -1;
        if (g->finished) return 0;
        PUSH(copy_val(g->val));
        if (withkey) PUSH(copy_val(g->key));
        return 1;
    }
    }
    return 0;
}

// iterates any value, calling fn for each element; used by natives (iterator_to_array etc.)
bool vm_iterate(VM *vm, Value subject, bool (*fn)(VM *, Value k, Value v, void *), void *ctx) {
    Iter *it;
    if (!iter_init(vm, subject, &it)) return false;
    Value iv = {.t = T_ITER, .it = it};
    bool ok = true;
    for (;;) {
        int st = iter_next(vm, it, true);
        if (st < 0) {
            ok = false;
            break;
        }
        if (!st) break;
        Value k = POP(), v = POP();
        bool go = fn(vm, k, v, ctx);
        decref(k);
        decref(v);
        if (!go || vm->exception.t != T_UNDEF) {
            ok = vm->exception.t == T_UNDEF;
            break;
        }
    }
    decref(iv);
    return ok;
}

// --- casts --------------------------------------------------------------------------------------

static bool do_cast(VM *vm, int type, Value v, Value *out) {
    v = deref(v);
    switch (type) {
    case 'i': *out = v_int(to_int(v)); return true;
    case 'f': *out = v_float(to_float(v)); return true;
    case 'b': *out = v_bool(to_bool(v)); return true;
    case 's': {
        Str *s;
        if (!val_to_str_obj(vm, v, &s)) return false;
        *out = v_str(s);
        return true;
    }
    case 'a':
        if (v.t == T_ARR) *out = copy_val(v);
        else if (v.t == T_NULL || v.t == T_UNDEF) *out = v_arr(arr_new(0));
        else if (v.t == T_OBJ) {
            v.o->props->rc++;
            *out = v_arr(v.o->props);
        } else {
            Arr *a = arr_new(1);
            arr_push(a, copy_val(v));
            *out = v_arr(a);
        }
        return true;
    case 'o':
        if (v.t == T_OBJ) *out = copy_val(v);
        else {
            Obj *o = obj_new(vm, vm->stdclass);
            if (v.t == T_ARR) {
                decref(v_arr(o->props));
                o->props = arr_new(v.a->count);
                ARR_FOREACH(v.a, i, bk) {
                    Str *k = bk->key ? (bk->key->rc++, bk->key) : str_fmt("%lld", (long long)bk->ik);
                    arr_set_str(o->props, k, copy_val(bk->v));
                    decref(v_str(k));
                }
            } else if (v.t != T_NULL && v.t != T_UNDEF)
                arr_set_cs(obj_props_w(o), "scalar", copy_val(v));
            *out = v_obj(o);
        }
        return true;
    case 'u': *out = v_null(); return true;
    }
    *out = copy_val(v);
    return true;
}

static Value clone_obj(VM *vm, Obj *o) {
    Obj *n = xcalloc(1, sizeof(Obj));
    n->rc = 1;
    n->id = obj_id_new(vm);
    n->cls = o->cls;
    n->props = o->props;
    o->props->rc++;
    n->bound_this = v_undef();
    if (o->fn) {
        n->fn = o->fn;
        n->bound_this = o->bound_this;
        incref(n->bound_this);
        n->scope = o->scope;
        n->uses = xcalloc(o->fn->nuses + 1, sizeof(Value));
        for (int i = 0; i < o->fn->nuses; i++) {
            n->uses[i] = o->uses[i];
            incref(n->uses[i]);
        }
    }
    Value nv = v_obj(n);
    Func *cl = class_methodc(o->cls, "__clone");
    if (cl) {
        Value r;
        obj_props_w(n);
        if (vm_call_func(vm, cl, nv, n->cls, 0, NULL, &r, NULL)) decref(r);
    }
    return nv;
}

static void compact_vars(VM *vm, Frame *fr, Value *names, int n, Arr *out) {
    for (int i = 0; i < n; i++) {
        Value nm = deref(names[i]);
        if (nm.t == T_ARR) {
            Value *items = xmalloc(sizeof(Value) * (nm.a->count + 1));
            int k = 0;
            ARR_FOREACH(nm.a, j, bk) items[k++] = bk->v;
            compact_vars(vm, fr, items, k, out);
            free(items);
            continue;
        }
        if (nm.t != T_STR) continue;
        Value *v = var_by_name(vm, fr, nm.s, false);
        if (v && deref(*v).t != T_UNDEF) arr_set_str(out, nm.s, copy_val(*v));
        else php_warning(vm, "compact(): Undefined variable $%s", nm.s->data);
    }
}

// --- the interpreter loop -----------------------------------------------------------------------

static int run(VM *vm, Frame *fr) {
    Func *f = fr->fn;
    int32_t *code = f->code;
    Value *K = f->consts;
    Value *L = fr->locals;
    int pc = fr->pc;
    int ipc = pc;
    Value a, b, r;
    for (;;) {
        ipc = pc;
        fr->pc = pc;
        int op = code[pc++];
        switch (op) {
        case OP_NOP: break;
        case OP_CONST: a = K[code[pc++]]; incref(a); PUSH(a); break;
        case OP_NULL: PUSH(v_null()); break;
        case OP_TRUE: PUSH(v_bool(true)); break;
        case OP_FALSE: PUSH(v_bool(false)); break;
        case OP_INT: PUSH(v_int(code[pc++])); break;
        case OP_POP: decref(POP()); break;
        case OP_DUP: a = TOP(); incref(a); PUSH(a); break;
        case OP_SWAP: a = vm->sp[-1]; vm->sp[-1] = vm->sp[-2]; vm->sp[-2] = a; break;
        case OP_LOAD: {
            int slot = code[pc++];
            a = deref(L[slot]);
            if (a.t == T_UNDEF) {
                php_warning(vm, "Undefined variable $%s", f->local_names[slot]->data);
                PUSH(v_null());
            } else {
                incref(a);
                PUSH(a);
            }
            break;
        }
        case OP_LOADQ: {
            a = deref(L[code[pc++]]);
            if (a.t == T_ITER) a = v_null();
            incref(a);
            PUSH(a.t == T_UNDEF ? v_null() : a);
            break;
        }
        case OP_STORE: assign_slot(&L[code[pc++]], POP()); break;
        case OP_ASSIGN: a = TOP(); incref(a); assign_slot(&L[code[pc++]], a); break;
        case OP_THIS:
            if (fr->this_v.t != T_OBJ) {
                throw_error(vm, "Error", "Using $this when not in object context");
                goto throw_;
            }
            incref(fr->this_v);
            PUSH(fr->this_v);
            break;
        case OP_LV_LOCAL: vm->reg = &L[code[pc++]]; vm->lvk = 0; break;
        case OP_LV_THIS:
            if (fr->this_v.t != T_OBJ) {
                throw_error(vm, "Error", "Using $this when not in object context");
                goto throw_;
            }
            vm->lvtmp = fr->this_v;
            vm->reg = &vm->lvtmp;
            vm->lvk = 0;
            break;
        case OP_LV_TMP: vm->reg = &vm->sp[-code[pc++]]; vm->lvk = 0; break;
        case OP_LV_DIM:
        case OP_LV_APPEND: {
            Value key = op == OP_LV_DIM ? vm->sp[-code[pc++]] : v_null();
            if (!vm->reg) {
                // writing inside a special target (ArrayAccess, __get): work on a copy
                Value cur = lv_special_get(vm);
                lv_special_clear(vm);
                vm->lvtmp = cur; // leaks a reference in rare cases; acceptable
                vm->reg = &vm->lvtmp;
            }
            vm->reg = lv_dim(vm, vm->reg, key, op == OP_LV_APPEND);
            if (!vm->reg && !vm->lvk) goto throw_;
            break;
        }
        case OP_LV_PROP:
        case OP_LV_PROPX: {
            Str *name;
            Str *tmpname = NULL;
            if (op == OP_LV_PROP) name = K[code[pc++]].s;
            else name = tmpname = to_str(vm->sp[-code[pc++]]);
            if (!vm->reg) {
                Value cur = lv_special_get(vm);
                lv_special_clear(vm);
                vm->lvtmp = cur;
                vm->reg = &vm->lvtmp;
            }
            vm->reg = lv_prop(vm, vm->reg, name);
            if (tmpname) decref(v_str(tmpname));
            if (!vm->reg && !vm->lvk) goto throw_;
            break;
        }
        case OP_LV_SPROP: {
            int cls = code[pc++];
            Str *name = K[code[pc++]].s;
            Class *c = resolve_class(vm, fr, cls, vm->reg);
            if (!c) goto throw_;
            Ref *rf = class_sprop(vm, c, name);
            if (!rf) {
                throw_error(vm, "Error", "Access to undeclared static property %s::$%s", c->name->data, name->data);
                goto throw_;
            }
            vm->reg = &rf->v;
            vm->lvk = 0;
            break;
        }
        case OP_LV_VV: {
            Str *name = to_str(vm->sp[-code[pc++]]);
            Value *v = var_by_name(vm, fr, name, true);
            decref(v_str(name));
            if (!v) {
                throw_error(vm, "Error", "Variable variables that create new variables in functions are not supported");
                goto throw_;
            }
            vm->reg = v;
            vm->lvk = 0;
            break;
        }
        case OP_ASSIGN_LV: {
            int n = code[pc++];
            Value c = copy_val(vm->sp[-n - 1]);
            if (vm->reg) assign_slot(vm->reg, c);
            else lv_special_set(vm, c);
            for (int i = 0; i < n; i++) decref(POP());
            if (vm->exception.t != T_UNDEF) goto throw_;
            break;
        }
        case OP_ASSIGNOP_LV: {
            int bop = code[pc++], n = code[pc++];
            Value rhs = vm->sp[-n - 1];
            Value cur = vm->reg ? copy_val(*vm->reg) : lv_special_get(vm);
            bool ok = binop(vm, bop, cur, rhs, &r);
            decref(cur);
            if (!ok) {
                lv_special_clear(vm);
                goto throw_;
            }
            incref(r);
            if (vm->reg) assign_slot(vm->reg, r);
            else lv_special_set(vm, r);
            for (int i = 0; i < n; i++) decref(POP());
            decref(POP());
            PUSH(r);
            if (vm->exception.t != T_UNDEF) goto throw_;
            break;
        }
        case OP_INCDEC_LV: {
            int kind = code[pc++], n = code[pc++];
            bool inc = !(kind & 1), post = kind & 2;
            Value old;
            if (vm->reg) {
                Value *t = slot_target(vm->reg);
                if (t->t == T_UNDEF && vm->reg >= L && vm->reg < L + f->nlocals)
                    php_warning(vm, "Undefined variable $%s", f->local_names[vm->reg - L]->data);
                if (!incdec(vm, vm->reg, inc, &old)) goto throw_;
                if (post) r = old;
                else {
                    decref(old);
                    r = copy_val(*vm->reg);
                }
            } else {
                Value tmp = lv_special_get(vm);
                if (!incdec(vm, &tmp, inc, &old)) {
                    lv_special_clear(vm);
                    goto throw_;
                }
                if (post) r = old;
                else {
                    decref(old);
                    r = copy_val(tmp);
                }
                lv_special_set(vm, tmp);
            }
            for (int i = 0; i < n; i++) decref(POP());
            PUSH(r);
            break;
        }
        case OP_REF_LV: {
            int n = code[pc++];
            if (!vm->reg) {
                r = lv_special_get(vm);
                lv_special_clear(vm);
            } else
                r = make_ref(vm->reg);
            for (int i = 0; i < n; i++) decref(POP());
            PUSH(r);
            break;
        }
        case OP_ASSIGNREF_LV: {
            int n = code[pc++];
            Value ref = vm->sp[-n - 1];
            if (!vm->reg) {
                lv_special_set(vm, copy_val(ref));
            } else if (ref.t == T_REF) {
                incref(ref);
                Value old = *vm->reg;
                *vm->reg = ref;
                decref(old);
            } else
                assign_slot(vm->reg, copy_val(ref));
            for (int i = 0; i < n; i++) decref(POP());
            a = POP();
            PUSH(copy_val(a));
            decref(a);
            break;
        }
        case OP_UNSET_DIM: {
            int off = code[pc++], n = code[pc++];
            Value key = vm->sp[-off];
            if (vm->reg) {
                Value *c = slot_target(vm->reg);
                if (c->t == T_ARR) arr_del(arr_sep(c), key);
                else if (c->t == T_OBJ && class_is(c->o->cls, vm->arrayaccess)) {
                    if (vm_call_method(vm, *c, "offsetunset", 1, &key, &r)) decref(r);
                } else if (c->t == T_STR)
                    throw_error(vm, "Error", "Cannot unset string offsets");
            } else
                lv_special_clear(vm);
            for (int i = 0; i < n; i++) decref(POP());
            if (vm->exception.t != T_UNDEF) goto throw_;
            break;
        }
        case OP_UNSET_PROP: {
            Str *name = K[code[pc++]].s;
            int n = code[pc++];
            if (vm->reg) {
                Value *c = slot_target(vm->reg);
                if (c->t == T_OBJ) {
                    if (arr_get_str(c->o->props, name)) arr_del(obj_props_w(c->o), v_str(name));
                    else if (c->o->cls->unset_m) {
                        Value arg = v_str(name);
                        if (vm_call_func(vm, c->o->cls->unset_m, *c, c->o->cls, 1, &arg, &r, NULL)) decref(r);
                    }
                }
            } else
                lv_special_clear(vm);
            for (int i = 0; i < n; i++) decref(POP());
            if (vm->exception.t != T_UNDEF) goto throw_;
            break;
        }
        case OP_UNSET_LOCAL: {
            Value *s = &L[code[pc++]];
            Value old = *s;
            *s = v_undef();
            decref(old);
            break;
        }
        case OP_INCL:
        case OP_DECL: {
            int slot = code[pc++];
            Value *s = slot_target(&L[slot]);
            if (s->t == T_INT && s->i != INT64_MAX && s->i != INT64_MIN) {
                s->i += op == OP_INCL ? 1 : -1;
                break;
            }
            if (s->t == T_UNDEF) php_warning(vm, "Undefined variable $%s", f->local_names[slot]->data);
            if (!incdec(vm, &L[slot], op == OP_INCL, NULL)) goto throw_;
            break;
        }
        case OP_DIM:
        case OP_DIMQ:
            b = POP();
            a = POP();
            r = fetch_dim(vm, a, b, op == OP_DIMQ);
            decref(a);
            decref(b);
            PUSH(r);
            if (vm->exception.t != T_UNDEF) goto throw_;
            break;
        case OP_PROP:
        case OP_PROPQ: {
            Str *name = K[code[pc++]].s;
            a = POP();
            r = fetch_prop(vm, a, name, op == OP_PROPQ);
            decref(a);
            PUSH(r);
            if (vm->exception.t != T_UNDEF) goto throw_;
            break;
        }
        case OP_PROPX:
        case OP_PROPXQ: {
            b = POP();
            a = POP();
            Str *name = to_str(b);
            r = fetch_prop(vm, a, name, op == OP_PROPXQ);
            decref(v_str(name));
            decref(a);
            decref(b);
            PUSH(r);
            if (vm->exception.t != T_UNDEF) goto throw_;
            break;
        }
        case OP_SPROP:
        case OP_SPROPQ: {
            int cls = code[pc++];
            Str *name = K[code[pc++]].s;
            Value dyn = v_undef();
            if (cls == CLS_DYN) dyn = POP();
            Class *c = resolve_class(vm, fr, cls, &dyn);
            decref(dyn);
            if (!c) {
                if (op == OP_SPROPQ) {
                    decref(vm->exception);
                    vm->exception = v_undef();
                    PUSH(v_null());
                    break;
                }
                goto throw_;
            }
            Ref *rf = class_sprop(vm, c, name);
            if (!rf) {
                if (op == OP_SPROPQ) {
                    PUSH(v_null());
                    break;
                }
                throw_error(vm, "Error", "Access to undeclared static property %s::$%s", c->name->data, name->data);
                goto throw_;
            }
            PUSH(copy_val(rf->v));
            break;
        }
        case OP_CCONST: {
            int cls = code[pc++];
            Str *name = K[code[pc++]].s;
            Value dyn = v_undef();
            if (cls == CLS_DYN) dyn = POP();
            Class *c = resolve_class(vm, fr, cls, &dyn);
            decref(dyn);
            if (!c) goto throw_;
            PUSH(class_const(vm, c, name));
            if (vm->exception.t != T_UNDEF) goto throw_;
            break;
        }
        case OP_CONSTANT: {
            Str *name = K[code[pc++]].s;
            pc++;
            Value *v = arr_get_str(vm->constants, name);
            if (!v) {
                const char *s = name->data;
                const char *sl = strrchr(s, '\\');
                if (sl) {
                    Str *n2 = str_c(sl + 1);
                    v = arr_get_str(vm->constants, n2);
                    decref(v_str(n2));
                    s = sl + 1;
                }
                if (!v) {
                    if (!strcasecmp(s, "true")) { PUSH(v_bool(true)); break; }
                    if (!strcasecmp(s, "false")) { PUSH(v_bool(false)); break; }
                    if (!strcasecmp(s, "null")) { PUSH(v_null()); break; }
                    throw_error(vm, "Error", "Undefined constant \"%s\"", s);
                    goto throw_;
                }
            }
            PUSH(copy_val(*v));
            break;
        }
        case OP_LOAD_VV:
        case OP_LOAD_VVQ: {
            a = POP();
            Str *name = to_str(a);
            decref(a);
            Value *v = str_eqc(name, "this") ? &fr->this_v : var_by_name(vm, fr, name, false);
            if (!v || deref(*v).t == T_UNDEF) {
                if (op == OP_LOAD_VV) php_warning(vm, "Undefined variable $%s", name->data);
                PUSH(v_null());
            } else
                PUSH(copy_val(*v));
            decref(v_str(name));
            break;
        }
        case OP_NULLSAFE: {
            int t = code[pc++];
            Value d = deref(TOP());
            if (d.t == T_NULL || d.t == T_UNDEF) pc = t;
            break;
        }
        case OP_ADD:
            b = vm->sp[-1];
            a = vm->sp[-2];
            if (a.t == T_INT && b.t == T_INT) {
                int64_t s;
                if (!__builtin_add_overflow(a.i, b.i, &s)) {
                    vm->sp--;
                    vm->sp[-1].i = s;
                    break;
                }
            }
            goto binary;
        case OP_SUB:
            b = vm->sp[-1];
            a = vm->sp[-2];
            if (a.t == T_INT && b.t == T_INT) {
                int64_t s;
                if (!__builtin_sub_overflow(a.i, b.i, &s)) {
                    vm->sp--;
                    vm->sp[-1].i = s;
                    break;
                }
            }
            goto binary;
        case OP_LT:
            b = vm->sp[-1];
            a = vm->sp[-2];
            if (a.t == T_INT && b.t == T_INT) {
                vm->sp--;
                vm->sp[-1] = v_bool(a.i < b.i);
                break;
            }
            goto binary;
        case OP_MUL: case OP_DIV: case OP_MOD: case OP_POW: case OP_CONCAT: case OP_BAND: case OP_BOR:
        case OP_BXOR: case OP_SHL: case OP_SHR: case OP_EQ: case OP_NE: case OP_IDENT: case OP_NIDENT:
        case OP_LE: case OP_GT: case OP_GE: case OP_CMP:
        binary: {
            b = POP();
            a = POP();
            bool ok = binop(vm, op, a, b, &r);
            decref(a);
            decref(b);
            if (!ok) goto throw_;
            PUSH(r);
            break;
        }
        case OP_NOT: a = POP(); PUSH(v_bool(!to_bool(a))); decref(a); break;
        case OP_BOOL: a = POP(); PUSH(v_bool(to_bool(a))); decref(a); break;
        case OP_NEG:
        case OP_PLUS: {
            a = POP();
            Value d = deref(a);
            if (op == OP_NEG && d.t == T_INT && d.i != INT64_MIN) r = v_int(-d.i);
            else if (op == OP_NEG && d.t == T_FLOAT) r = v_float(-d.d);
            else if (!arith(vm, OP_MUL, a, v_int(op == OP_NEG ? -1 : 1), &r)) {
                decref(a);
                goto throw_;
            }
            decref(a);
            PUSH(r);
            break;
        }
        case OP_BNOT: {
            a = POP();
            Value d = deref(a);
            if (d.t == T_INT) r = v_int(~d.i);
            else if (d.t == T_FLOAT) r = v_int(~to_int(d));
            else if (d.t == T_STR) {
                Str *s = str_alloc(d.s->len);
                for (size_t i = 0; i < d.s->len; i++) s->data[i] = ~d.s->data[i];
                r = v_str(s);
            } else {
                throw_error(vm, "TypeError", "Cannot perform bitwise not on %s", type_name(d));
                decref(a);
                goto throw_;
            }
            decref(a);
            PUSH(r);
            break;
        }
        case OP_CAST: {
            int t = code[pc++];
            a = POP();
            bool ok = do_cast(vm, t, a, &r);
            decref(a);
            if (!ok) goto throw_;
            PUSH(r);
            break;
        }
        case OP_INSTANCEOF: {
            int cls = code[pc++];
            Value dyn = v_undef();
            if (cls == CLS_DYN) dyn = POP();
            a = POP();
            Class *c = NULL;
            if (cls >= 0) c = class_find(vm, K[cls].s, false);
            else if (cls == CLS_DYN) {
                Value d = deref(dyn);
                if (d.t == T_OBJ) c = d.o->cls;
                else if (d.t == T_STR) c = class_find(vm, d.s, false);
            } else
                c = resolve_class(vm, fr, cls, &dyn);
            if (c) class_init(vm, c);
            PUSH(v_bool(instance_of(a, c)));
            decref(a);
            decref(dyn);
            if (vm->exception.t != T_UNDEF) goto throw_;
            break;
        }
        case OP_JMP: pc = code[pc]; break;
        case OP_JZ: a = POP(); pc = to_bool(a) ? pc + 1 : code[pc]; decref(a); break;
        case OP_JNZ: a = POP(); pc = to_bool(a) ? code[pc] : pc + 1; decref(a); break;
        case OP_JNZ_KEEP:
            if (to_bool(TOP())) pc = code[pc];
            else {
                decref(POP());
                pc++;
            }
            break;
        case OP_JNN_KEEP: {
            Value d = deref(TOP());
            if (d.t != T_NULL && d.t != T_UNDEF) pc = code[pc];
            else {
                decref(POP());
                pc++;
            }
            break;
        }
        case OP_ECHO: {
            a = POP();
            Value d = deref(a);
            if (d.t == T_STR) out_write(vm, d.s->data, d.s->len);
            else {
                Str *s;
                if (!val_to_str_obj(vm, d, &s)) {
                    decref(a);
                    goto throw_;
                }
                out_str(vm, s);
                decref(v_str(s));
            }
            decref(a);
            break;
        }
        case OP_ROPE: {
            int n = code[pc++];
            Buf bb = {0};
            bool ok = true;
            for (int i = n; i > 0; i--) {
                Value d = deref(vm->sp[-i]);
                if (d.t == T_STR) buf_put(&bb, d.s->data, d.s->len);
                else if (ok) {
                    Str *s;
                    if (!val_to_str_obj(vm, d, &s)) ok = false;
                    else {
                        buf_put(&bb, s->data, s->len);
                        decref(v_str(s));
                    }
                }
            }
            for (int i = 0; i < n; i++) decref(POP());
            Str *s = buf_str(&bb);
            if (!ok) {
                decref(v_str(s));
                goto throw_;
            }
            PUSH(v_str(s));
            break;
        }
        case OP_ARR_NEW: PUSH(v_arr(arr_new(code[pc++]))); break;
        case OP_ARR_PUSH:
        case OP_ARR_PUSH_REF: {
            a = POP();
            Arr *arr = TOP().a;
            if (arr->next_index == INT64_MAX && arr->count) {
                decref(a);
                throw_error(vm, "Error", "Cannot add element to the array as the next element is already occupied");
                goto throw_;
            }
            if (op == OP_ARR_PUSH && a.t == T_REF) {
                Value c = copy_val(a);
                decref(a);
                a = c;
            }
            arr_push(arr, a);
            break;
        }
        case OP_ARR_SET:
        case OP_ARR_SET_REF: {
            a = POP();
            b = POP();
            if (op == OP_ARR_SET && a.t == T_REF) {
                Value c = copy_val(a);
                decref(a);
                a = c;
            }
            Value k;
            if (!key_normalize(b, &k)) {
                decref(a);
                decref(b);
                throw_error(vm, "TypeError", "Illegal offset type");
                goto throw_;
            }
            arr_set(TOP().a, b, a);
            decref(b);
            break;
        }
        case OP_ARR_SPREAD: {
            a = POP();
            Value d = deref(a);
            Arr *arr = TOP().a;
            if (d.t == T_ARR) {
                ARR_FOREACH(d.a, i, bk) {
                    if (bk->key) arr_set_str(arr, bk->key, copy_val(bk->v));
                    else arr_push(arr, copy_val(bk->v));
                }
            } else if (d.t == T_OBJ) {
                Iter *it;
                if (!iter_init(vm, d, &it)) {
                    decref(a);
                    goto throw_;
                }
                Value iv = {.t = T_ITER, .it = it};
                for (;;) {
                    int st = iter_next(vm, it, true);
                    if (st < 0) {
                        decref(iv);
                        decref(a);
                        goto throw_;
                    }
                    if (!st) break;
                    Value k = POP(), v = POP();
                    if (deref(k).t == T_STR) arr_set(TOP().a, k, v);
                    else arr_push(TOP().a, v);
                    decref(k);
                }
                decref(iv);
            } else {
                decref(a);
                throw_error(vm, "Error", "Only arrays and Traversables can be unpacked");
                goto throw_;
            }
            decref(a);
            break;
        }
        case OP_CALL: {
            Str *name = K[code[pc++]].s;
            int argc = code[pc++];
            int cache = code[pc++];
            Func *fn = f->cache[cache];
            if (!fn) {
                fn = func_find(vm, name);
                if (!fn) {
                    throw_error(vm, "Error", "Call to undefined function %s()", name->data);
                    goto throw_;
                }
                f->cache[cache] = fn;
            }
            Arr *named = NULL;
            Value *args;
            if (argc < 0) {
                a = POP();
                args = vm->sp;
                argc = unpack_args(vm, a.a, &named);
                decref(a);
            } else
                args = vm->sp - argc;
            bool ok = invoke(vm, fn, v_undef(), NULL, args, argc, named, NULL, &r);
            if (named) decref(v_arr(named));
            if (!ok) goto throw_;
            PUSH(r);
            break;
        }
        case OP_CALL_DYN:
        case OP_CALL_M:
        case OP_CALL_MX: {
            Str *mname = NULL;
            if (op == OP_CALL_M) mname = K[code[pc++]].s;
            int argc = code[pc++];
            Arr *named = NULL;
            Value packed = v_undef();
            int below = op == OP_CALL_MX ? 2 : 1;
            if (argc < 0) packed = POP();
            int nargs = argc < 0 ? 0 : argc;
            Value *base = vm->sp - nargs - below;
            Value callee = base[0];
            Value mval = op == OP_CALL_MX ? base[1] : v_undef();
            memmove(base, base + below, sizeof(Value) * nargs);
            vm->sp -= below;
            Value *args = base;
            if (argc < 0) {
                argc = unpack_args(vm, deref(packed).a, &named);
                decref(packed);
            }
            bool ok;
            Str *lname = NULL;
            if (op == OP_CALL_DYN) {
                ok = call_callable_stack(vm, callee, args, argc, named, &r);
                goto call_done;
            }
            Value obj = deref(callee);
            if (op == OP_CALL_MX) {
                Value md = deref(mval);
                if (md.t != T_STR) {
                    ok = call_callable_stack(vm, md, args, argc, named, &r);
                    goto call_done;
                }
                mname = md.s;
            }
            if (obj.t != T_OBJ) {
                pop_to(vm, args);
                throw_error(vm, "Error", "Call to a member function %s() on %s", mname->data, type_name(obj));
                ok = false;
                goto call_done;
            }
            lname = str_lower(mname);
            Class *c = obj.o->cls;
            Func *m = class_method(c, lname);
            if (!m && c == vm->closure_class) {
                Obj *cl = obj.o;
                if (str_eqc(lname, "__invoke")) {
                    ok = call_callable_stack(vm, obj, args, argc, named, &r);
                } else if (str_eqc(lname, "call") && argc >= 1) {
                    Value nt = deref(args[0]);
                    Obj *bound = closure_rebind(vm, cl, nt, 0, v_null());
                    Value bv = v_obj(bound);
                    decref(args[0]);
                    memmove(args, args + 1, sizeof(Value) * (argc - 1));
                    vm->sp--;
                    ok = call_callable_stack(vm, bv, args, argc - 1, named, &r);
                    decref(bv);
                } else if (str_eqc(lname, "bindto")) {
                    Value nt = argc ? deref(args[0]) : v_null();
                    r = v_obj(closure_rebind(vm, cl, nt, argc > 1, argc > 1 ? args[1] : v_null()));
                    pop_to(vm, args);
                    ok = true;
                } else {
                    pop_to(vm, args);
                    throw_error(vm, "Error", "Call to undefined method Closure::%s()", mname->data);
                    ok = false;
                }
            } else if (!m && c == vm->generator_class) {
                ok = gen_method(vm, obj.o, lname, args, argc, &r);
                pop_to(vm, args);
            } else if (!m) {
                if (c->call) {
                    Arr *al = arr_new(argc);
                    for (int i = 0; i < argc; i++) arr_push(al, copy_val(args[i]));
                    pop_to(vm, args);
                    mname->rc++;
                    PUSH(v_str(mname));
                    PUSH(v_arr(al));
                    ok = invoke(vm, c->call, obj, c, args, 2, NULL, NULL, &r);
                } else {
                    pop_to(vm, args);
                    throw_error(vm, "Error", "Call to undefined method %s::%s()", c->name->data, mname->data);
                    ok = false;
                }
            } else
                ok = invoke(vm, m, (m->flags & F_STATIC) ? v_undef() : obj, c, args, argc, named, NULL, &r);
        call_done:
            if (lname) decref(v_str(lname));
            if (named) decref(v_arr(named));
            decref(callee);
            decref(mval);
            if (!ok) goto throw_;
            PUSH(r);
            break;
        }
        case OP_CALL_S: {
            int cls = code[pc++];
            Str *mname = K[code[pc++]].s;
            int argc = code[pc++];
            Value packed = v_undef();
            if (argc < 0) packed = POP();
            int nargs = argc < 0 ? 0 : argc;
            Value dyn = v_undef();
            if (cls == CLS_DYN) {
                Value *base = vm->sp - nargs - 1;
                dyn = base[0];
                memmove(base, base + 1, sizeof(Value) * nargs);
                vm->sp--;
            }
            Value *args = vm->sp - nargs;
            Arr *named = NULL;
            if (argc < 0) {
                argc = unpack_args(vm, deref(packed).a, &named);
                decref(packed);
            }
            Class *c = resolve_class(vm, fr, cls, &dyn);
            bool ok = false;
            r = v_null();
            if (!c) {
                pop_to(vm, args);
                goto scall_done;
            }
            Str *lname = str_lower(mname);
            Func *m = class_method(c, lname);
            Class *called = (cls == CLS_PARENT || cls == CLS_SELF) && fr->called ? fr->called : c;
            if (!m && c == vm->closure_class && (str_eqc(lname, "fromcallable") || str_eqc(lname, "bind"))) {
                if (str_eqc(lname, "fromcallable")) r = argc ? closure_from_callable(vm, args[0]) : v_null();
                else {
                    Value cl = argc ? deref(args[0]) : v_null();
                    if (cl.t == T_OBJ && cl.o->fn)
                        r = v_obj(closure_rebind(vm, cl.o, argc > 1 ? deref(args[1]) : v_null(), argc > 2,
                                                 argc > 2 ? args[2] : v_null()));
                }
                pop_to(vm, args);
                ok = vm->exception.t == T_UNDEF;
            } else if (!m && (c->flags & C_ENUM) &&
                       (str_eqc(lname, "cases") || str_eqc(lname, "from") || str_eqc(lname, "tryfrom"))) {
                ok = true;
                if (str_eqc(lname, "cases")) {
                    Arr *out = arr_new(c->cases ? c->cases->count : 0);
                    if (c->cases) ARR_FOREACH(c->cases, i, bk) arr_push(out, copy_val(bk->v));
                    r = v_arr(out);
                } else {
                    Value want = argc ? deref(args[0]) : v_null();
                    if (c->cases) ARR_FOREACH(c->cases, i, bk) {
                        Value *val = arr_get_cs(bk->v.o->props, "value");
                        if (val && loose_eq(*val, want)) {
                            r = copy_val(bk->v);
                            break;
                        }
                    }
                    if (r.t == T_NULL && str_eqc(lname, "from")) {
                        Str *ws = to_str(want);
                        if (want.t == T_STR)
                            throw_error(vm, "ValueError", "\"%s\" is not a valid backing value for enum %s", ws->data, c->name->data);
                        else
                            throw_error(vm, "ValueError", "%s is not a valid backing value for enum %s", ws->data, c->name->data);
                        decref(v_str(ws));
                        ok = false;
                    }
                }
                pop_to(vm, args);
            } else if (!m) {
                Func *magic = NULL;
                Value th = v_undef();
                if (fr->this_v.t == T_OBJ && class_is(fr->this_v.o->cls, c) && c->call) {
                    magic = c->call;
                    th = fr->this_v;
                } else if (c->callstatic)
                    magic = c->callstatic;
                if (magic) {
                    Arr *al = arr_new(argc);
                    for (int i = 0; i < argc; i++) arr_push(al, copy_val(args[i]));
                    pop_to(vm, args);
                    mname->rc++;
                    PUSH(v_str(mname));
                    PUSH(v_arr(al));
                    ok = invoke(vm, magic, th, called, args, 2, NULL, NULL, &r);
                } else {
                    pop_to(vm, args);
                    throw_error(vm, "Error", "Call to undefined method %s::%s()", c->name->data, mname->data);
                }
            } else {
                Value th = v_undef();
                if (!(m->flags & F_STATIC) && fr->this_v.t == T_OBJ && class_is(fr->this_v.o->cls, c)) {
                    th = fr->this_v;
                    called = fr->this_v.o->cls;
                } else if (!(m->flags & F_STATIC)) {
                    pop_to(vm, args);
                    throw_error(vm, "Error", "Non-static method %s::%s() cannot be called statically", c->name->data,
                                m->name->data);
                    decref(v_str(lname));
                    goto scall_done;
                }
                ok = invoke(vm, m, th, called, args, argc, named, NULL, &r);
            }
            decref(v_str(lname));
        scall_done:
            if (named) decref(v_arr(named));
            decref(dyn);
            if (!ok) goto throw_;
            PUSH(r);
            break;
        }
        case OP_NEW: {
            int cls = code[pc++];
            int argc = code[pc++];
            Value packed = v_undef();
            if (argc < 0) packed = POP();
            int nargs = argc < 0 ? 0 : argc;
            Value dyn = v_undef();
            if (cls == CLS_DYN) {
                Value *base = vm->sp - nargs - 1;
                dyn = base[0];
                memmove(base, base + 1, sizeof(Value) * nargs);
                vm->sp--;
            }
            Value *args = vm->sp - nargs;
            Arr *named = NULL;
            if (argc < 0) {
                argc = unpack_args(vm, deref(packed).a, &named);
                decref(packed);
            }
            Class *c = resolve_class(vm, fr, cls, &dyn);
            decref(dyn);
            if (!c) {
                pop_to(vm, args);
                if (named) decref(v_arr(named));
                goto throw_;
            }
            if (c->flags & (C_ABSTRACT | C_INTERFACE | C_TRAIT | C_ENUM)) {
                pop_to(vm, args);
                if (named) decref(v_arr(named));
                throw_error(vm, "Error", "Cannot instantiate %s %s",
                            c->flags & C_INTERFACE ? "interface" : c->flags & C_TRAIT ? "trait"
                                                                 : c->flags & C_ENUM ? "enum" : "abstract class",
                            c->name->data);
                goto throw_;
            }
            Obj *o = obj_new(vm, c);
            Value ov = v_obj(o);
            if (c->ctor) {
                bool ok = invoke(vm, c->ctor, ov, c, args, argc, named, NULL, &r);
                if (named) decref(v_arr(named));
                if (!ok) {
                    decref(ov);
                    goto throw_;
                }
                decref(r);
            } else {
                pop_to(vm, args);
                if (named) decref(v_arr(named));
            }
            PUSH(ov);
            break;
        }
        case OP_RET:
            fr->ret = POP();
            if (fr->ret.t == T_REF) {
                Value c = copy_val(fr->ret);
                decref(fr->ret);
                fr->ret = c;
            }
            return 0;
        case OP_RET_NULL: fr->ret = v_null(); return 0;
        case OP_RECV_DEF: {
            int i = code[pc++];
            int t = code[pc++];
            if (L[i].t != T_UNDEF) pc = t;
            break;
        }
        case OP_CLOSURE: {
            Func *fn = K[code[pc++]].p;
            int n = code[pc++];
            Value th = (fn->flags & F_STATIC) ? v_undef() : fr->this_v;
            Obj *o = closure_new(vm, fn, th, f->scope);
            for (int i = n - 1; i >= 0; i--) o->uses[i] = POP();
            PUSH(v_obj(o));
            break;
        }
        case OP_MKCLOSURE:
            a = POP();
            r = closure_from_callable(vm, a);
            decref(a);
            if (vm->exception.t != T_UNDEF) goto throw_;
            PUSH(r);
            break;
        case OP_ITER_INIT: {
            int slot = code[pc++];
            a = POP();
            Iter *it;
            bool ok = iter_init(vm, a, &it);
            decref(a);
            if (!ok) goto throw_;
            Value old = L[slot];
            L[slot] = (Value){.t = T_ITER, .it = it};
            decref(old);
            break;
        }
        case OP_ITER_INIT_REF: {
            int slot = code[pc++], n = code[pc++];
            Iter *it = NULL;
            if (vm->reg && slot_target(vm->reg)->t == T_OBJ) {
                Value ov = copy_val(*vm->reg);
                bool ok = iter_init(vm, ov, &it);
                decref(ov);
                if (!ok) {
                    for (int i = 0; i < n; i++) decref(POP());
                    goto throw_;
                }
            } else {
                it = xcalloc(1, sizeof(Iter));
                it->kind = 1;
                it->subject = v_null();
                if (vm->reg) {
                    Value *t = slot_target(vm->reg);
                    if (t->t != T_ARR)
                        php_warning(vm, "foreach() argument must be of type array|object, %s given", type_name(*t));
                    it->ref = make_ref(vm->reg).r;
                } else {
                    Ref *rr = xmalloc(sizeof(Ref));
                    rr->rc = 1;
                    rr->v = lv_special_get(vm);
                    lv_special_clear(vm);
                    it->ref = rr;
                }
            }
            for (int i = 0; i < n; i++) decref(POP());
            Value old = L[slot];
            L[slot] = (Value){.t = T_ITER, .it = it};
            decref(old);
            break;
        }
        case OP_ITER_NEXT: {
            int slot = code[pc++], t = code[pc++], fl = code[pc++];
            Iter *it = L[slot].it;
            int st = iter_next(vm, it, fl & 1);
            if (st < 0) goto throw_;
            if (!st) {
                pc = t;
                break;
            }
            if ((fl & 2) && it->kind != 1) {
                Value *vp = (fl & 1) ? &vm->sp[-2] : &vm->sp[-1];
                if (vp->t != T_REF) {
                    Value tmp = *vp;
                    *vp = make_ref(&tmp);
                    decref(tmp);
                }
            }
            break;
        }
        case OP_ITER_FREE: {
            int slot = code[pc++];
            Value old = L[slot];
            L[slot] = v_undef();
            decref(old);
            break;
        }
        case OP_THROW: {
            a = POP();
            Value d = deref(a);
            if (d.t != T_OBJ || !class_is(d.o->cls, vm->throwable)) {
                decref(a);
                throw_error(vm, "Error", "Can only throw objects");
                goto throw_;
            }
            vm_throw(vm, copy_val(d));
            decref(a);
            goto throw_;
        }
        case OP_CATCH: {
            int k = code[pc++], slot = code[pc++], t = code[pc++];
            Class *c = class_find(vm, K[k].s, false);
            if (c && !vm->exiting && instance_of(vm->exception, c)) {
                Value e = vm->exception;
                vm->exception = v_undef();
                if (slot >= 0) assign_slot(&L[slot], e);
                else decref(e);
            } else
                pc = t;
            break;
        }
        case OP_RETHROW: goto throw_;
        case OP_FIN_CLEAR: assign_slot(&L[code[pc++]], v_int(0)); break;
        case OP_FIN_EXC: {
            int st = code[pc++], val = code[pc++];
            assign_slot(&L[st], v_int(1));
            assign_slot(&L[val], vm->exception);
            vm->exception = v_undef();
            break;
        }
        case OP_FIN_RET: {
            int st = code[pc++], val = code[pc++];
            assign_slot(&L[st], v_int(2));
            assign_slot(&L[val], POP());
            break;
        }
        case OP_FIN_END: {
            int st = code[pc++], val = code[pc++], ost = code[pc++], oval = code[pc++], ot = code[pc++];
            int64_t state = L[st].t == T_INT ? L[st].i : 0;
            if (state == 1) {
                vm_throw(vm, L[val]);
                L[val] = v_undef();
                L[st] = v_int(0);
                goto throw_;
            }
            if (state == 2) {
                Value v = L[val];
                L[val] = v_undef();
                L[st] = v_int(0);
                if (ost >= 0) {
                    assign_slot(&L[ost], v_int(2));
                    assign_slot(&L[oval], v);
                    pc = ot;
                    break;
                }
                fr->ret = v;
                return 0;
            }
            break;
        }
        case OP_GLOBAL: {
            int slot = code[pc++];
            Str *name = K[code[pc++]].s;
            Frame *mf = vm->main_frame;
            Value *g = NULL;
            if (mf)
                for (int i = 0; i < mf->fn->nlocals; i++)
                    if (str_eq(mf->fn->local_names[i], name)) {
                        g = &mf->locals[i];
                        break;
                    }
            if (!g) g = arr_lookup_or_add(vm->globals_extra, v_str(name), NULL);
            if (g == &L[slot]) break;
            Value rv = make_ref(g);
            Value old = L[slot];
            L[slot] = rv;
            decref(old);
            break;
        }
        case OP_STATIC_BIND: {
            int slot = code[pc++], idx = code[pc++], t = code[pc++];
            if (f->statics[idx]) {
                f->statics[idx]->rc++;
                Value old = L[slot];
                L[slot] = (Value){.t = T_REF, .r = f->statics[idx]};
                decref(old);
                pc = t;
            }
            break;
        }
        case OP_STATIC_INIT: {
            int slot = code[pc++], idx = code[pc++];
            Ref *rf = xmalloc(sizeof(Ref));
            rf->rc = 2;
            rf->v = POP();
            f->statics[idx] = rf;
            Value old = L[slot];
            L[slot] = (Value){.t = T_REF, .r = rf};
            decref(old);
            break;
        }
        case OP_ISSET: {
            a = POP();
            Value d = deref(a);
            PUSH(v_bool(d.t != T_NULL && d.t != T_UNDEF));
            decref(a);
            break;
        }
        case OP_EMPTY: a = POP(); PUSH(v_bool(!to_bool(a))); decref(a); break;
        case OP_CLONE: {
            a = POP();
            Value d = deref(a);
            if (d.t != T_OBJ) {
                decref(a);
                throw_error(vm, "Error", "__clone method called on non-object");
                goto throw_;
            }
            r = clone_obj(vm, d.o);
            decref(a);
            PUSH(r);
            if (vm->exception.t != T_UNDEF) goto throw_;
            break;
        }
        case OP_EXIT: {
            a = POP();
            Value d = deref(a);
            if (d.t == T_STR) out_str(vm, d.s);
            else if (d.t == T_INT) vm->exit_code = (int)d.i;
            decref(a);
            vm->exiting = true;
            throw_error(vm, "Exception", "exit");
            goto throw_;
        }
        case OP_INCLUDE: {
            int kind = code[pc++];
            a = POP();
            Str *path = vm_to_str(vm, a);
            decref(a);
            r = php_include(vm, path, kind == 2 || kind == 4, kind >= 3);
            decref(v_str(path));
            if (vm->exception.t != T_UNDEF) goto throw_;
            PUSH(r);
            break;
        }
        case OP_MATCH_ERR: {
            a = POP();
            Buf bb = {0};
            Value d = deref(a);
            if (d.t == T_STR || d.t == T_INT || d.t == T_FLOAT || d.t == T_BOOL || d.t == T_NULL) {
                buf_puts(&bb, "Unhandled match case ");
                var_export(vm, &bb, d, 0);
            } else
                buf_printf(&bb, "Unhandled match case of type %s", type_name(d));
            decref(a);
            vm_throw(vm, make_exception(vm, "UnhandledMatchError", buf_str(&bb)));
            goto throw_;
        }
        case OP_SILENCE:
            if (code[pc++]) vm->silence++;
            else if (vm->silence) vm->silence--;
            break;
        case OP_ISSET_PROP: {
            Str *name = K[code[pc++]].s;
            a = POP();
            Value o = deref(a);
            r = v_null();
            if (o.t == T_OBJ) {
                Value *p = arr_get_str(o.o->props, name);
                if (p && p->t != T_UNDEF) r = deref(*p).t == T_NULL ? v_null() : v_bool(true);
                else if (o.o->cls->isset_m) {
                    Value arg = v_str(name), res;
                    if (vm_call_func(vm, o.o->cls->isset_m, o, o.o->cls, 1, &arg, &res, NULL)) {
                        if (to_bool(res)) r = v_bool(true);
                        decref(res);
                    }
                }
            }
            decref(a);
            PUSH(r);
            if (vm->exception.t != T_UNDEF) goto throw_;
            break;
        }
        case OP_TOFLOAT:
            if (vm->sp[-1].t == T_INT) vm->sp[-1] = v_float((double)vm->sp[-1].i);
            break;
        case OP_COERCE_F: {
            Value *t = L + code[pc++];
            if (t->t == T_REF) t = &t->r->v;
            if (t->t == T_INT) *t = v_float((double)t->i);
            break;
        }
        case OP_DEFINE: {
            Str *name = K[code[pc++]].s;
            int kind = code[pc++];
            a = POP();
            if (kind == 1000) {
                if (arr_get_str(vm->constants, name)) {
                    php_warning(vm, "Constant %s already defined", name->data);
                    decref(a);
                } else
                    arr_set_str(vm->constants, name, a);
                break;
            }
            Class *c = f->scope;
            if (kind == 0) arr_set_str(c->consts, name, a);
            else if (kind == 1) arr_set_str(c->defaults, name, a);
            else if (kind == 4) {
                Ref *rf = xmalloc(sizeof(Ref));
                rf->rc = 1;
                rf->v = a;
                arr_set_str(c->sprops, name, (Value){.t = T_REF, .r = rf});
            } else if (kind == 3) {
                Obj *o = xcalloc(1, sizeof(Obj));
                o->rc = 1;
                o->id = obj_id_new(vm);
                o->cls = c;
                o->props = arr_new(2);
                o->bound_this = v_undef();
                name->rc++;
                arr_set_cs(o->props, "name", v_str(name));
                if (c->backed) arr_set_cs(o->props, "value", a);
                else decref(a);
                if (!c->cases) c->cases = arr_new(4);
                arr_set_str(c->cases, name, v_obj(o));
                o->rc++;
                arr_set_str(c->consts, name, v_obj(o));
            }
            break;
        }
        case OP_YIELD: {
            int haskey = code[pc++];
            Gen *g = fr->gen;
            if (!g) {
                throw_error(vm, "Error", "Cannot yield outside a generator");
                goto throw_;
            }
            Value key;
            if (haskey) {
                key = POP();
                Value kd = deref(key);
                if (kd.t == T_INT && kd.i >= g->auto_key) g->auto_key = kd.i + 1;
            } else
                key = v_int(g->auto_key++);
            Value v = POP();
            decref(g->key);
            decref(g->val);
            g->key = key;
            g->val = copy_val(v);
            decref(v);
            goto suspend;
        }
        case OP_YIELD_FROM: {
            Gen *g = fr->gen;
            if (!g) {
                throw_error(vm, "Error", "Cannot use \"yield from\" outside a generator");
                goto throw_;
            }
            if (g->delegate.t == T_UNDEF) {
                a = POP();
                Value d = deref(a);
                if (d.t == T_ARR || (d.t == T_OBJ && d.o->cls == vm->generator_class)) {
                    g->delegate = copy_val(d);
                    g->dpos = 0;
                    decref(a);
                } else {
                    decref(a);
                    throw_error(vm, "Error", "Can use \"yield from\" only with arrays and Traversables");
                    goto throw_;
                }
            }
            Value d = g->delegate;
            if (d.t == T_ARR) {
                uint32_t i = arr_next_live(d.a, g->dpos);
                if (i < d.a->used) {
                    g->dpos = i + 1;
                    decref(g->key);
                    decref(g->val);
                    g->key = arr_key_at(d.a, i);
                    g->val = copy_val(d.a->b[i].v);
                    pc = ipc;
                    goto suspend;
                }
                decref(g->delegate);
                g->delegate = v_undef();
                PUSH(v_null());
                break;
            }
            Gen *in = d.o->native;
            bool ok = g->dpos == 0 ? gen_ensure_started(vm, in) : gen_resume(vm, in, true);
            g->dpos = 1;
            if (!ok) {
                decref(g->delegate);
                g->delegate = v_undef();
                goto throw_;
            }
            if (!in->finished) {
                decref(g->key);
                decref(g->val);
                g->key = copy_val(in->key);
                g->val = copy_val(in->val);
                pc = ipc;
                goto suspend;
            }
            r = copy_val(in->retval);
            decref(g->delegate);
            g->delegate = v_undef();
            PUSH(r);
            break;
        }
        suspend: {
            Gen *g = fr->gen;
            int n = (int)(vm->sp - L);
            g->saved = xmalloc(sizeof(Value) * (n + 1));
            memcpy(g->saved, L, sizeof(Value) * n);
            g->nsaved = n;
            g->pc = pc;
            vm->sp = L;
            return 2;
        }
        case OP_FUNC_ARGS: {
            Arr *out = arr_new(fr->argc);
            int fixed = f->flags & F_VARIADIC ? f->nparams - 1 : f->nparams;
            for (int i = 0; i < fr->argc && i < fixed; i++) arr_push(out, copy_val(L[i]));
            for (int i = 0; i < fr->nextra; i++) arr_push(out, copy_val(fr->extra[i]));
            if ((f->flags & F_VARIADIC) && L[f->nparams - 1].t == T_ARR)
                ARR_FOREACH(L[f->nparams - 1].a, i, bk) arr_push(out, copy_val(bk->v));
            PUSH(v_arr(out));
            break;
        }
        case OP_FUNC_NUM_ARGS: PUSH(v_int(fr->argc)); break;
        case OP_CALLED_CLASS: {
            Class *c = fr->called ? fr->called : f->scope;
            if (c) PUSH(v_str((c->name->rc++, c->name)));
            else PUSH(v_bool(false));
            break;
        }
        case OP_COMPACT: {
            int n = code[pc++];
            Arr *out = arr_new(n);
            compact_vars(vm, fr, vm->sp - n, n, out);
            for (int i = 0; i < n; i++) decref(POP());
            PUSH(v_arr(out));
            break;
        }
        case OP_EXTRACT: {
            a = POP();
            Value d = deref(a);
            int64_t count = 0;
            if (d.t == T_ARR) {
                ARR_FOREACH(d.a, i, bk) {
                    if (!bk->key) continue;
                    Value *v = var_by_name(vm, fr, bk->key, true);
                    if (v) {
                        assign_slot(v, copy_val(bk->v));
                        count++;
                    }
                }
            }
            decref(a);
            PUSH(v_int(count));
            break;
        }
        case OP_GET_DEFINED_VARS: {
            Arr *out = arr_new(f->nlocals);
            for (int i = 0; i < f->nlocals; i++) {
                if (f->local_names[i]->data[0] == 1) continue;
                Value d = deref(L[i]);
                if (d.t == T_UNDEF || d.t == T_ITER) continue;
                arr_set_str(out, f->local_names[i], copy_val(d));
            }
            PUSH(v_arr(out));
            break;
        }
        default: php_fatal(vm, "bad opcode %d", op);
        }
        continue;
    throw_:
        vm->lvk = 0;
        if (vm->exception.t == T_UNDEF) throw_error(vm, "Error", "unknown error");
        if (vm->exiting) return 1;
        {
            bool found = false;
            for (int i = 0; i < f->nhandlers; i++) {
                Handler *h = &f->handlers[i];
                if (ipc >= h->start && ipc < h->end) {
                    pop_to(vm, L + f->nlocals);
                    pc = h->target;
                    found = true;
                    break;
                }
            }
            if (!found) return 1;
        }
    }
}

// --- entry points -------------------------------------------------------------------------------

Func *native_func(const char *name, NativeFn fn) {
    Func *f = xcalloc(1, sizeof(Func));
    f->name = str_intern(name);
    f->native = fn;
    return f;
}

void define_const(VM *vm, const char *name, Value v) { arr_set_cs(vm->constants, name, v); }

VM *vm_new(void) {
    VM *vm = xcalloc(1, sizeof(VM));
    g_vm = vm;
    vm->stack = xmalloc(sizeof(Value) * STACK_VALUES);
    vm->sp = vm->stack;
    vm->stack_end = vm->stack + STACK_VALUES;
    vm->exception = v_undef();
    vm->functions = arr_new(512);
    vm->classes = arr_new(64);
    vm->constants = arr_new(128);
    vm->globals_extra = arr_new(8);
    vm->shutdown = arr_new(4);
    vm->included = arr_new(4);
    vm->lv_base = vm->lv_key = v_undef();
    vm->lvtmp = v_undef();
    register_natives(vm);
    return vm;
}

void report_uncaught(VM *vm) {
    Value e = vm->exception;
    vm->exception = v_undef();
    Obj *o = e.o;
    Value *msg = arr_get_cs(o->props, "message");
    Value *file = arr_get_cs(o->props, "file");
    Value *line = arr_get_cs(o->props, "line");
    Str *ms = msg ? to_str(*msg) : str_c("");
    Str *fs = file ? to_str(*file) : str_c(vm->script);
    int64_t ln = line ? to_int(*line) : 0;
    Str *tr = throwable_trace(o);
    out_printf(vm, "\nFatal error: Uncaught %s: %s in %s:%lld\nStack trace:\n%s\n  thrown in %s on line %lld\n",
               o->cls->name->data, ms->data, fs->data, (long long)ln, tr->data, fs->data, (long long)ln);
    decref(v_str(tr));
    decref(v_str(ms));
    decref(v_str(fs));
    decref(e);
    vm->exit_code = 255;
}

static void run_shutdown(VM *vm) {
    Value *fns = arr_get_cs(vm->shutdown, "\x01shutdown");
    if (!fns || fns->t != T_ARR) return;
    for (uint32_t i = 0; i < fns->a->used; i++) {
        Bucket *bk = &fns->a->b[i];
        if (bk->v.t == T_UNDEF) continue;
        Value r;
        if (vm_call(vm, bk->v, 0, NULL, &r)) decref(r);
        else if (vm->exiting) {
            decref(vm->exception);
            vm->exception = v_undef();
            vm->exiting = false;
            break;
        } else if (vm->exception.t != T_UNDEF)
            report_uncaught(vm);
    }
}

int vm_run_main(VM *vm, Func *main) {
    vm->main = main;
    Value *locals = vm->sp;
    for (int i = 0; i < main->nlocals; i++) {
        // predefined globals ($argv, $argc, $_SERVER) move into the script's own slots
        Value *g = arr_get_str(vm->globals_extra, main->local_names[i]);
        PUSH(g ? copy_val(*g) : v_undef());
    }
    Frame fr = {0};
    fr.fn = main;
    fr.locals = locals;
    fr.this_v = v_undef();
    vm->main_frame = &fr;
    vm->frame = &fr;
    int st = run(vm, &fr);
    if (st == 1) {
        if (vm->exiting) {
            decref(vm->exception);
            vm->exception = v_undef();
        } else
            report_uncaught(vm);
    } else
        decref(fr.ret);
    vm->exiting = false;
    run_shutdown(vm);
    // global variables go away last-defined first, running destructors
    for (int i = main->nlocals; i-- > 0;) {
        Value v = locals[i];
        locals[i] = v_undef();
        decref(v);
        if (vm->exception.t != T_UNDEF) report_uncaught(vm);
    }
    while (vm->nob) {
        OutBuf b = vm->ob[--vm->nob];
        out_write(vm, b.s, b.len);
        free(b.s);
    }
    out_flush(vm);
    return vm->exit_code;
}

// runs another file in its own scope (include/require)
Value php_include(VM *vm, Str *path, bool once, bool require) {
    char *full = realpath(path->data, NULL);
    const char *p = full ? full : path->data;
    if (once && arr_get_cs(vm->included, p)) {
        free(full);
        return v_bool(true);
    }
    FILE *fp = fopen(path->data, "rb");
    if (!fp) {
        free(full);
        const char *what = require ? "require" : "include";
        php_warning(vm, "%s(%s): Failed to open stream: No such file or directory", what, path->data);
        if (require) throw_error(vm, "Error", "Failed opening required '%s'", path->data);
        return v_bool(false);
    }
    Buf b = {0};
    char tmp[8192];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), fp)) > 0) buf_put(&b, tmp, n);
    fclose(fp);
    arr_set_cs(vm->included, p, v_bool(true));
    char *err = NULL;
    char *fname = strdup(p);
    free(full);
    Node *prog = parse_program(b.s ? b.s : "", b.len, fname, &err);
    free(b.s);
    if (!prog) {
        out_printf(vm, "%s\n", err);
        throw_error(vm, "ParseError", "%s", err);
        return v_bool(false);
    }
    Func *fn = compile_program(vm, prog, fname, &err);
    if (!fn) {
        out_printf(vm, "%s\n", err);
        throw_error(vm, "Error", "%s", err);
        return v_bool(false);
    }
    Value r;
    if (!invoke(vm, fn, v_undef(), NULL, vm->sp, 0, NULL, NULL, &r)) return v_null();
    if (r.t == T_NULL) return v_int(1);
    return r;
}
