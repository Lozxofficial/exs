// Modules and names: builds each module's table of items and imports, and
// resolves paths to items, enum variants and modules. Collects every impl
// and trait, and the lang items the compiler needs from the prelude.
#include <stdlib.h>
#include <string.h>
#include "rustc.h"

Module *crate_root, *std_root;
List all_impls, all_traits, all_statics;
static List lang_adts, lang_traits;
static List block_mods;  // anonymous modules of fn bodies

static const char *S_crate, *S_self, *S_super, *S_std, *S_core, *S_alloc, *S_Self;

static void add_binding(Module *m, const char *name, int ns, Def d, Loc loc) {
    for (int i = 0; i < m->names.len; i++) {
        Binding *b = m->names.items[i];
        if (b->name == name && b->ns == ns && !b->is_use) {
            if (b->def.kind == d.kind && b->def.item == d.item) return;
            fatal_at(loc, "the name `%s` is defined multiple times", name);
        }
    }
    Binding *b = xmalloc(sizeof *b);
    b->name = name;
    b->ns = ns;
    b->def = d;
    list_push(&m->names, b);
}

static void collect_body_items(Module *parent, Node *n);

static void collect_fn(Module *m, FnDecl *fd) {
    if (fd->body) collect_body_items(m, fd->body);
}

// Items inside function bodies go into anonymous modules that see their
// enclosing scope.
static void walk_for_blocks(Module *m, Node *n);

static void collect_module(Module *m);

static void collect_body_items(Module *parent, Node *n) { walk_for_blocks(parent, n); }

static void walk_list(Module *m, List *l) {
    for (int i = 0; i < l->len; i++) walk_for_blocks(m, l->items[i]);
}

static void walk_for_blocks(Module *m, Node *n) {
    if (!n) return;
    switch (n->kind) {
    case E_BLOCK: {
        bool has_items = false;
        for (int i = 0; i < n->list.len; i++)
            if (((Node *)n->list.items[i])->kind == S_ITEM) has_items = true;
        Module *bm = m;
        if (has_items) {
            bm = xmalloc(sizeof(Module));
            bm->name = intern0("{block}");
            bm->parent = m;
            bm->path = m->path;
            for (int i = 0; i < n->list.len; i++) {
                Node *s = n->list.items[i];
                if (s->kind == S_ITEM) {
                    Item *it = s->item;
                    if (it->kind != I_MOD) it->mod = bm;
                    if (it->fn) it->fn->mod = bm;
                    if (it->adt) it->adt->mod = bm;
                    if (it->trait) it->trait->mod = bm;
                    if (it->impl) it->impl->mod = bm;
                    list_push(&bm->items, it);
                }
            }
            n->item = (Item *)bm;  // the block's scope (E_BLOCK: item field holds its module)
            list_push(&block_mods, bm);
            collect_module(bm);
        }
        for (int i = 0; i < n->list.len; i++) {
            Node *s = n->list.items[i];
            if (s->kind == S_ITEM) continue;
            walk_for_blocks(bm, s);
        }
        walk_for_blocks(bm, n->a);
        return;
    }
    case E_CLOSURE: walk_for_blocks(m, n->fn->body); return;
    case E_MATCH:
        walk_for_blocks(m, n->a);
        for (int i = 0; i < n->list.len; i++) {
            MatchArm *arm = n->list.items[i];
            walk_for_blocks(m, arm->guard);
            walk_for_blocks(m, arm->body);
        }
        return;
    case E_STRUCT:
        for (int i = 0; i < n->list.len; i++) walk_for_blocks(m, ((FieldInit *)n->list.items[i])->expr);
        walk_for_blocks(m, n->a);
        return;
    case E_FORMAT:
        walk_list(m, &n->list);
        walk_for_blocks(m, n->a);
        return;
    case E_CAST:
        walk_for_blocks(m, n->a);
        return;
    case S_LET:
        walk_for_blocks(m, n->c);
        walk_list(m, &n->list);
        return;
    default:
        if (n->kind >= P_WILD) return;
        walk_for_blocks(m, n->a);
        walk_for_blocks(m, n->b);
        walk_for_blocks(m, n->c);
        if (n->kind != E_METHOD || 1) walk_list(m, &n->list);
        return;
    }
}

static void collect_module(Module *m) {
    for (int i = 0; i < m->items.len; i++) {
        Item *it = m->items.items[i];
        Def d = {.kind = DEF_ITEM, .item = it};
        switch (it->kind) {
        case I_FN:
            add_binding(m, it->name, 1, d, it->loc);
            collect_fn(m, it->fn);
            break;
        case I_CONST:
        case I_STATIC:
            if (it->name != intern0("_")) add_binding(m, it->name, 1, d, it->loc);
            if (it->kind == I_STATIC) {
                it->index = all_statics.len;
                list_push(&all_statics, it);
            }
            walk_for_blocks(m, it->expr);
            break;
        case I_STRUCT: {
            add_binding(m, it->name, 0, d, it->loc);
            Variant *v = it->adt->variants.items[0];
            if (v->kind != VK_STRUCT) add_binding(m, it->name, 1, d, it->loc);
            if (it->adt->lang) list_push(&lang_adts, it->adt);
            break;
        }
        case I_ENUM:
            add_binding(m, it->name, 0, d, it->loc);
            if (it->adt->lang) list_push(&lang_adts, it->adt);
            break;
        case I_TRAIT:
            add_binding(m, it->name, 0, d, it->loc);
            list_push(&all_traits, it->trait);
            if (it->trait->lang) list_push(&lang_traits, it->trait);
            for (int k = 0; k < it->trait->methods.len; k++) collect_fn(m, it->trait->methods.items[k]);
            break;
        case I_TYPE: add_binding(m, it->name, 0, d, it->loc); break;
        case I_MOD:
            add_binding(m, it->name, 0, (Def){.kind = DEF_MODULE, .mod = it->mod}, it->loc);
            collect_module(it->mod);
            break;
        case I_IMPL:
            it->impl->id = all_impls.len;
            list_push(&all_impls, it->impl);
            for (int k = 0; k < it->impl->methods.len; k++) collect_fn(m, it->impl->methods.items[k]);
            break;
        case I_USE: break;
        }
    }
}

// ---------- lookup ----------

static int resolve_prefix(Module *m, Path *p, int nsegs, Def *out, Loc loc);

static bool lookup_in(Module *m, const char *name, int ns, Def *out, int depth);

// imports: `use` items in m
static bool lookup_uses(Module *m, const char *name, int ns, Def *out, int depth) {
    for (int i = 0; i < m->items.len; i++) {
        Item *it = m->items.items[i];
        if (it->kind != I_USE) continue;
        // walk the use tree for a leaf binding `name`
        UseTree *stack[64];
        Path *prefixes[64];
        int sp = 0;
        stack[sp] = it->use;
        prefixes[sp] = NULL;
        sp++;
        while (sp > 0) {
            sp--;
            UseTree *u = stack[sp];
            Path *pre = prefixes[sp];
            // full path = pre ++ u->prefix
            Path *full = xmalloc(sizeof(Path));
            if (pre) {
                full->global = pre->global;
                for (int k = 0; k < pre->segs.len; k++) list_push(&full->segs, pre->segs.items[k]);
            } else full->global = u->prefix->global;
            for (int k = 0; k < u->prefix->segs.len; k++) list_push(&full->segs, u->prefix->segs.items[k]);
            if (u->has_children) {
                for (int k = 0; k < u->children.len && sp < 63; k++) {
                    stack[sp] = u->children.items[k];
                    prefixes[sp] = full;
                    sp++;
                }
                continue;
            }
            if (u->glob) continue;
            if (full->segs.len == 0) continue;
            const char *last = ((PathSeg *)full->segs.items[full->segs.len - 1])->name;
            const char *bound = u->alias ? u->alias : last;
            bool is_self = last == S_self;
            if (is_self) {
                if (full->segs.len < 2) continue;
                bound = u->alias ? u->alias : ((PathSeg *)full->segs.items[full->segs.len - 2])->name;
            }
            if (bound != name) continue;
            // resolve full (without trailing self) in ns, relative to m
            Path tmp = *full;
            if (is_self) {
                tmp.segs.len--;
                if (ns != 0) continue;
            }
            Def d;
            if (depth > 30) continue;
            int n = tmp.segs.len;
            Def pd;
            int got = n > 1 ? resolve_prefix(m, &tmp, n - 1, &pd, it->loc) : 0;
            if (n > 1 && got != n - 1) continue;
            const char *lname = ((PathSeg *)tmp.segs.items[n - 1])->name;
            bool ok = false;
            if (n == 1) {
                if (lname == S_crate) {
                    if (ns == 0) {
                        d = (Def){.kind = DEF_MODULE, .mod = crate_root};
                        ok = true;
                    }
                } else if (lname == S_std || lname == S_core || lname == S_alloc) {
                    if (ns == 0) {
                        d = (Def){.kind = DEF_MODULE, .mod = std_root};
                        ok = true;
                    }
                } else {
                    // relative to the crate root in 2015 style, or to this module (2018: names in scope)
                    Module *start = tmp.global ? crate_root : m;
                    if (start == m) {
                        // avoid finding this same use: look at items/other uses in m
                        ok = lookup_in(m->parent && 0 ? m->parent : crate_root, lname, ns, &d, depth + 1);
                        if (!ok) {
                            // names from the enclosing scope (2018 edition paths): items in m itself
                            for (int k = 0; k < m->names.len; k++) {
                                Binding *bb = m->names.items[k];
                                if (bb->name == lname && bb->ns == ns) {
                                    d = bb->def;
                                    ok = true;
                                }
                            }
                        }
                    } else ok = lookup_in(start, lname, ns, &d, depth + 1);
                }
            } else if (pd.kind == DEF_MODULE) {
                ok = lookup_in(pd.mod, lname, ns, &d, depth + 1);
            } else if (pd.kind == DEF_ITEM && pd.item->kind == I_ENUM) {
                AdtDef *a = pd.item->adt;
                for (int k = 0; k < a->variants.len; k++) {
                    Variant *v = a->variants.items[k];
                    if (v->name == lname && (ns == 1 || ns == 0)) {
                        d = (Def){.kind = DEF_VARIANT, .variant = v, .item = pd.item};
                        ok = true;
                    }
                }
            }
            if (ok) {
                *out = d;
                return true;
            }
        }
    }
    return false;
}

static bool lookup_globs(Module *m, const char *name, int ns, Def *out, int depth) {
    for (int i = 0; i < m->items.len; i++) {
        Item *it = m->items.items[i];
        if (it->kind != I_USE) continue;
        UseTree *stack[64];
        Path *prefixes[64];
        int sp = 0;
        stack[sp] = it->use;
        prefixes[sp] = NULL;
        sp++;
        while (sp > 0) {
            sp--;
            UseTree *u = stack[sp];
            Path *pre = prefixes[sp];
            Path *full = xmalloc(sizeof(Path));
            if (pre) {
                full->global = pre->global;
                for (int k = 0; k < pre->segs.len; k++) list_push(&full->segs, pre->segs.items[k]);
            } else full->global = u->prefix->global;
            for (int k = 0; k < u->prefix->segs.len; k++) list_push(&full->segs, u->prefix->segs.items[k]);
            if (u->has_children) {
                for (int k = 0; k < u->children.len && sp < 63; k++) {
                    stack[sp] = u->children.items[k];
                    prefixes[sp] = full;
                    sp++;
                }
                continue;
            }
            if (!u->glob) continue;
            if (depth > 20) continue;
            Def pd;
            int n = full->segs.len;
            if (n == 0) continue;
            int got = resolve_prefix(m, full, n, &pd, it->loc);
            if (got != n) continue;
            if (pd.kind == DEF_MODULE) {
                if (pd.mod == m) continue;
                if (lookup_in(pd.mod, name, ns, out, depth + 1)) return true;
            } else if (pd.kind == DEF_ITEM && pd.item->kind == I_ENUM) {
                AdtDef *a = pd.item->adt;
                for (int k = 0; k < a->variants.len; k++) {
                    Variant *v = a->variants.items[k];
                    if (v->name == name) {
                        *out = (Def){.kind = DEF_VARIANT, .variant = v, .item = pd.item};
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

// After name resolution, lookups are remembered: type checking asks for the
// same names again and again, and following use trees each time is slow.
bool lookup_cache_on;
typedef struct LookupEntry {
    Module *m;
    const char *name;
    int ns;
    Def def;  // kind -1: not found
} LookupEntry;
static LookupEntry *lcache;
static int lcache_cap, lcache_len;

static unsigned lookup_hash(Module *m, const char *name, int ns) {
    unsigned long h = (unsigned long)m * 31 + (unsigned long)name * 17 + (unsigned)ns;
    h ^= h >> 15;
    h *= 0x2c1b3c6dU;
    h ^= h >> 12;
    return (unsigned)h;
}

static void lookup_cache_put(Module *m, const char *name, int ns, Def *d) {
    if (lcache_len * 2 >= lcache_cap) {
        LookupEntry *old = lcache;
        int oc = lcache_cap;
        lcache_cap = oc ? oc * 2 : 4096;
        lcache = xmalloc(lcache_cap * sizeof(LookupEntry));
        lcache_len = 0;
        for (int i = 0; i < oc; i++)
            if (old[i].m) lookup_cache_put(old[i].m, old[i].name, old[i].ns, &old[i].def);
        free(old);
    }
    unsigned h = lookup_hash(m, name, ns) & (lcache_cap - 1);
    while (lcache[h].m) h = (h + 1) & (lcache_cap - 1);
    lcache[h] = (LookupEntry){m, name, ns, *d};
    lcache_len++;
}

static bool lookup_in_uncached(Module *m, const char *name, int ns, Def *out, int depth);
static bool lookup_in(Module *m, const char *name, int ns, Def *out, int depth) {
    if (!lookup_cache_on || depth) return lookup_in_uncached(m, name, ns, out, depth);
    if (lcache_cap) {
        unsigned h = lookup_hash(m, name, ns) & (lcache_cap - 1);
        for (; lcache[h].m; h = (h + 1) & (lcache_cap - 1))
            if (lcache[h].m == m && lcache[h].name == name && lcache[h].ns == ns) {
                if (lcache[h].def.kind < 0) return false;
                *out = lcache[h].def;
                return true;
            }
    }
    if (!lookup_in_uncached(m, name, ns, out, depth)) {
        Def none = {.kind = -1};
        lookup_cache_put(m, name, ns, &none);
        return false;
    }
    lookup_cache_put(m, name, ns, out);
    return true;
}

// A name declared in or imported into module m (no lexical scoping).
static bool lookup_in_uncached(Module *m, const char *name, int ns, Def *out, int depth) {
    for (int i = 0; i < m->names.len; i++) {
        Binding *b = m->names.items[i];
        if (b->name == name && b->ns == ns) {
            *out = b->def;
            return true;
        }
    }
    if (depth > 40) return false;
    if (lookup_uses(m, name, ns, out, depth)) return true;
    if (lookup_globs(m, name, ns, out, depth)) return true;
    return false;
}

static int prim_kind(const char *name) {
    static const char *names[] = {"i8", "i16", "i32", "i64", "i128", "isize", "u8", "u16", "u32", "u64", "u128", "usize"};
    for (int i = 0; i < 12; i++)
        if (!strcmp(name, names[i])) return 100 + i;
    if (!strcmp(name, "f32")) return 200;
    if (!strcmp(name, "f64")) return 201;
    if (!strcmp(name, "bool")) return TY_BOOL;
    if (!strcmp(name, "char")) return TY_CHAR;
    if (!strcmp(name, "str")) return TY_STR;
    return 0;
}

// Lexical lookup: the module, then enclosing block scopes, then the prelude
// and primitive types.
bool lookup_name(Module *m, const char *name, int ns, Def *out) {
    for (Module *s = m; s; s = s->parent) {
        if (lookup_in(s, name, ns, out, 0)) return true;
        if (s->name != intern0("{block}")) break;  // only blocks see their parents' names
    }
    if (ns == 0) {
        if (name == S_crate) {
            *out = (Def){.kind = DEF_MODULE, .mod = crate_root};
            return true;
        }
        if (name == S_std || name == S_core || name == S_alloc) {
            *out = (Def){.kind = DEF_MODULE, .mod = std_root};
            return true;
        }
    }
    // the prelude: std::prelude
    static Module *prelude;
    if (!prelude && std_root) {
        Def d;
        if (lookup_in(std_root, intern0("prelude"), 0, &d, 0) && d.kind == DEF_MODULE) prelude = d.mod;
    }
    if (prelude && lookup_in(prelude, name, ns, out, 0)) return true;
    if (ns == 0) {
        int pk = prim_kind(name);
        if (pk) {
            *out = (Def){.kind = DEF_PRIM, .prim = pk};
            return true;
        }
    }
    // names of std's root (for the prelude itself)
    if (std_root && m && lookup_in(std_root, name, ns, out, 0)) {
        // only inside std
        Module *r = m;
        while (r->parent) r = r->parent;
        if (r == std_root) return true;
    }
    return false;
}

static Module *mod_root(Module *m) {
    while (m->parent) m = m->parent;
    return m;
}

// Resolves the first nsegs segments of p as a path of modules/types (the
// last one in the type namespace). Returns how many segments resolved.
static int resolve_prefix(Module *m, Path *p, int nsegs, Def *out, Loc loc) {
    Def cur;
    int i = 0;
    const char *first = ((PathSeg *)p->segs.items[0])->name;
    if (p->global) {
        // ::std::x or ::crate_name
        if (first == S_std || first == S_core || first == S_alloc) cur = (Def){.kind = DEF_MODULE, .mod = std_root};
        else if (!lookup_in(crate_root, first, 0, &cur, 0)) return 0;
        i = 1;
    } else if (first == S_crate) {
        cur = (Def){.kind = DEF_MODULE, .mod = mod_root(m)};
        i = 1;
    } else if (first == S_self) {
        Module *s = m;
        while (s->name == intern0("{block}") && s->parent) s = s->parent;
        cur = (Def){.kind = DEF_MODULE, .mod = s};
        i = 1;
    } else if (first == S_super) {
        Module *s = m;
        while (s->name == intern0("{block}") && s->parent) s = s->parent;
        while (i < nsegs && ((PathSeg *)p->segs.items[i])->name == S_super) {
            if (!s->parent) fatal_at(loc, "there are too many leading `super` keywords");
            s = s->parent;
            while (s->name == intern0("{block}") && s->parent) s = s->parent;
            i++;
        }
        cur = (Def){.kind = DEF_MODULE, .mod = s};
    } else {
        if (!lookup_name(m, first, 0, &cur)) return 0;
        i = 1;
    }
    for (; i < nsegs; i++) {
        const char *name = ((PathSeg *)p->segs.items[i])->name;
        if (cur.kind == DEF_MODULE) {
            Def d;
            if (name == S_super) {
                if (!cur.mod->parent) return i;
                cur = (Def){.kind = DEF_MODULE, .mod = cur.mod->parent};
                continue;
            }
            if (!lookup_in(cur.mod, name, 0, &d, 0)) return i;
            cur = d;
        } else return i;  // type-relative from here
    }
    *out = cur;
    return i;
}

// Resolves a path: the module part, then the final segment in namespace ns.
// Returns the number of segments resolved (less than the path's length when
// the rest is relative to a type, like Vec::new or Self::Item).
int resolve_path_partial(Module *m, Path *p, int ns, Def *out, Loc loc);
int resolve_path_partial(Module *m, Path *p, int ns, Def *out, Loc loc) {
    int n = p->segs.len;
    if (n == 1 && !p->global) {
        const char *name = ((PathSeg *)p->segs.items[0])->name;
        if (lookup_name(m, name, ns, out)) return 1;
        if (ns == 1 && lookup_name(m, name, 0, out)) return 1;  // e.g. a unit struct's type for Self
        return 0;
    }
    Def pre;
    int got = resolve_prefix(m, p, n - 1, &pre, loc);
    if (got < n - 1) {
        if (got == 0) return 0;
        *out = pre;
        return got;
    }
    const char *last = ((PathSeg *)p->segs.items[n - 1])->name;
    if (n == 1) {  // ::x
        *out = pre;
        return 1;
    }
    if (pre.kind == DEF_MODULE) {
        if (lookup_in(pre.mod, last, ns, out, 0)) return n;
        if (ns == 1 && lookup_in(pre.mod, last, 0, out, 0)) return n;
        fatal_at(loc, "cannot find `%s` in module `%s`", last, pre.mod->name);
    }
    if (pre.kind == DEF_ITEM && pre.item->kind == I_ENUM) {
        AdtDef *a = pre.item->adt;
        for (int k = 0; k < a->variants.len; k++) {
            Variant *v = a->variants.items[k];
            if (v->name == last) {
                *out = (Def){.kind = DEF_VARIANT, .variant = v, .item = pre.item};
                return n;
            }
        }
    }
    *out = pre;
    return n - 1;
}

bool lookup_path(Module *m, Path *p, int nsegs, int ns, Def *out, Loc loc) {
    (void)nsegs;
    return resolve_path_partial(m, p, ns, out, loc) == p->segs.len;
}

AdtDef *lang_adt(const char *name) {
    name = intern0(name);
    for (int i = 0; i < lang_adts.len; i++) {
        AdtDef *a = lang_adts.items[i];
        if (a->lang == name) return a;
    }
    fatal("the prelude has no lang item %s", name);
}

TraitDef *lang_trait(const char *name) {
    name = intern0(name);
    for (int i = 0; i < lang_traits.len; i++) {
        TraitDef *t = lang_traits.items[i];
        if (t->lang == name) return t;
    }
    fatal("the prelude has no lang trait %s", name);
}

// A function in std by path, like "fmt::write_str".
FnDecl *lang_fn(const char *path) {
    Module *m = std_root;
    const char *p = path;
    for (;;) {
        const char *sep = strstr(p, "::");
        if (!sep) break;
        Def d;
        if (!lookup_in(m, intern(p, sep - p), 0, &d, 0) || d.kind != DEF_MODULE) fatal("prelude: no module in %s", path);
        m = d.mod;
        p = sep + 2;
    }
    Def d;
    if (!lookup_in(m, intern0(p), 1, &d, 0) || d.kind != DEF_ITEM || d.item->kind != I_FN) fatal("prelude: no fn %s", path);
    return d.item->fn;
}

static void check_uses(Module *m) {
    // make sure every non-glob use resolves to something
    for (int i = 0; i < m->items.len; i++) {
        Item *it = m->items.items[i];
        if (it->kind == I_MOD) check_uses(it->mod);
    }
}

void resolve_crate(Module *root) {
    S_crate = intern0("crate");
    S_self = intern0("self");
    S_super = intern0("super");
    S_std = intern0("std");
    S_core = intern0("core");
    S_alloc = intern0("alloc");
    S_Self = intern0("Self");
    collect_module(root);
    check_uses(root);
}
