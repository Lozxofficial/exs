// exs Prolog: shared definitions.
//
// Terms are 64-bit cells with a 3-bit tag. Compound terms, floats, strings
// and big integers live on the heap, an array of cells addressed by index
// (so it can grow). Clauses are compiled to bytecode for a small abstract
// machine (compile.c); engine.c runs it.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <setjmp.h>

typedef uint64_t term;
typedef int64_t sint;

enum { TAG_REF, TAG_ATM, TAG_INT, TAG_STR, TAG_FUN, TAG_BOX, TAG_HDR };
#define TAG(t) ((unsigned)((t) & 7))
#define VAL(t) ((size_t)((t) >> 3))
#define MK(tag, v) ((((term)(v)) << 3) | (tag))
#define INTVAL(t) (((sint)(t)) >> 3)
#define MKINT(i) ((((term)(uint64_t)(sint)(i)) << 3) | TAG_INT)
#define SMALL_MIN (-((sint)1 << 60))
#define SMALL_MAX (((sint)1 << 60) - 1)
#define IS_REF(t) (TAG(t) == TAG_REF)
#define IS_ATOM(t) (TAG(t) == TAG_ATM)
#define IS_STR(t) (TAG(t) == TAG_STR)

// box kinds (the header cell after a BOX pointer): ncells raw cells follow
enum { BOX_FLT = 1, BOX_STRG, BOX_BIG };
#define HDR(kind, n) MK(TAG_HDR, ((uint64_t)(n) << 8) | (kind))
#define HDR_KIND(h) ((int)(VAL(h) & 0xff))
#define HDR_SIZE(h) ((size_t)(VAL(h) >> 8))

// --- atoms and functors ---
typedef struct {
    char *name;
    uint32_t len, hash;
    int32_t next; // hash chain
    uint8_t ops;  // has an operator definition
} Atom;

struct Pred;
typedef struct {
    uint32_t atom, arity;
    struct Pred *pred;
    int32_t next;
} Functor;

extern Atom *atoms;
extern size_t natoms;
extern Functor *functors;
extern size_t nfunctors;

uint32_t intern(const char *s, size_t len);
uint32_t intern_z(const char *s);
uint32_t functor_of(uint32_t atom, uint32_t arity);
#define ATOM(s) MK(TAG_ATM, intern_z(s))
#define ANAME(t) (atoms[VAL(t)].name)

// common atoms, set up at start
extern term a_nil, a_true, a_fail, a_dot, a_curly, a_comma, a_semi, a_arrow, a_softarrow, a_neck, a_minus,
    a_plus, a_eof, a_error, a_end_of_file, a_user, a_empty, a_bar, a_call, a_not, a_emptylist;
extern uint32_t f_dot, f_comma, f_semi, f_arrow, f_softarrow, f_neck1, f_neck2, f_call1, f_error, f_minus2,
    f_slash, f_eq, f_curly, f_var, f_not, f_colon, f_dcg, f_plus2, f_minus1, f_caret, f_stream;

// --- the heap, trail and choicepoints ---
extern term *H;
extern size_t Htop, Hcap, HB;

size_t heap_alloc(size_t n);
term new_var(void);
term deref(term t);
void bind(size_t idx, term val);
bool unify(term a, term b);
int compare_terms(term a, term b);

term make_struct(uint32_t f, const term *args);
term make_int(sint i);
term make_float(double d);
term make_string(const char *s, size_t n);
bool is_int(term t);
bool get_int(term t, sint *out);
bool is_float(term t);
double get_float(term t);
bool is_string(term t);
const char *string_data(term t, size_t *len);
bool is_number(term t);
bool is_atomic(term t);
bool is_callable(term t);
bool is_big(term t);
uint32_t term_functor(term t); // of a deref'd atom or compound
term arg(term t, size_t i);    // 1-based, of a deref'd compound
size_t arity_of(term t);
term make_list(const term *items, size_t n, term tail);
term list_from_codes(const char *s, size_t n, bool chars);

// --- off-heap copies of terms (blocks) ---
typedef struct {
    size_t n;
    term root;
    term cells[];
} Block;
Block *block_of(term t);
term block_to_heap(const Block *b);

// --- dynamic strings ---
typedef struct {
    char *s;
    size_t len, cap;
} Buf;
void buf_add(Buf *b, const char *s, size_t n);
void buf_addc(Buf *b, int c);
void buf_adds(Buf *b, const char *s);
void buf_printf(Buf *b, const char *fmt, ...);

// text of an atom, string, number or code/char list
bool text_of(term t, Buf *b);

// --- errors ---
_Noreturn void throw_term(term ball);
_Noreturn void inst_error(void);
_Noreturn void type_error(const char *type, term culprit);
_Noreturn void dom_error(const char *dom, term culprit);
_Noreturn void exist_error(const char *kind, term culprit);
_Noreturn void perm_error(const char *action, const char *type, term culprit);
_Noreturn void repr_error(const char *what);
_Noreturn void eval_error(const char *what);
_Noreturn void resource_error(const char *what);
_Noreturn void syntax_error(const char *msg);
_Noreturn void fatal(const char *msg);

enum {
    I_H_VAR, I_H_VAL, I_H_CONST, I_H_BOX, I_H_STRUCT,
    I_U_VAR, I_U_VAL, I_U_CONST, I_U_BOX, I_U_VOID,
    I_P_VAR, I_P_VAL, I_P_CONST, I_P_BOX, I_P_STRUCT, I_P_VOID,
    I_BI, I_CUT, I_FAIL,
    I_E_TERM, I_E_REG, I_E_CONST, I_E_OP, I_E_IS, I_E_ISNEW, I_E_CMP,
    I_FRAME, I_EXEC, I_PROCEED, I_NOPS
};

typedef struct {
    size_t idx;
    term old;
} TrailEnt;
extern TrailEnt *TR;
extern size_t TRtop;
void undo_trail_to(size_t tr);
void streams_flush_all(void);
term make_big(bool neg, const uint32_t *limbs, size_t n);
const uint32_t *big_limbs(term t, size_t *n, bool *neg);

// --- predicates ---
typedef bool (*BiFn)(term *a);
enum { P_UNDEF, P_USER, P_BUILTIN, P_CONTROL };
typedef struct Clause Clause;
typedef struct Pred {
    uint32_t fun;
    uint8_t kind, dynamic, lib, discontiguous, inline_ok;
    int ctl;
    BiFn fn;
    Clause *first, *last;
    size_t nclauses;
    uint32_t load_id; // the load that defined it
    size_t refs;      // choicepoints into its clauses
    size_t ndead;     // retracted clauses still linked
    const char *file;
} Pred;

struct Clause {
    Clause *next;
    Pred *pred;
    uint64_t born, died;
    term key;
    uint32_t nregs;
    uint64_t *code;
    size_t ncode;
    Block **pool;
    size_t npool;
    Block *src; // the clause as written, for clause/2 and listing/1
};

Pred *pred_of(uint32_t f);
void pred_wipe(Pred *p);
void pred_sweep(Pred *p);
extern uint64_t db_gen;
Clause *compile_clause(term cl);
void add_clause(Clause *c, bool front);
void erase_clause(Clause *c);
term clause_key(term t);

// --- engine ---
bool solve_once(term goal);      // throws on exception
int solve_start(term goal);      // 1 / 0 / -1 (exception: pl_ball)
int solve_next(void);
void solve_end(void);           // drops the remaining alternatives of the innermost solve
bool solve_has_more(void);
extern Block *pl_ball;
extern uint64_t inferences;

// --- reading and writing ---
typedef struct Stream Stream;
struct Stream {
    int fd;
    bool input, eof, past_eof, is_mem, is_tty;
    uint8_t *buf;
    size_t pos, len, cap;
    int peekc[8];
    int npeek;
    int line, col, linepos;
    uint32_t alias;
    Buf mem; // memory output
    char *path;
    int id;
};
Stream *stream_get(term t, bool input);
Stream *mem_in(const char *s, size_t n);
Stream *mem_out(void);
void stream_close(Stream *s);
int s_getc(Stream *s);
int s_peekc(Stream *s);
void s_ungetc(Stream *s, int c);
void s_putc(Stream *s, int c);
void s_write(Stream *s, const char *p, size_t n);
void s_puts(Stream *s, const char *p);
void s_flush(Stream *s);
extern Stream *cur_in, *cur_out, *s_user_in, *s_user_out, *s_user_err;
term stream_term(Stream *s);

typedef struct {
    term varnames;   // ['X'=_G1, ...]
    term singletons; // same shape
    term variables;
    int line;
} ReadInfo;
term read_term(Stream *s, ReadInfo *ri); // a_end_of_file at the end
term parse_atom_text(const char *s, size_t n, ReadInfo *ri);

enum { W_QUOTED = 1, W_IGNORE_OPS = 2, W_NUMBERVARS = 4, W_NOLISTS = 8, W_SPACING = 16, W_CANON = 32 };
void write_term(Buf *b, term t, int flags, int prec);
void write_out(Stream *s, term t, int flags);
void format_double(Buf *b, double d, int prec, char conv);
double text_to_double(const char *s);
void format_float(Buf *b, double d);
void format_int(Buf *b, sint i);

// operators
enum { OP_XFX = 1, OP_XFY, OP_YFX, OP_FY, OP_FX, OP_XF, OP_YF };
typedef struct {
    uint32_t atom;
    int pre, pre_type, in, in_type, post, post_type;
} Op;
Op *op_get(uint32_t atom);
void op_add(int prec, int type, uint32_t atom);
extern Op *ops;
extern size_t nops;

// flags
extern int flag_double_quotes; // 0 codes, 1 chars, 2 atom, 3 string
extern int flag_unknown_error;
extern bool flag_occurs_check;

// arithmetic
term eval_to_term(term expr);
int arith_compare(term a, term b); // -1, 0, 1

// builtins
void builtins_init(void);
void reg_bi(const char *name, int arity, BiFn fn, bool inline_ok);
extern uint32_t cur_bi_fun;
bool consult_file(const char *path, bool must_exist);
bool consult_stream(Stream *s, const char *name);
void print_exception(Stream *s, term ball);
extern const char *pl_library;
extern char **pl_argv;
extern int pl_argc;
void halt_now(int code);
void lib_init(void);
