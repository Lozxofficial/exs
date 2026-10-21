// The exs JVM: runs Java 21 class files (major version 65 and earlier).
//
// One interpreter thread, a mark-sweep garbage collector that scans the Java
// and C stacks conservatively, lazy class loading from directories and jars,
// and native implementations of the invokedynamic bootstraps javac emits
// (string concatenation, lambdas, records, pattern switches). The class
// library is Java code in java/lib, with the natives in native.c.
//
// The code is portable C: the same files build for exs and for the host,
// where the unit tests run Java programs against the real JDK's output.
#ifndef EXS_JVM_H
#define EXS_JVM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define JVM_VERSION "1.0"

typedef struct Object Object;
typedef struct Class Class;
typedef struct Method Method;
typedef struct Field Field;

// One local variable or operand stack entry. long and double take two
// entries, as in the class file; the value is in the first.
typedef union {
    int32_t i;
    int64_t j;
    float f;
    double d;
    Object *l;
    uint64_t raw;
} Slot;

// Every heap object starts with this header. An instance's fields follow as
// one Slot each; an array's length and elements follow (struct Array).
struct Object {
    Class *cls;
    uint32_t hash;  // identity hash, 0 until asked for
    uint32_t flags; // GC mark bit
};

typedef struct {
    Object hdr;
    int32_t length;
    int32_t pad;
    uint8_t data[]; // 8-aligned
} Array;

#define FIELDS(o) ((Slot *)((Object *)(o) + 1))
#define ADATA(a, type) ((type *)((Array *)(a))->data)
#define ALEN(a) (((Array *)(a))->length)

// access flags
enum {
    ACC_PUBLIC = 0x0001,
    ACC_PRIVATE = 0x0002,
    ACC_PROTECTED = 0x0004,
    ACC_STATIC = 0x0008,
    ACC_FINAL = 0x0010,
    ACC_SYNCHRONIZED = 0x0020,
    ACC_SUPER = 0x0020,
    ACC_VARARGS = 0x0080,
    ACC_NATIVE = 0x0100,
    ACC_INTERFACE = 0x0200,
    ACC_ABSTRACT = 0x0400,
    ACC_SYNTHETIC = 0x1000,
    ACC_ENUM = 0x4000,
};

// constant pool tags
enum {
    CONST_Utf8 = 1,
    CONST_Integer = 3,
    CONST_Float = 4,
    CONST_Long = 5,
    CONST_Double = 6,
    CONST_Class = 7,
    CONST_String = 8,
    CONST_Fieldref = 9,
    CONST_Methodref = 10,
    CONST_InterfaceMethodref = 11,
    CONST_NameAndType = 12,
    CONST_MethodHandle = 15,
    CONST_MethodType = 16,
    CONST_Dynamic = 17,
    CONST_InvokeDynamic = 18,
    CONST_Module = 19,
    CONST_Package = 20,
};

// method handle kinds (JVMS 4.4.8)
enum {
    REF_getField = 1,
    REF_getStatic,
    REF_putField,
    REF_putStatic,
    REF_invokeVirtual,
    REF_invokeStatic,
    REF_invokeSpecial,
    REF_newInvokeSpecial,
    REF_invokeInterface,
};

struct CallSite;

typedef struct {
    uint8_t tag;
    uint8_t resolved;
    uint16_t a, b; // indices into the pool, by tag
    union {
        int32_t i;
        int64_t j;
        float f;
        double d;
        const char *utf8; // interned (symbols compare by pointer)
        Class *cls;
        Field *field;
        Method *method;
        Object *str;
        struct CallSite *site;
    } v;
    Class *cache_cls; // the last receiver class at a virtual call
    Method *cache_method;
} CPEntry;

typedef struct {
    uint16_t start, end, handler, type; // type: a Class entry, or 0 for any
} ExHandler;

typedef struct {
    uint16_t pc, line;
} LineNumber;

typedef struct {
    uint16_t start, length, slot; // in scope for start <= pc < start + length
    const char *name;
} LocalVar;

typedef void (*NativeFn)(Slot *args, Slot *ret);

struct LambdaInfo;

struct Method {
    Class *cls;
    const char *name, *desc; // interned
    uint16_t access;
    uint16_t max_stack, max_locals;
    uint16_t arg_slots; // including this
    char ret;           // the return type's descriptor character ('V', 'I', 'L'...)
    uint8_t *code;
    uint32_t code_len;
    ExHandler *handlers;
    int nhandlers;
    LineNumber *lines;
    int nlines;
    LocalVar *vars; // LocalVariableTable, from javac -g
    int nvars;
    NativeFn native;
    struct LambdaInfo *lambda; // for the method a lambda class implements
};

struct Field {
    Class *cls;
    const char *name, *desc;
    uint16_t access;
    uint16_t constant; // ConstantValue index for static finals
    int slot;          // instance: index in the object; static: index in cls->statics
};

typedef struct {
    uint16_t method; // a MethodHandle entry
    uint16_t nargs;
    uint16_t *args;
} BootstrapMethod;

enum { CLASS_LOADED, CLASS_LINKED, CLASS_INITIALIZING, CLASS_INITIALIZED, CLASS_ERROR };

struct Class {
    const char *name; // internal form: java/lang/String, [I, [Ljava/lang/Object;
    Class *super;
    Class **interfaces;
    int ninterfaces;
    uint16_t access;
    int state;
    CPEntry *cp;
    int cp_count;
    Field *fields;
    int nfields;
    Method *methods;
    int nmethods;
    int instance_slots; // fields, including the superclasses'
    Slot *statics;
    int nstatics;
    BootstrapMethod *bsms;
    int nbsms;
    const char *source_file;
    const char *simple_name; // from InnerClasses, or 0
    Object *mirror;          // the java.lang.Class object
    // arrays and primitive types
    bool is_array, is_primitive;
    char elem_type;  // array: the element's descriptor character
    int elem_size;   // array: bytes per element
    Class *elem_cls; // array: the element class (or a primitive class)
    Class *array_of; // the class of arrays of this one, once made
    // virtual method lookups: name/desc pairs to methods
    struct VCache *vcache;
    Class *next; // all classes, in a list
};

// --- the VM (vm.c, interp.c) ---

typedef struct Frame {
    Method *m;
    Slot *locals, *sp;
    uint8_t *pc;
} Frame;

typedef struct {
    Class *classes; // all loaded classes
    Object *exc;    // the pending exception
    Frame *frames;  // the Java call stack
    int depth, max_depth;
    Slot *stack, *stack_end, *top; // the operand/local stack; top is the first free slot
    bool verbose;
    // classes the VM uses directly
    Class *c_object, *c_string, *c_class, *c_throwable, *c_cloneable, *c_serializable;
    Class *c_integer, *c_long, *c_short, *c_byte, *c_character, *c_boolean, *c_float, *c_double;
    Class *c_ste, *c_enum, *c_record;
    int f_string_value, f_class_vmref, f_box_value[8], f_throwable_trace, f_enum_name, f_enum_ordinal;
} VM;

extern VM vm;

// symbols (vm.c): interned strings
const char *sym(const char *s);
const char *symn(const char *s, size_t n);

// errors that end the VM (bad class files, out of native memory)
_Noreturn void fatal(const char *fmt, ...);
void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t size);
void *xrealloc(void *p, size_t n);

// class loading (loader.c)
void classpath_add(const char *entry);
void bootpath_add(const char *entry);
uint8_t *read_class_bytes(const char *name, size_t *len); // name without .class
Class *parse_class(const uint8_t *data, size_t len);
Class *load_class(const char *name);  // throws NoClassDefFoundError and returns 0
Class *find_loaded(const char *name); // 0 when not loaded
Class *array_class(Class *elem);
Class *primitive_class(char type);
bool link_class(Class *c);
bool init_class(Class *c); // runs <clinit> once; false with an exception pending
Field *find_field(Class *c, const char *name, const char *desc);
Method *find_method(Class *c, const char *name, const char *desc); // declared here
Method *resolve_method(Class *c, const char *name, const char *desc);
Method *find_virtual(Class *rc, const char *name, const char *desc);
bool is_subclass(Class *s, Class *t); // s assignable to t
bool instance_of(Object *o, Class *t);
const char *java_name(Class *c); // dotted: java.lang.String
const char *simple_name(Class *c);
Object *class_mirror(Class *c);
Class *mirror_class(Object *mirror);
int slot_count(const char *desc); // argument slots in a method descriptor

// constant pool (interp.c)
Class *cp_class(Class *c, int i);
Field *cp_field(Class *c, int i, bool is_static);
Method *cp_method(Class *c, int i);
Object *cp_string(Class *c, int i);

// heap (heap.c)
void heap_init(size_t initial, size_t max);
void heap_set_stack_base(void *base);
Object *alloc_object(Class *c);
Object *alloc_array(Class *array_cls, int32_t length);
Object *new_array(char type, int32_t length); // primitive element type, or 'L' for Object[]
Object *new_object_array(Class *elem, int32_t length);
void gc(void);
void heap_prepare_oom(void); // once the class library has started
size_t heap_total(void), heap_free(void), heap_max(void);
bool is_object(const void *p); // a pointer to the start of a live heap object
void gc_add_root(Object **root);
uint32_t identity_hash(Object *o);
Object *clone_object(Object *o);

// strings (strings.c)
Object *new_string_utf16(const uint16_t *chars, int32_t len);
Object *new_string(const char *utf8); // standard UTF-8
Object *new_string_mutf8(const char *s, size_t len); // the class file's modified UTF-8
Object *intern(Object *s);
char *string_utf8(Object *s);         // malloc'd, 0 for null
uint16_t *string_chars(Object *s, int32_t *len);
bool string_equals(Object *a, Object *b);
int format_double(double d, char *out); // Double.toString; returns the length
int format_float(float f, char *out);
// the shortest digits that read back as d (bits: 53 for double, 24 for float);
// returns the number of digits, with d = 0.digits * 10^*exp
int shortest_digits(double d, int bits, char *digits, int *exp);

// the interpreter (interp.c)
Slot call(Method *m, Slot *args); // args: arg_slots of them; returns with vm.exc set on a throw
Slot call_virtual(const char *name, const char *desc, Slot *args); // args[0] is the receiver
void throw_new(const char *cls, const char *msg);
void throw_fmt(const char *cls, const char *fmt, ...);
Object *new_instance(const char *cls, const char *ctor_desc, Slot *args); // args after this
void print_exception(Object *e);
Object *stack_trace(Object *throwable);
int line_of(Method *m, int pc);

// strings of objects: String.valueOf for any value of a descriptor type
Object *to_jstring(char type, Slot v);
// boxing (interp.c)
Object *box(char type, Slot v);
Slot unbox(Object *o, char type); // throws on a mismatch
char box_type(Class *c);          // the primitive a box class holds, or 0

// invokedynamic (indy.c)
typedef struct CallSite CallSite;
CallSite *indy_resolve(Class *c, int index);
// runs the call site: args are on the stack; pops them and pushes the result
bool indy_invoke(CallSite *cs, Slot **sp);
void indy_mark_roots(void (*mark)(Object *));

// the message of a NullPointerException the VM throws at pc (npe.c), as
// HotSpot words it: "Cannot invoke \"String.length()\" because \"s\" is null".
// malloc'd, or 0 when the instruction cannot throw one
char *npe_message(Method *m, int pc);

// natives (native.c)
NativeFn find_native(const char *cls, const char *name, const char *desc);
void lambda_invoke(Method *m, Slot *args, Slot *ret);

// zip archives (jar.c)
typedef struct Jar Jar;
Jar *jar_open(const char *path);
uint8_t *jar_get(Jar *j, const char *name, size_t *len);

// main (main.c)
extern const char *java_home;
extern int vm_argc;
extern char **vm_argv;

#endif
