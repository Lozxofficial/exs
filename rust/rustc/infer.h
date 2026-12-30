// Shared between infer.c and traits.c.
#ifndef RUSTC_INFER_H
#define RUSTC_INFER_H
#include "rustc.h"

typedef struct Ctx Ctx;

// Generic names in scope and what they stand for.
typedef struct Env {
    const char *names[64];
    Type *types[64];
    Generics *gens[64];  // the generics each name came from (for bounds)
    int n;
    Type *self_ty;
    Module *mod;
    Ctx *ctx;  // pending obligations go here (NULL: none)
    TraitDef *cur_trait;  // inside a trait or a trait impl: Self::X means this trait's X
    Loc loc;
} Env;

enum { OB_PROJ, OB_FNBOUND, OB_TRAIT };

typedef struct Oblig {
    int kind;
    TraitDef *trait;
    Type *self;
    Type **targs;
    int ntargs;
    const char *name;
    Type *result;    // OB_PROJ: the var standing for the projection
    Type *params;    // OB_FNBOUND: tuple of parameter types
    Type *ret;
    Loc loc;
    bool done;
} Oblig;

typedef struct Scope {
    struct Scope *up;
    Local *local;
} Scope;

typedef struct LoopCtx {
    const char *label;
    Type *break_ty;
    bool is_loop;  // `loop` (can break with a value)
    bool has_break;
    bool is_block;  // a labeled block
} LoopCtx;

struct Ctx {
    Instance *in;
    Env env;
    Scope *scope;
    LoopCtx *loops[64];
    int nloops;
    Type *ret_ty;
    ClosureInfo *closure;
    List obligs;
    int depth;
};

// traits.c
void env_for_fn(Env *env, FnDecl *fd, Type **targs, int ntargs, Type *self_ty);
void env_for_impl(Env *env, ImplDef *im, Type **args);
Type *conv(Env *env, Node *t);
int fn_ngenerics(FnDecl *fd, int *nparent);
Type **fresh_impl_args(ImplDef *im);
Type *impl_self_type(ImplDef *im, Type **args);
ImplDef *find_impl(TraitDef *tr, Type *self_ty, Type **trait_args, int ntargs, Type ***impl_args_out);
bool type_implements(TraitDef *tr, Type *self_ty, Type **targs, int ntargs, int depth);
Type *project(Env *env, TraitDef *tr, Type *self, Type **targs, int ntargs, const char *name, Loc loc);
TraitDef *path_trait(Module *m, Path *p, Loc loc);
Type **trait_args_from_path(Env *env, TraitDef *tr, Path *p, int *n);
FnDecl *impl_method(ImplDef *im, const char *name);
FnDecl *trait_method(TraitDef *tr, const char *name);
void add_oblig(Ctx *cx, Oblig *o);
bool solve_obligs(Ctx *cx, bool final);
void sig_obligations(Ctx *cx, FnDecl *fd, Type **targs, int ntargs, Type *self_ty, Loc loc);
Type *closure_fn_sig(Type *t, Type **ret);  // a callable's params tuple and return
TraitDef *fn_trait_of(TraitDef *tr);
void find_impl_count(TraitDef *tr, Type *self_ty, Type **trait_args, int ntargs, int *count);
Callee *callee_for_trait_impl(TraitDef *tr, const char *method, Type *self_ty, Type **trait_args, int ntrait_args,
                              Type **method_args, int nmethod_args, Loc loc);
int resolve_path_partial(Module *m, Path *p, int ns, Def *out, Loc loc);
int64_t const_eval_int(Env *env, Node *e);
bool is_lang_trait(TraitDef *tr, const char *name);
Type *lang_ty(const char *name, Type *arg);
extern int in_probe;

#endif
