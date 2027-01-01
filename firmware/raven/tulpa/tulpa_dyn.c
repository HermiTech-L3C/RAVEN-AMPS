/* Tulpa dynamic tier: the Tulpa VM for firmware, in portable C.
 *
 * `tulpa build` uses the static native compiler when a program fits it. Otherwise the program
 * is serialised to T-code (src/dyncode.rs) and runs here, so the whole language is available
 * on microcontrollers: dicts, closures, try/catch, tasks, signals and reactive rules, structs,
 * state machines, units, contracts, the Tulpa-source standard library, and the devices.
 *
 * Part of Tulpa (Business Source License 1.1; see LICENSE). */
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tulpa_hal.h"

#ifndef TULPA_DYN_STACK /* value-stack slots (16 bytes each) */
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
#define TULPA_DYN_STACK 65536
#else
#define TULPA_DYN_STACK 2048
#endif
#endif
#ifndef TULPA_DYN_DEPTH
#define TULPA_DYN_DEPTH 2500 /* nested Tulpa calls (the C stack usually runs out first) */
#endif
#ifndef TULPA_DYN_C_STACK /* bytes of C stack the VM may use before it reports a stack overflow */
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
#define TULPA_DYN_C_STACK (6u * 1024 * 1024)
#elif defined(ESP_PLATFORM)
#define TULPA_DYN_C_STACK (24u * 1024)
#else
#define TULPA_DYN_C_STACK (24u * 1024)
#endif
#endif
#ifndef TULPA_DYN_GC_BYTES /* garbage is collected after this much allocation, at least */
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
#define TULPA_DYN_GC_BYTES (256 * 1024)
#else
#define TULPA_DYN_GC_BYTES (12 * 1024)
#endif
#endif

enum {
    K_NONE, K_INT, K_FLOAT, K_STR, K_FSTR, K_BOOL, K_NIL, K_ID, K_PATH, K_LIST, K_REPEAT, K_DICT,
    K_UNARY, K_BIN, K_LOGIC, K_RANGE, K_CALL, K_MCALL, K_INDEX, K_FIELD, K_LAMBDA, K_MACRO, K_IF,
    K_MATCH, K_ARM, K_BLOCK, K_SPAWN, K_AWAIT, K_QTY, K_NAMED, K_PWILD, K_PBIND, K_PLIT,
    K_PRANGE, K_PLIST, K_FN, K_PARAM, K_CONTRACT, K_TNAME, K_TUNIT, K_LET, K_ASSIGN, K_RETURN,
    K_WHILE, K_LOOP, K_FOR, K_BREAK, K_CONTINUE, K_ASSERT, K_STRUCT, K_IFACE, K_MACHINE, K_STATE,
    K_TRANS, K_WHEN, K_DEADLINE, K_ALWAYS, K_IMPORT, K_TRY, K_MACRODEF, K_GROUP, K_SIG
};
enum {
    OP_NONE, OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_POW, OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT,
    OP_GE, OP_AND, OP_OR, OP_XOR, OP_SHL, OP_SHR, OP_IN, OP_NOTIN, OP_BANG, OP_TILDE, OP_NOT
};
static const char *const OP_TEXT[] = {"", "+", "-", "*", "/", "%", "**", "==", "!=", "<", "<=", ">",
                                      ">=", "&", "|", "^", "<<", ">>", "in", "not in", "!", "~", "not"};

enum {
    T_UNSET, T_NIL, T_BOOL, T_INT, T_FLOAT, T_STR, T_LIST, T_DICT, T_RANGE, T_FN, T_BUILTIN,
    T_QTY, T_CLASS, T_OBJ, T_MTYPE, T_MACH, T_SIGNAL, T_TASK, T_NATIVE, T_THUNK, T_ENV, T_MODFN
};

typedef struct Obj {
    struct Obj *next;
    uint8_t t, mark;
} Obj;

typedef struct {
    uint8_t t;
    union {
        int64_t i;
        double f;
        Obj *o;
    } u;
} TV;

/* A node of the program, read in place from the program image (flash on a microcontroller).
 * `u` is the first child's slot in the child table, a number's slot in the number table, or a
 * path's slot in the lookup cache. */
typedef const struct NodeS {
    uint8_t k, numt;
    uint16_t n;
    int32_t a, b;
    uint32_t u;
} Node;

typedef struct { Obj h; uint32_t len; char s[]; } Str;
typedef struct { Obj h; uint32_t n, cap; TV *v; } List;
typedef struct { Obj h; uint32_t n, cap; TV *k, *v; } Dict;
typedef struct { Obj h; int64_t a, b; uint8_t incl; } Range;
typedef struct Env { Obj h; struct Env *up; uint16_t n, cap; int32_t *names; TV *vals; uint8_t *konst; } Env;
typedef struct { Obj h; Node *def; Env *env; TV self; } Fn;
typedef struct { Obj h; double si; int8_t dim[8]; int32_t unit; } Qty;
typedef struct { Obj h; Node *def; Env *env; } Class; /* also machine types */
typedef struct { Obj h; Class *cls; uint16_t n; TV f[]; } Inst;
typedef struct { Obj h; Class *ty; Env *env; int32_t state; List *history; } Mach;
typedef struct { Obj h; TV value, prev, derive; double changed_at, prev_at; List *history, *subs; int32_t capacity; } Signal;
typedef struct { Obj h; uint8_t state; TV f, result; List *args; Str *err; } Task;
typedef struct { Obj h; Node *node; Env *env; } Thunk;
typedef struct { Obj h; uint8_t kind; TV extra; union { tulpa_gpio_t gpio; tulpa_i2c_t i2c; tulpa_spi_t spi; tulpa_uart_t uart; tulpa_pwm_t pwm; tulpa_servo_t servo; double pid[10]; void *ptr; } d; } Native;

typedef struct { double scale; int32_t written, canon; int8_t dim[8]; } UnitDef;
typedef struct { jmp_buf jb; int sp, depth, line; bool reacting; } Try;
typedef struct { Node *cond, *body, *els; Env *env; bool last, has_hold, has_since; double hold, since; } Rule;
typedef struct { Node *expr, *handler; Env *env; int32_t text; bool tripped; } Monitor;
typedef struct { Node *trigger, *resp, *handler; Env *env; int32_t text; Str *shown; double within, armed_at; bool last, armed; } Deadline;

typedef struct { char *p; size_t n, cap; } SB;
enum { C_NONE, C_BREAK, C_CONT, C_RET };

static struct {
    /* program image (read in place) and what the VM adds to it at run time */
    Node *nodes; const uint32_t *kids, *roots, *sym_off; const uint16_t *lines; const uint8_t *nums; const char *strs;
    int nsyms_image, nsyms; char **extra_syms; int16_t *sym_builtin; struct Obj **symstr; int16_t *path_cache;
    UnitDef *units; int nunits;
    int nmodules; TV *module_vals;
    /* heap */
    Obj *objs; size_t allocated, threshold, live;
    /* roots */
    TV stack[TULPA_DYN_STACK]; int sp;
    Env *globals;
    List *tasks, *keep;
    /* control */
    int ctl; TV ret;
    int depth, line;
    char *stack_base; size_t stack_limit;
    Try *tries[32]; int ntry;
    char errmsg[240];
    /* macros, interfaces, rules */
    struct { int32_t name; Node *def; } *macros; int nmacros;
    Node **ifaces; int nifaces;
    uint8_t *module_state;
    int32_t s_self, s_result, s_init, s_to_str;
    Rule *rules; int nrules;
    Monitor *monitors; int nmonitors;
    Deadline *deadlines; int ndeadlines;
    bool reacting;
    uint64_t rng;
} R;

static void fail(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
static TV eval(Node *n, Env *e);
static TV exec_block(Node *b, Env *parent);
static TV run_block(Node *b, Env *e);
static TV call(TV f, int argc, TV *argv, int nkw, int32_t *kwn, TV *kwv);
static TV call_method(TV o, int32_t name, int argc, TV *argv, int nkw, int32_t *kwn, TV *kwv);
static TV get_field(TV o, int32_t name);
static void set_field(TV o, int32_t name, TV v);
static void react(void);
static void sleep_secs(double s);
static double now_secs(void);
static int32_t intern(const char *s);
static TV builtin_call(int ix, int argc, TV *argv);
static int builtin_find(const char *name);
static const char *builtin_name(int ix);
static TV builtin_method(TV o, const char *name, int argc, TV *argv);
static TV native_method(TV o, const char *name, int argc, TV *argv);
static void stringify(TV v, SB *b);
static void drain_tasks(void);
static bool path_value(const char *m, const char *name, TV *out);
static TV await_value(TV v);

static const char *sym_name(int32_t i);
#define SYM(i) sym_name(i)
#define KID(n, i) (&R.nodes[R.kids[(n)->u + (uint32_t)(i)]])
#define LINE(n) (R.lines[(n) - R.nodes])
#define NIL ((TV){.t = T_NIL})
#define UNSET ((TV){.t = T_UNSET})
static inline TV mk_bool(bool b) { TV v = {.t = T_BOOL}; v.u.i = b; return v; }
static inline TV mk_int(int64_t i) { TV v = {.t = T_INT}; v.u.i = i; return v; }
static inline TV mk_float(double f) { TV v = {.t = T_FLOAT}; v.u.f = f; return v; }
static inline TV mk_obj(Obj *o) { TV v = {.t = o->t}; v.u.o = o; return v; }
#define STR(v) ((Str *)(v).u.o)
#define LIST(v) ((List *)(v).u.o)
#define DICT(v) ((Dict *)(v).u.o)
#define QTY(v) ((Qty *)(v).u.o)
static inline void push(TV v) {
    if (R.sp >= TULPA_DYN_STACK) fail("value stack overflow (expression or call nesting too deep)");
    R.stack[R.sp++] = v;
}
/* ---------------------------------------------------------------- errors */

static void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(R.errmsg, sizeof R.errmsg, fmt, ap);
    va_end(ap);
    if (R.ntry > 0) longjmp(R.tries[R.ntry - 1]->jb, 1);
    char buf[320];
    snprintf(buf, sizeof buf, "tulpa: runtime error at line %d: %s", R.line, R.errmsg);
    tulpa_hal_panic(buf);
    for (;;) {}
}

/* The device runtime (tulpa_rt.c) reports its failures here, so `try` can catch them too. */
void tulpa_dyn_violation(const char *msg) {
    if (strncmp(msg, "tulpa: ", 7) == 0) msg += 7;
    fail("%s", msg);
}

/* ---------------------------------------------------------------- heap and GC */

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        R.ntry = 0;
        fail("out of memory (%u bytes requested)", (unsigned)n);
    }
    return p;
}
static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) {
        R.ntry = 0;
        fail("out of memory (%u bytes requested)", (unsigned)n);
    }
    return p;
}

static Obj *alloc(uint8_t t, size_t size) {
    Obj *o = xmalloc(size);
    memset(o, 0, size);
    o->t = t;
    o->next = R.objs;
    R.objs = o;
    R.allocated += size + 16;
    return o;
}

static void mark(TV v);
static void mark_obj(Obj *o) {
    while (o && !o->mark) {
        o->mark = 1;
        switch (o->t) {
        case T_LIST: {
            List *l = (List *)o;
            for (uint32_t i = 0; i < l->n; i++) mark(l->v[i]);
            return;
        }
        case T_DICT: {
            Dict *d = (Dict *)o;
            for (uint32_t i = 0; i < d->n; i++) { mark(d->k[i]); mark(d->v[i]); }
            return;
        }
        case T_ENV: {
            Env *e = (Env *)o;
            for (int i = 0; i < e->n; i++) mark(e->vals[i]);
            o = (Obj *)e->up;
            continue;
        }
        case T_FN: mark(((Fn *)o)->self); o = (Obj *)((Fn *)o)->env; continue;
        case T_CLASS: case T_MTYPE: o = (Obj *)((Class *)o)->env; continue;
        case T_OBJ: {
            Inst *in = (Inst *)o;
            for (int i = 0; i < in->n; i++) mark(in->f[i]);
            o = (Obj *)in->cls;
            continue;
        }
        case T_MACH: {
            Mach *m = (Mach *)o;
            mark_obj((Obj *)m->ty); mark_obj((Obj *)m->history);
            o = (Obj *)m->env;
            continue;
        }
        case T_SIGNAL: {
            Signal *s = (Signal *)o;
            mark(s->value); mark(s->prev); mark(s->derive);
            mark_obj((Obj *)s->history);
            o = (Obj *)s->subs;
            continue;
        }
        case T_TASK: {
            Task *t = (Task *)o;
            mark(t->f); mark(t->result); mark_obj((Obj *)t->err);
            o = (Obj *)t->args;
            continue;
        }
        case T_THUNK: o = (Obj *)((Thunk *)o)->env; continue;
        case T_NATIVE: mark(((Native *)o)->extra); return;
        default: return;
        }
    }
}
static void mark(TV v) {
    if (v.t >= T_STR && v.t != T_BUILTIN && v.t != T_MODFN) mark_obj(v.u.o);
}

static void free_obj(Obj *o) {
    switch (o->t) {
    case T_LIST: free(((List *)o)->v); break;
    case T_DICT: free(((Dict *)o)->k); free(((Dict *)o)->v); break;
    case T_ENV: free(((Env *)o)->names); free(((Env *)o)->vals); free(((Env *)o)->konst); break;
    default: break;
    }
    free(o);
}

/* Heap bytes an object holds, for pacing the collector. */
static size_t obj_bytes(Obj *o) {
    switch (o->t) {
    case T_STR: return sizeof(Str) + ((Str *)o)->len + 1;
    case T_LIST: return sizeof(List) + ((List *)o)->cap * sizeof(TV);
    case T_DICT: return sizeof(Dict) + ((Dict *)o)->cap * 2 * sizeof(TV);
    case T_ENV: return sizeof(Env) + ((Env *)o)->cap * (sizeof(TV) + sizeof(int32_t) + 1);
    case T_OBJ: return sizeof(Inst) + ((Inst *)o)->n * sizeof(TV);
    default: return 64;
    }
}

static void gc(void) {
    for (int i = 0; i < R.sp; i++) mark(R.stack[i]);
    mark_obj((Obj *)R.globals);
    mark_obj((Obj *)R.tasks); mark_obj((Obj *)R.keep);
    mark(R.ret);
    for (int i = 0; i < R.nmodules; i++) mark(R.module_vals[i]);
    for (int i = 0; i < R.nsyms; i++) mark_obj(R.symstr[i]);
    for (int i = 0; i < R.nrules; i++) mark_obj((Obj *)R.rules[i].env);
    for (int i = 0; i < R.nmonitors; i++) mark_obj((Obj *)R.monitors[i].env);
    for (int i = 0; i < R.ndeadlines; i++) { mark_obj((Obj *)R.deadlines[i].env); mark_obj((Obj *)R.deadlines[i].shown); }
    Obj **p = &R.objs;
    size_t live = 0;
    while (*p) {
        Obj *o = *p;
        if (o->mark) { o->mark = 0; live += obj_bytes(o) + 16; p = &o->next; }
        else { *p = o->next; free_obj(o); }
    }
    R.live = live;
}

/* Called where every live value is rooted: at calls and loop iterations. The next collection
 * comes after allocating half as much again as is live, so a growing program is not collected
 * on every call and a small one never holds much garbage. */
static void safepoint(void) {
    if (R.allocated < R.threshold) return;
    gc();
    R.allocated = 0;
    size_t t = R.live / 2;
    R.threshold = t > TULPA_DYN_GC_BYTES ? t : TULPA_DYN_GC_BYTES;
}

/* ---------------------------------------------------------------- strings */

static void sb_put(SB *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2 + 16;
        b->p = xrealloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void sb_puts(SB *b, const char *s) { sb_put(b, s, strlen(s)); }
static void sb_putc(SB *b, char c) { sb_put(b, &c, 1); }
static void sb_printf(SB *b, const char *fmt, ...) {
    char buf[96];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sb_put(b, buf, (size_t)(n < (int)sizeof buf ? n : (int)sizeof buf - 1));
}

static TV str_n(const char *s, size_t n) {
    Str *o = (Str *)alloc(T_STR, sizeof(Str) + n + 1);
    memcpy(o->s, s, n);
    o->s[n] = 0;
    o->len = (uint32_t)n;
    return mk_obj(&o->h);
}
static TV str_c(const char *s) { return str_n(s, strlen(s)); }
static TV sb_done(SB *b) {
    TV v = str_n(b->p ? b->p : "", b->n);
    free(b->p);
    b->p = NULL;
    return v;
}

/* ---------------------------------------------------------------- lists, dicts, envs */

static List *list_new(uint32_t cap) {
    List *l = (List *)alloc(T_LIST, sizeof(List));
    if (cap) { l->v = xmalloc(cap * sizeof(TV)); l->cap = cap; }
    return l;
}
static void list_push(List *l, TV v) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 4;
        l->v = xrealloc(l->v, l->cap * sizeof(TV));
    }
    l->v[l->n++] = v;
}
static TV list_from(const TV *v, uint32_t n) {
    List *l = list_new(n);
    if (n) memcpy(l->v, v, n * sizeof(TV));
    l->n = n;
    return mk_obj(&l->h);
}

static bool equals(TV a, TV b);
static Dict *dict_new(void) { return (Dict *)alloc(T_DICT, sizeof(Dict)); }
static bool key_eq(TV a, TV b) {
    if (a.t == T_STR && b.t == T_STR) return STR(a)->len == STR(b)->len && memcmp(STR(a)->s, STR(b)->s, STR(a)->len) == 0;
    if (a.t == T_STR || b.t == T_STR) return false;
    return equals(a, b);
}
static void check_key(TV k) {
    if (k.t != T_STR && k.t != T_INT && k.t != T_BOOL && k.t != T_NIL && k.t != T_FLOAT) fail("unhashable dict key");
}
static int dict_find(Dict *d, TV k) {
    for (uint32_t i = 0; i < d->n; i++) if (key_eq(d->k[i], k)) return (int)i;
    return -1;
}
static int dict_find_c(Dict *d, const char *k) {
    size_t n = strlen(k);
    for (uint32_t i = 0; i < d->n; i++)
        if (d->k[i].t == T_STR && STR(d->k[i])->len == n && memcmp(STR(d->k[i])->s, k, n) == 0) return (int)i;
    return -1;
}
static void dict_set(Dict *d, TV k, TV v) {
    check_key(k);
    int i = dict_find(d, k);
    if (i >= 0) { d->v[i] = v; return; }
    if (d->n == d->cap) {
        d->cap = d->cap ? d->cap * 2 : 4;
        d->k = xrealloc(d->k, d->cap * sizeof(TV));
        d->v = xrealloc(d->v, d->cap * sizeof(TV));
    }
    d->k[d->n] = k;
    d->v[d->n++] = v;
}
static void dict_set_c(Dict *d, const char *k, TV v) {
    int i = dict_find_c(d, k);
    if (i >= 0) { d->v[i] = v; return; }
    push(v);
    TV key = str_c(k);
    R.sp--;
    dict_set(d, key, v);
}
static bool dict_remove(Dict *d, TV k, TV *out) {
    int i = dict_find(d, k);
    if (i < 0) return false;
    if (out) *out = d->v[i];
    memmove(d->k + i, d->k + i + 1, (d->n - i - 1) * sizeof(TV));
    memmove(d->v + i, d->v + i + 1, (d->n - i - 1) * sizeof(TV));
    d->n--;
    return true;
}

static Env *env_new(Env *up) {
    Env *e = (Env *)alloc(T_ENV, sizeof(Env));
    e->up = up;
    return e;
}
static void define(Env *e, int32_t name, TV v, bool konst) {
    for (int i = 0; i < e->n; i++)
        if (e->names[i] == name) { e->vals[i] = v; if (e->konst) e->konst[i] = konst; return; }
    if (e->n == e->cap) {
        e->cap = e->cap ? e->cap * 2 : 4;
        e->names = xrealloc(e->names, e->cap * sizeof(int32_t));
        e->vals = xrealloc(e->vals, e->cap * sizeof(TV));
        e->konst = xrealloc(e->konst, e->cap);
    }
    e->names[e->n] = name;
    e->vals[e->n] = v;
    e->konst[e->n++] = konst;
}
static TV *lookup(Env *e, int32_t name) {
    for (; e; e = e->up)
        for (int i = 0; i < e->n; i++)
            if (e->names[i] == name) return &e->vals[i];
    return NULL;
}

static const char *sym_name(int32_t i) {
    return i < R.nsyms_image ? R.strs + R.sym_off[i] : R.extra_syms[i - R.nsyms_image];
}
static int find_sym(const char *s) {
    for (int i = 0; i < R.nsyms; i++) if (strcmp(sym_name(i), s) == 0) return i;
    return -1;
}
static int global_find(const char *name);
/* Names made at run time (a unit built from a string, a postcondition's x') join the table. */
static int32_t intern(const char *s) {
    int found = find_sym(s);
    if (found >= 0) return found;
    int extra = R.nsyms - R.nsyms_image;
    R.extra_syms = xrealloc(R.extra_syms, (size_t)(extra + 1) * sizeof(char *));
    R.sym_builtin = xrealloc(R.sym_builtin, (size_t)(R.nsyms + 1) * sizeof(int16_t));
    R.symstr = xrealloc(R.symstr, (size_t)(R.nsyms + 1) * sizeof(Obj *));
    char *copy = xmalloc(strlen(s) + 1);
    strcpy(copy, s);
    R.extra_syms[extra] = copy;
    R.symstr[R.nsyms] = NULL;
    R.sym_builtin[R.nsyms] = (int16_t)global_find(s);
    return R.nsyms++;
}

/* ---------------------------------------------------------------- units */

static const int8_t DIMLESS[8] = {0};
static bool dim_eq(const int8_t *a, const int8_t *b) { return memcmp(a, b, 8) == 0; }
static bool is_dimless(const int8_t *d) { return dim_eq(d, DIMLESS); }

static TV mk_qty(double si, const int8_t *dim, int32_t unit) {
    if (is_dimless(dim)) return mk_float(si);
    Qty *q = (Qty *)alloc(T_QTY, sizeof(Qty));
    q->si = si;
    memcpy(q->dim, dim, 8);
    q->unit = unit;
    return mk_obj(&q->h);
}

static void dim_name(const int8_t *d, SB *b) {
    static const struct { const char *n; int8_t d[8]; } NAMED[] = {
        {"N", {1, 1, -2}}, {"J", {2, 1, -2}}, {"W", {2, 1, -3}}, {"Pa", {-1, 1, -2}},
        {"V", {2, 1, -3, -1}}, {"ohm", {2, 1, -3, -2}}, {"C", {0, 0, 1, 1}}, {"Hz", {0, 0, -1}}};
    static const char *const BASE[8] = {"m", "kg", "s", "A", "K", "mol", "cd", "rad"};
    for (size_t i = 0; i < sizeof NAMED / sizeof NAMED[0]; i++)
        if (dim_eq(NAMED[i].d, d)) { sb_puts(b, NAMED[i].n); return; }
    bool any = false;
    for (int i = 0; i < 8; i++)
        if (d[i] > 0) {
            if (any) sb_putc(b, '*');
            sb_puts(b, BASE[i]);
            if (d[i] != 1) sb_printf(b, "^%d", d[i]);
            any = true;
        }
    if (!any) sb_putc(b, '1');
    for (int i = 0; i < 8; i++)
        if (d[i] < 0) {
            sb_putc(b, '/');
            sb_puts(b, BASE[i]);
            if (d[i] != -1) sb_printf(b, "^%d", -d[i]);
        }
}

/* "speed [m/s]" style description, for error messages. Returns a static buffer (two alternate). */
static const char *describe_dim(const int8_t *d) {
    static const struct { const char *n; int8_t d[8]; } KINDS[] = {
        {"length", {1}}, {"mass", {0, 1}}, {"time", {0, 0, 1}}, {"current", {0, 0, 0, 1}},
        {"temperature", {0, 0, 0, 0, 1}}, {"angle", {0, 0, 0, 0, 0, 0, 0, 1}}, {"frequency", {0, 0, -1}},
        {"force", {1, 1, -2}}, {"energy", {2, 1, -2}}, {"power", {2, 1, -3}}, {"pressure", {-1, 1, -2}},
        {"voltage", {2, 1, -3, -1}}, {"resistance", {2, 1, -3, -2}}, {"charge", {0, 0, 1, 1}},
        {"speed", {1, 0, -1}}, {"acceleration", {1, 0, -2}}, {"angular velocity", {0, 0, -1, 0, 0, 0, 0, 1}}};
    static char bufs[2][64];
    static int which;
    char *out = bufs[which ^= 1];
    if (is_dimless(d)) return "dimensionless";
    SB b = {0};
    dim_name(d, &b);
    const char *kind = NULL;
    for (size_t i = 0; i < sizeof KINDS / sizeof KINDS[0]; i++)
        if (dim_eq(KINDS[i].d, d)) kind = KINDS[i].n;
    if (kind) snprintf(out, 64, "%s [%s]", kind, b.p);
    else snprintf(out, 64, "[%s]", b.p);
    free(b.p);
    return out;
}

/* Unit atoms, as in src/units.rs. Units written as literals arrive resolved in the program
 * image; this table serves unit names built at run time (quantity(5, name), q.to(name)). */
static const struct { const char *sym; double scale; int8_t dim[8]; } ATOMS[] = {
    {"m", 1.0, {1}}, {"km", 1e3, {1}}, {"cm", 1e-2, {1}}, {"mm", 1e-3, {1}}, {"um", 1e-6, {1}}, {"nm", 1e-9, {1}},
    {"in", 0.0254, {1}}, {"ft", 0.3048, {1}}, {"yd", 0.9144, {1}}, {"mi", 1609.344, {1}},
    {"kg", 1.0, {0, 1}}, {"g", 1e-3, {0, 1}}, {"mg", 1e-6, {0, 1}}, {"t", 1e3, {0, 1}}, {"lb", 0.45359237, {0, 1}},
    {"oz", 0.028349523125, {0, 1}},
    {"s", 1.0, {0, 0, 1}}, {"ms", 1e-3, {0, 0, 1}}, {"us", 1e-6, {0, 0, 1}}, {"ns", 1e-9, {0, 0, 1}},
    {"min", 60.0, {0, 0, 1}}, {"h", 3600.0, {0, 0, 1}},
    {"A", 1.0, {0, 0, 0, 1}}, {"mA", 1e-3, {0, 0, 0, 1}}, {"uA", 1e-6, {0, 0, 0, 1}},
    {"V", 1.0, {2, 1, -3, -1}}, {"mV", 1e-3, {2, 1, -3, -1}}, {"kV", 1e3, {2, 1, -3, -1}},
    {"ohm", 1.0, {2, 1, -3, -2}}, {"kohm", 1e3, {2, 1, -3, -2}}, {"Mohm", 1e6, {2, 1, -3, -2}},
    {"C", 1.0, {0, 0, 1, 1}}, {"mAh", 3.6, {0, 0, 1, 1}}, {"Ah", 3600.0, {0, 0, 1, 1}},
    {"K", 1.0, {0, 0, 0, 0, 1}}, {"mol", 1.0, {0, 0, 0, 0, 0, 1}}, {"cd", 1.0, {0, 0, 0, 0, 0, 0, 1}},
    {"rad", 1.0, {0, 0, 0, 0, 0, 0, 0, 1}}, {"deg", 3.14159265358979323846 / 180.0, {0, 0, 0, 0, 0, 0, 0, 1}},
    {"rev", 6.28318530717958647692, {0, 0, 0, 0, 0, 0, 0, 1}},
    {"Hz", 1.0, {0, 0, -1}}, {"kHz", 1e3, {0, 0, -1}}, {"MHz", 1e6, {0, 0, -1}},
    {"rpm", 6.28318530717958647692 / 60.0, {0, 0, -1, 0, 0, 0, 0, 1}},
    {"N", 1.0, {1, 1, -2}}, {"kN", 1e3, {1, 1, -2}},
    {"J", 1.0, {2, 1, -2}}, {"kJ", 1e3, {2, 1, -2}}, {"Wh", 3600.0, {2, 1, -2}},
    {"W", 1.0, {2, 1, -3}}, {"mW", 1e-3, {2, 1, -3}}, {"kW", 1e3, {2, 1, -3}},
    {"Pa", 1.0, {-1, 1, -2}}, {"kPa", 1e3, {-1, 1, -2}}, {"bar", 1e5, {-1, 1, -2}}, {"psi", 6894.757293168, {-1, 1, -2}},
    {"kph", 1.0 / 3.6, {1, 0, -1}}, {"mph", 0.44704, {1, 0, -1}}, {"gee", 9.80665, {1, 0, -2}},
};

/* Parses a unit expression such as m/s^2, kg*m/s^2, N.m, 1/s. Returns its index in R.units. */
static int unit_parse(const char *src, size_t n) {
    char text[64], sym[24];
    size_t tn = 0;
    for (size_t i = 0; i < n && tn < sizeof text - 1; i++) if (src[i] != ' ' && src[i] != '\t') text[tn++] = src[i];
    text[tn] = 0;
    if (!tn) fail("empty unit");
    double scale = 1.0;
    int dim[8] = {0}, sign = 1;
    size_t i = 0;
    bool first = true;
    while (i < tn) {
        if (!first) {
            if ((unsigned char)text[i] == 0xC2 && (unsigned char)text[i + 1] == 0xB7) i++; /* the middle dot */
            else if (text[i] == '/') sign = -1;
            else if (text[i] != '*' && text[i] != '.') fail("unexpected '%c' in unit '%s'", text[i], text);
            i++;
        }
        first = false;
        size_t sn = 0;
        while (i < tn && (text[i] == '_' || (text[i] >= '0' && text[i] <= '9') || (text[i] >= 'a' && text[i] <= 'z') ||
                          (text[i] >= 'A' && text[i] <= 'Z'))) {
            if (sn < sizeof sym - 1) sym[sn++] = text[i];
            i++;
        }
        sym[sn] = 0;
        int ex = 1;
        if (i < tn && text[i] == '^') {
            char *end;
            ex = (int)strtol(text + i + 1, &end, 10);
            if (end == text + i + 1) fail("bad exponent in unit '%s'", text);
            i = (size_t)(end - text);
        }
        double k = 1.0;
        const int8_t *d = DIMLESS;
        if (strcmp(sym, "1")) {
            size_t at;
            for (at = 0; at < sizeof ATOMS / sizeof ATOMS[0]; at++) if (!strcmp(ATOMS[at].sym, sym)) break;
            if (at == sizeof ATOMS / sizeof ATOMS[0]) fail("unknown unit '%s'", sym);
            k = ATOMS[at].scale;
            d = ATOMS[at].dim;
        }
        ex *= sign;
        scale *= pow(k, ex);
        for (int q = 0; q < 8; q++) dim[q] += d[q] * ex;
    }
    R.units = xrealloc(R.units, (size_t)(R.nunits + 1) * sizeof(UnitDef));
    UnitDef *u = &R.units[R.nunits];
    u->written = u->canon = intern(text);
    u->scale = scale;
    for (int q = 0; q < 8; q++) u->dim[q] = (int8_t)dim[q];
    return R.nunits++;
}

static int unit_find(const char *s, size_t n) {
    if (n >= 2 && s[0] == '[' && s[n - 1] == ']') { s++; n -= 2; }
    for (int i = 0; i < R.nunits; i++) {
        const char *w = SYM(R.units[i].written);
        if (strlen(w) == n && memcmp(w, s, n) == 0) return i;
    }
    return -1;
}
static int unit_of(TV s) {
    if (s.t != T_STR) fail("expected a unit name string");
    int u = unit_find(STR(s)->s, STR(s)->len);
    return u >= 0 ? u : unit_parse(STR(s)->s, STR(s)->len);
}

/* ---------------------------------------------------------------- formatting */

/* Rust's `{}` for f64: the shortest digits that round-trip, never in exponent form. */
static void fmt_shortest(double v, SB *b) {
    if (v != v) { sb_puts(b, "NaN"); return; }
    if (isinf(v)) { sb_puts(b, v < 0 ? "-inf" : "inf"); return; }
    if (v == 0) { sb_puts(b, signbit(v) ? "-0" : "0"); return; }
    char e[40];
    int prec;
    for (prec = 0; prec < 17; prec++) {
        snprintf(e, sizeof e, "%.*e", prec, v);
        if (strtod(e, NULL) == v) break;
    }
    char digits[24];
    int nd = 0;
    const char *p = e;
    if (*p == '-') { sb_putc(b, '-'); p++; }
    for (; *p && *p != 'e'; p++) if (*p != '.') digits[nd++] = *p;
    int ex = atoi(p + 1);
    while (nd > 1 && digits[nd - 1] == '0') nd--;
    if (ex < 0) {
        sb_puts(b, "0.");
        for (int i = 0; i < -ex - 1; i++) sb_putc(b, '0');
        sb_put(b, digits, (size_t)nd);
    } else {
        for (int i = 0; i <= ex; i++) sb_putc(b, i < nd ? digits[i] : '0');
        if (nd > ex + 1) { sb_putc(b, '.'); sb_put(b, digits + ex + 1, (size_t)(nd - ex - 1)); }
    }
}
static void fmt_float(double f, SB *b) {
    if (isfinite(f) && f == floor(f) && fabs(f) < 1e15) sb_printf(b, "%.1f", f);
    else fmt_shortest(f, b);
}
static void fmt_i64(int64_t v, SB *b) {
    char t[24];
    int n = 0;
    uint64_t u = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) sb_putc(b, '-');
    while (n) sb_putc(b, t[--n]);
}
static void fmt_qty(Qty *q, SB *b) {
    double v = q->unit >= 0 ? q->si / R.units[q->unit].scale : q->si;
    double r = v;
    if (v != 0 && isfinite(v)) {
        int digits = 12 - (int)ceil(log10(fabs(v)));
        if (digits < 0) digits = 0;
        if (digits > 15) digits = 15;
        double p = pow(10, digits);
        r = round(v * p) / p;
    }
    if (r == floor(r) && fabs(r) < 1e15) fmt_i64((int64_t)r, b);
    else fmt_shortest(r, b);
    sb_putc(b, ' ');
    if (q->unit >= 0) sb_puts(b, SYM(R.units[q->unit].canon));
    else dim_name(q->dim, b);
}

static const char *type_name(TV v) {
    static const char *const N[] = {"unset", "nil", "bool", "int", "float", "str", "list", "dict", "range", "fn", "fn",
                                    "quantity", "struct", "object", "machine", "machine instance", "signal", "task",
                                    "native", "thunk", "env", "fn"};
    if (v.t == T_NATIVE) {
        static const char *const D[] = {"GPIO", "I2C", "SPI", "UART", "PWM", "Servo", "PID", "LinkNode"};
        return D[((Native *)v.u.o)->kind];
    }
    return N[v.t];
}

static void to_sb(TV v, SB *b, bool repr);
static void repr_str(Str *s, SB *b) {
    sb_putc(b, '"');
    for (uint32_t i = 0; i < s->len; i++) {
        char c = s->s[i];
        if (c == '"' || c == '\\') { sb_putc(b, '\\'); sb_putc(b, c); }
        else if (c == '\n') sb_puts(b, "\\n");
        else if (c == '\t') sb_puts(b, "\\t");
        else if (c == '\r') sb_puts(b, "\\r");
        else sb_putc(b, c);
    }
    sb_putc(b, '"');
}
static void to_sb(TV v, SB *b, bool repr) {
    switch (v.t) {
    case T_NIL: sb_puts(b, "nil"); break;
    case T_BOOL: sb_puts(b, v.u.i ? "true" : "false"); break;
    case T_INT: fmt_i64(v.u.i, b); break;
    case T_FLOAT: fmt_float(v.u.f, b); break;
    case T_STR: if (repr) repr_str(STR(v), b); else sb_put(b, STR(v)->s, STR(v)->len); break;
    case T_LIST:
        sb_putc(b, '[');
        for (uint32_t i = 0; i < LIST(v)->n; i++) { if (i) sb_puts(b, ", "); to_sb(LIST(v)->v[i], b, true); }
        sb_putc(b, ']');
        break;
    case T_DICT:
        sb_putc(b, '{');
        for (uint32_t i = 0; i < DICT(v)->n; i++) {
            if (i) sb_puts(b, ", ");
            to_sb(DICT(v)->k[i], b, true);
            sb_puts(b, ": ");
            to_sb(DICT(v)->v[i], b, true);
        }
        sb_putc(b, '}');
        break;
    case T_RANGE: {
        Range *r = (Range *)v.u.o;
        fmt_i64(r->a, b); sb_puts(b, r->incl ? "..=" : ".."); fmt_i64(r->b, b);
        break;
    }
    case T_FN: sb_printf(b, "<fn %s>", SYM(((Fn *)v.u.o)->def->a)); break;
    case T_BUILTIN: case T_MODFN: sb_puts(b, "<builtin>"); break;
    case T_QTY: fmt_qty(QTY(v), b); break;
    case T_CLASS: sb_printf(b, "<struct %s>", SYM(((Class *)v.u.o)->def->a)); break;
    case T_MTYPE: sb_printf(b, "<machine %s>", SYM(((Class *)v.u.o)->def->a)); break;
    case T_OBJ: {
        Inst *in = (Inst *)v.u.o;
        Node *fields = KID(in->cls->def, 0);
        sb_puts(b, SYM(in->cls->def->a));
        sb_putc(b, '(');
        for (int i = 0; i < in->n; i++) {
            if (i) sb_puts(b, ", ");
            sb_puts(b, SYM(KID(fields, i)->a));
            sb_puts(b, ": ");
            to_sb(in->f[i], b, true);
        }
        sb_putc(b, ')');
        break;
    }
    case T_MACH: {
        Mach *m = (Mach *)v.u.o;
        sb_printf(b, "<%s in %s>", SYM(m->ty->def->a), SYM(KID(KID(m->ty->def, 1), m->state)->a));
        break;
    }
    case T_SIGNAL: sb_puts(b, "signal("); to_sb(((Signal *)v.u.o)->value, b, true); sb_putc(b, ')'); break;
    case T_TASK: {
        uint8_t s = ((Task *)v.u.o)->state;
        sb_puts(b, s == 2 ? "<task done>" : s == 3 ? "<task failed>" : "<task pending>");
        break;
    }
    case T_NATIVE: {
        Native *n = (Native *)v.u.o;
        switch (n->kind) {
        case 0: sb_printf(b, "<GPIO %d %s>", (int)n->d.gpio.pin, n->d.gpio.output ? "out" : "in"); break;
        case 1: sb_printf(b, "<I2C bus %d @ 0x%02x>", (int)n->d.i2c.bus, (unsigned)n->d.i2c.addr); break;
        case 2: sb_printf(b, "<SPI %d.%d>", (int)n->d.spi.bus, (int)n->d.spi.cs); break;
        case 3: sb_printf(b, "<UART %s @ %d>", n->d.uart.port, (int)n->d.uart.baud); break;
        case 4:
            sb_printf(b, "<PWM %d.%d ", (int)n->d.pwm.chip, (int)n->d.pwm.channel);
            fmt_shortest(1e9 / (double)n->d.pwm.period_ns, b);
            sb_printf(b, " Hz duty %.1f%%>", 100.0 * (double)n->d.pwm.duty_ns / (double)n->d.pwm.period_ns);
            break;
        case 5:
            sb_printf(b, "<Servo %d.%d ", (int)n->d.servo.pwm.chip, (int)n->d.servo.pwm.channel);
            if (n->d.servo.attached) { sb_puts(b, "at "); fmt_shortest(n->d.servo.angle_deg, b); sb_puts(b, " deg>"); }
            else sb_puts(b, "detached>");
            break;
        case 6:
            sb_puts(b, "<PID kp="); fmt_shortest(n->d.pid[0], b);
            sb_puts(b, " ki="); fmt_shortest(n->d.pid[1], b);
            sb_puts(b, " kd="); fmt_shortest(n->d.pid[2], b);
            sb_putc(b, '>');
            break;
        default: sb_puts(b, "<LinkNode>"); break;
        }
        break;
    }
    default: sb_printf(b, "<%s>", type_name(v)); break;
    }
}

/* Display form; objects with a to_str() method use it. */
static void stringify(TV v, SB *b);
static TV to_str(TV v) {
    SB b = {0};
    stringify(v, &b);
    return sb_done(&b);
}

/* ---------------------------------------------------------------- comparison */

static bool truthy(TV v) {
    switch (v.t) {
    case T_NIL: case T_UNSET: return false;
    case T_BOOL: case T_INT: return v.u.i != 0;
    case T_FLOAT: return v.u.f != 0;
    case T_STR: return STR(v)->len != 0;
    case T_LIST: return LIST(v)->n != 0;
    case T_DICT: return DICT(v)->n != 0;
    case T_RANGE: { Range *r = (Range *)v.u.o; return r->incl ? r->a <= r->b : r->a < r->b; }
    default: return true;
    }
}
static bool is_num(TV v) { return v.t == T_INT || v.t == T_FLOAT; }
static bool as_f64(TV v, double *out) {
    if (v.t == T_INT || v.t == T_BOOL) { *out = (double)v.u.i; return true; }
    if (v.t == T_FLOAT) { *out = v.u.f; return true; }
    return false;
}
static bool as_i64(TV v, int64_t *out) {
    if (v.t == T_INT || v.t == T_BOOL) { *out = v.u.i; return true; }
    if (v.t == T_FLOAT && v.u.f == floor(v.u.f)) { *out = (int64_t)v.u.f; return true; }
    return false;
}
static bool equals(TV a, TV b) {
    if (is_num(a) && is_num(b)) {
        if (a.t == T_INT && b.t == T_INT) return a.u.i == b.u.i;
        double x, y;
        as_f64(a, &x); as_f64(b, &y);
        return x == y;
    }
    if (a.t != b.t) return false;
    switch (a.t) {
    case T_NIL: return true;
    case T_BOOL: return a.u.i == b.u.i;
    case T_STR: return STR(a)->len == STR(b)->len && memcmp(STR(a)->s, STR(b)->s, STR(a)->len) == 0;
    case T_LIST: {
        if (a.u.o == b.u.o) return true;
        if (LIST(a)->n != LIST(b)->n) return false;
        for (uint32_t i = 0; i < LIST(a)->n; i++) if (!equals(LIST(a)->v[i], LIST(b)->v[i])) return false;
        return true;
    }
    case T_DICT: {
        if (a.u.o == b.u.o) return true;
        if (DICT(a)->n != DICT(b)->n) return false;
        for (uint32_t i = 0; i < DICT(a)->n; i++) {
            int j = dict_find(DICT(b), DICT(a)->k[i]);
            if (j < 0 || !equals(DICT(a)->v[i], DICT(b)->v[j])) return false;
        }
        return true;
    }
    case T_RANGE: {
        Range *x = (Range *)a.u.o, *y = (Range *)b.u.o;
        return x->a == y->a && x->b == y->b && x->incl == y->incl;
    }
    case T_QTY: {
        Qty *x = QTY(a), *y = QTY(b);
        if (!dim_eq(x->dim, y->dim)) return false;
        double m = fmax(fmax(fabs(x->si), fabs(y->si)), 1e-300);
        return fabs(x->si - y->si) <= 1e-12 * m;
    }
    case T_BUILTIN: case T_MODFN: return a.u.i == b.u.i;
    default: return a.u.o == b.u.o;
    }
}

static bool as_q(TV v, double *si, const int8_t **dim, int32_t *unit) {
    if (v.t == T_QTY) { *si = QTY(v)->si; *dim = QTY(v)->dim; *unit = QTY(v)->unit; return true; }
    if (is_num(v)) { as_f64(v, si); *dim = DIMLESS; *unit = -1; return true; }
    return false;
}

static int compare(TV a, TV b) {
    if (a.t == T_QTY || b.t == T_QTY) {
        double x, y; const int8_t *dx, *dy; int32_t ux, uy;
        if (!as_q(a, &x, &dx, &ux) || !as_q(b, &y, &dy, &uy)) fail("cannot compare %s with %s", type_name(a), type_name(b));
        bool zx = is_dimless(dx) && x == 0, zy = is_dimless(dy) && y == 0;
        if (!dim_eq(dx, dy) && !zx && !zy)
            fail("unit mismatch: cannot compare %s with %s (write the bound with a unit, e.g. 2[m/s])", describe_dim(dx), describe_dim(dy));
        if (x != x || y != y) fail("cannot compare NaN");
        return x < y ? -1 : x > y;
    }
    if (a.t == T_INT && b.t == T_INT) return a.u.i < b.u.i ? -1 : a.u.i > b.u.i;
    if (a.t == T_STR && b.t == T_STR) {
        uint32_t n = STR(a)->len < STR(b)->len ? STR(a)->len : STR(b)->len;
        int c = memcmp(STR(a)->s, STR(b)->s, n);
        if (c) return c < 0 ? -1 : 1;
        return STR(a)->len < STR(b)->len ? -1 : STR(a)->len > STR(b)->len;
    }
    if (a.t == T_LIST && b.t == T_LIST) {
        uint32_t n = LIST(a)->n < LIST(b)->n ? LIST(a)->n : LIST(b)->n;
        for (uint32_t i = 0; i < n; i++) {
            int c = compare(LIST(a)->v[i], LIST(b)->v[i]);
            if (c) return c;
        }
        return LIST(a)->n < LIST(b)->n ? -1 : LIST(a)->n > LIST(b)->n;
    }
    double x, y;
    if (as_f64(a, &x) && as_f64(b, &y)) {
        if (x != x || y != y) fail("cannot compare NaN");
        return x < y ? -1 : x > y;
    }
    fail("cannot compare %s with %s", type_name(a), type_name(b));
}

/* ---------------------------------------------------------------- operators */

static int64_t div_euclid(int64_t a, int64_t b) {
    int64_t q = a / b;
    if (a % b < 0) q = b > 0 ? q - 1 : q + 1;
    return q;
}
static int64_t rem_euclid(int64_t a, int64_t b) {
    int64_t r = a % b;
    if (r < 0) r = b < 0 ? r - b : r + b;
    return r;
}
static double frem_euclid(double a, double b) {
    double r = fmod(a, b);
    return r < 0 ? r + fabs(b) : r;
}

static TV concat(TV a, TV b) {
    SB s = {0};
    to_sb(a, &s, false);
    to_sb(b, &s, false);
    return sb_done(&s);
}

static bool contains(TV coll, TV x) {
    switch (coll.t) {
    case T_LIST:
        for (uint32_t i = 0; i < LIST(coll)->n; i++) if (equals(LIST(coll)->v[i], x)) return true;
        return false;
    case T_STR:
        if (x.t != T_STR) fail("'in <str>' requires a string on the left");
        return strstr(STR(coll)->s, STR(x)->s) != NULL;
    case T_DICT: return dict_find(DICT(coll), x) >= 0;
    case T_RANGE: {
        Range *r = (Range *)coll.u.o;
        int64_t i;
        if (!as_i64(x, &i)) return false;
        return i >= r->a && (r->incl ? i <= r->b : i < r->b);
    }
    default: fail("'in' not supported for %s", type_name(coll));
    }
}

static TV quantity_binary(TV a, int op, TV b) {
    double x, y; const int8_t *dx, *dy; int32_t ux, uy;
    if (!as_q(a, &x, &dx, &ux) || !as_q(b, &y, &dy, &uy)) {
        if (op == OP_EQ) return mk_bool(false);
        if (op == OP_NE) return mk_bool(true);
        if (op == OP_ADD && (a.t == T_STR || b.t == T_STR)) return concat(a, b);
        fail("unsupported operand types for %s: %s and %s", OP_TEXT[op], type_name(a), type_name(b));
    }
    int8_t d[8];
    switch (op) {
    case OP_ADD: case OP_SUB:
        if (!dim_eq(dx, dy)) {
            if (is_dimless(dy) && y == 0) return a;
            if (is_dimless(dx) && x == 0 && op == OP_ADD) return b;
            fail("unit mismatch: cannot apply '%s' to %s and %s", OP_TEXT[op], describe_dim(dx), describe_dim(dy));
        }
        return mk_qty(op == OP_ADD ? x + y : x - y, dx, is_dimless(dx) ? uy : (ux >= 0 ? ux : uy));
    case OP_MUL:
        for (int i = 0; i < 8; i++) d[i] = (int8_t)(dx[i] + dy[i]);
        return mk_qty(x * y, d, is_dimless(dy) ? ux : is_dimless(dx) ? uy : -1);
    case OP_DIV:
        if (y == 0) fail("division by zero");
        for (int i = 0; i < 8; i++) d[i] = (int8_t)(dx[i] - dy[i]);
        return mk_qty(x / y, d, is_dimless(dy) ? ux : -1);
    case OP_MOD:
        if (!dim_eq(dx, dy)) fail("unit mismatch: cannot apply '%%' to %s and %s", describe_dim(dx), describe_dim(dy));
        return mk_qty(frem_euclid(x, y), dx, ux >= 0 ? ux : uy);
    case OP_POW: {
        if (!is_dimless(dy) || y != floor(y)) fail("a quantity can only be raised to an integer power");
        for (int i = 0; i < 8; i++) d[i] = (int8_t)(dx[i] * (int)y);
        return mk_qty(pow(x, (int)y), d, -1);
    }
    case OP_EQ: return mk_bool(equals(a, b));
    case OP_NE: return mk_bool(!equals(a, b));
    case OP_LT: return mk_bool(compare(a, b) < 0);
    case OP_LE: return mk_bool(compare(a, b) <= 0);
    case OP_GT: return mk_bool(compare(a, b) > 0);
    case OP_GE: return mk_bool(compare(a, b) >= 0);
    default: fail("operator '%s' is not defined for quantities", OP_TEXT[op]);
    }
}

static void overflow(TV a, int op, TV b) {
    SB s = {0};
    sb_puts(&s, "integer overflow in ");
    to_sb(a, &s, false); sb_putc(&s, ' '); sb_puts(&s, OP_TEXT[op]); sb_putc(&s, ' '); to_sb(b, &s, false);
    char buf[160];
    snprintf(buf, sizeof buf, "%s", s.p);
    free(s.p);
    fail("%s", buf);
}

static TV binary(TV a, int op, TV b) {
    if (a.t == T_QTY || b.t == T_QTY) return quantity_binary(a, op, b);
    if (op == OP_EQ) return mk_bool(equals(a, b));
    if (op == OP_NE) return mk_bool(!equals(a, b));
    if (a.t == T_INT && b.t == T_INT) {
        int64_t x = a.u.i, y = b.u.i, r;
        switch (op) {
        case OP_ADD: if (__builtin_add_overflow(x, y, &r)) overflow(a, op, b); return mk_int(r);
        case OP_SUB: if (__builtin_sub_overflow(x, y, &r)) overflow(a, op, b); return mk_int(r);
        case OP_MUL: if (__builtin_mul_overflow(x, y, &r)) overflow(a, op, b); return mk_int(r);
        case OP_DIV: if (y == 0) fail("division by zero"); if (x == INT64_MIN && y == -1) overflow(a, op, b); return mk_int(div_euclid(x, y));
        case OP_MOD: if (y == 0) fail("division by zero"); if (y == -1) return mk_int(0); return mk_int(rem_euclid(x, y));
        case OP_POW:
            if (y >= 0) {
                r = 1;
                for (int64_t i = 0; i < y; i++) if (__builtin_mul_overflow(r, x, &r)) overflow(a, op, b);
                return mk_int(r);
            }
            break;
        case OP_AND: return mk_int(x & y);
        case OP_OR: return mk_int(x | y);
        case OP_XOR: return mk_int(x ^ y);
        case OP_SHL: if (y < 0 || y > 63) overflow(a, op, b); return mk_int((int64_t)((uint64_t)x << y));
        case OP_SHR: if (y < 0 || y > 63) overflow(a, op, b); return mk_int(x >> y);
        default: break;
        }
    }
    if (is_num(a) && is_num(b) && op >= OP_ADD && op <= OP_POW) {
        double x, y;
        as_f64(a, &x); as_f64(b, &y);
        switch (op) {
        case OP_ADD: return mk_float(x + y);
        case OP_SUB: return mk_float(x - y);
        case OP_MUL: return mk_float(x * y);
        case OP_DIV: if (y == 0) fail("division by zero"); return mk_float(x / y);
        case OP_MOD: return mk_float(frem_euclid(x, y));
        default: return mk_float(pow(x, y));
        }
    }
    if (op == OP_ADD && (a.t == T_STR || b.t == T_STR)) return concat(a, b);
    if (op == OP_ADD && a.t == T_LIST && b.t == T_LIST) {
        List *l = list_new(LIST(a)->n + LIST(b)->n);
        memcpy(l->v, LIST(a)->v, LIST(a)->n * sizeof(TV));
        memcpy(l->v + LIST(a)->n, LIST(b)->v, LIST(b)->n * sizeof(TV));
        l->n = LIST(a)->n + LIST(b)->n;
        return mk_obj(&l->h);
    }
    if (op == OP_MUL && ((a.t == T_STR && b.t == T_INT) || (a.t == T_INT && b.t == T_STR))) {
        Str *s = a.t == T_STR ? STR(a) : STR(b);
        int64_t n = a.t == T_INT ? a.u.i : b.u.i;
        SB sb = {0};
        for (int64_t i = 0; i < n; i++) sb_put(&sb, s->s, s->len);
        return sb_done(&sb);
    }
    if (op == OP_MUL && ((a.t == T_LIST && b.t == T_INT) || (a.t == T_INT && b.t == T_LIST))) {
        List *src = a.t == T_LIST ? LIST(a) : LIST(b);
        int64_t n = a.t == T_INT ? a.u.i : b.u.i;
        List *l = list_new(0);
        for (int64_t i = 0; i < n; i++) for (uint32_t j = 0; j < src->n; j++) list_push(l, src->v[j]);
        return mk_obj(&l->h);
    }
    switch (op) {
    case OP_LT: return mk_bool(compare(a, b) < 0);
    case OP_LE: return mk_bool(compare(a, b) <= 0);
    case OP_GT: return mk_bool(compare(a, b) > 0);
    case OP_GE: return mk_bool(compare(a, b) >= 0);
    case OP_IN: return mk_bool(contains(b, a));
    case OP_NOTIN: return mk_bool(!contains(b, a));
    default: break;
    }
    fail("unsupported operand types for %s: %s and %s", OP_TEXT[op], type_name(a), type_name(b));
}

static TV unary(int op, TV v) {
    if (op == OP_BANG || op == OP_NOT) return mk_bool(!truthy(v));
    if (op == OP_SUB) {
        if (v.t == T_INT) { if (v.u.i == INT64_MIN) fail("integer overflow"); return mk_int(-v.u.i); }
        if (v.t == T_FLOAT) return mk_float(-v.u.f);
        if (v.t == T_QTY) return mk_qty(-QTY(v)->si, QTY(v)->dim, QTY(v)->unit);
    }
    if (op == OP_TILDE && v.t == T_INT) return mk_int(~v.u.i);
    fail("bad operand type for unary %s: %s", OP_TEXT[op], type_name(v));
}

/* ---------------------------------------------------------------- indexing */

static uint32_t norm_index(TV i, uint32_t len) {
    int64_t x;
    if (!as_i64(i, &x)) fail("index must be an integer, got %s", type_name(i));
    int64_t idx = x < 0 ? (int64_t)len + x : x;
    if (idx < 0 || idx >= (int64_t)len) fail("index %lld out of range for length %u", (long long)x, (unsigned)len);
    return (uint32_t)idx;
}
static void slice_bounds(Range *r, uint32_t len, uint32_t *s, uint32_t *e) {
    int64_t a = r->a < 0 ? (int64_t)len + r->a : r->a;
    int64_t b = r->incl ? r->b + 1 : r->b;
    if (b < 0) b = (int64_t)len + b;
    if (a < 0) a = 0;
    if (a > (int64_t)len) a = len;
    if (b < 0) b = 0;
    if (b > (int64_t)len) b = len;
    if (b < a) b = a;
    *s = (uint32_t)a;
    *e = (uint32_t)b;
}
/* Strings are UTF-8; indexing, slicing and iteration count characters, as on the host. */
static size_t u8_count(const char *s, size_t n) {
    size_t c = 0;
    for (size_t i = 0; i < n; i++) c += ((unsigned char)s[i] & 0xC0) != 0x80;
    return c;
}
static size_t u8_offset(const char *s, size_t n, size_t chars) { /* byte offset of character `chars` */
    size_t i = 0;
    while (i < n && chars) {
        i++;
        while (i < n && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
        chars--;
    }
    return i;
}
static TV index_value(TV o, TV i) {
    uint32_t s, e;
    switch (o.t) {
    case T_LIST:
        if (i.t == T_RANGE) { slice_bounds((Range *)i.u.o, LIST(o)->n, &s, &e); return list_from(LIST(o)->v + s, e - s); }
        return LIST(o)->v[norm_index(i, LIST(o)->n)];
    case T_STR:
    {
        const char *p = STR(o)->s;
        size_t bytes = STR(o)->len, chars = u8_count(p, bytes);
        if (i.t == T_RANGE) {
            slice_bounds((Range *)i.u.o, (uint32_t)chars, &s, &e);
            size_t a = u8_offset(p, bytes, s), b = u8_offset(p, bytes, e);
            return str_n(p + a, b - a);
        }
        size_t a = u8_offset(p, bytes, norm_index(i, (uint32_t)chars));
        return str_n(p + a, u8_offset(p + a, bytes - a, 1));
    }
    case T_DICT: {
        int j = dict_find(DICT(o), i);
        if (j < 0) {
            SB b = {0};
            to_sb(i, &b, true);
            char buf[120];
            snprintf(buf, sizeof buf, "%s", b.p);
            free(b.p);
            fail("key %s not found", buf);
        }
        return DICT(o)->v[j];
    }
    case T_RANGE: {
        Range *r = (Range *)o.u.o;
        int64_t len = (r->incl ? r->b - r->a + 1 : r->b - r->a);
        return mk_int(r->a + norm_index(i, len < 0 ? 0 : (uint32_t)len));
    }
    default: fail("%s is not indexable", type_name(o));
    }
}
static void set_index(TV o, TV i, TV v) {
    if (o.t == T_LIST) LIST(o)->v[norm_index(i, LIST(o)->n)] = v;
    else if (o.t == T_DICT) dict_set(DICT(o), i, v);
    else fail("%s does not support item assignment", type_name(o));
}

/* Items of an iterable, as a new list. For dicts: keys, or [key, value] pairs when arity > 1. */
static TV iterate(TV v, int arity) {
    switch (v.t) {
    case T_RANGE: {
        Range *r = (Range *)v.u.o;
        int64_t end = r->incl ? r->b + 1 : r->b;
        List *l = list_new(end > r->a ? (uint32_t)(end - r->a) : 0);
        for (int64_t i = r->a; i < end; i++) list_push(l, mk_int(i));
        return mk_obj(&l->h);
    }
    case T_LIST: return list_from(LIST(v)->v, LIST(v)->n);
    case T_STR: {
        List *l = list_new(STR(v)->len);
        push(mk_obj(&l->h));
        for (size_t i = 0; i < STR(v)->len;) {
            size_t k = u8_offset(STR(v)->s + i, STR(v)->len - i, 1);
            list_push(l, str_n(STR(v)->s + i, k));
            i += k;
        }
        R.sp--;
        return mk_obj(&l->h);
    }
    case T_DICT: {
        List *l = list_new(DICT(v)->n);
        push(mk_obj(&l->h));
        for (uint32_t i = 0; i < DICT(v)->n; i++) {
            if (arity > 1) { TV pair[2] = {DICT(v)->k[i], DICT(v)->v[i]}; list_push(l, list_from(pair, 2)); }
            else list_push(l, DICT(v)->k[i]);
        }
        R.sp--;
        return mk_obj(&l->h);
    }
    default: fail("cannot iterate over %s", type_name(v));
    }
}
/* ---------------------------------------------------------------- program loader */

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* The image is used where it lies: only the lookup caches and the unit table are copied. */
static void load(const uint8_t *p, size_t len) {
    if (len < 40 || memcmp(p, "TDYN\x02", 5) != 0) fail("not a Tulpa program image (built by a different tulpa version?)");
    if (((uintptr_t)p & 7) != 0) fail("the program image must be 8-byte aligned");
    uint32_t nsyms = rd32(p + 8), nunits = rd32(p + 12), nmodules = rd32(p + 16), nnodes = rd32(p + 20);
    uint32_t nkids = rd32(p + 24), nnums = rd32(p + 28), npaths = rd32(p + 32), nstr = rd32(p + 36);
    const uint8_t *q = p + 40;
    R.nums = q;
    q += (size_t)nnums * 8;
    R.units = xmalloc((nunits + 1) * sizeof(UnitDef));
    memcpy(R.units, q, (size_t)nunits * sizeof(UnitDef));
    R.nunits = (int)nunits;
    q += (size_t)nunits * 24;
    R.roots = (const uint32_t *)(const void *)q;
    q += (size_t)nmodules * 4;
    R.sym_off = (const uint32_t *)(const void *)q;
    q += (size_t)nsyms * 4;
    R.nodes = (Node *)(const void *)q;
    q += (size_t)nnodes * 16;
    R.kids = (const uint32_t *)(const void *)q;
    q += (size_t)nkids * 4;
    R.lines = (const uint16_t *)(const void *)q;
    q += (size_t)nnodes * 2;
    R.strs = (const char *)q;
    if ((size_t)(q - p) + nstr > len) fail("truncated program image");
    R.nsyms_image = R.nsyms = (int)nsyms;
    R.sym_builtin = xmalloc((nsyms + 1) * sizeof(int16_t));
    R.symstr = xmalloc((nsyms + 1) * sizeof(Obj *));
    for (uint32_t i = 0; i < nsyms; i++) {
        R.sym_builtin[i] = (int16_t)global_find(sym_name((int32_t)i));
        R.symstr[i] = NULL;
    }
    R.path_cache = xmalloc((npaths + 1) * sizeof(int16_t));
    for (uint32_t i = 0; i < npaths; i++) R.path_cache[i] = -2;
    R.nmodules = (int)nmodules;
    R.module_vals = xmalloc((nmodules + 1) * sizeof(TV));
    R.module_state = xmalloc(nmodules + 1);
    for (uint32_t i = 0; i < nmodules; i++) {
        R.module_vals[i] = UNSET;
        R.module_state[i] = 0;
    }
}
#define MODULE(i) (&R.nodes[R.roots[i]])
static int64_t num_i(Node *n) { int64_t v; memcpy(&v, R.nums + (size_t)n->u * 8, 8); return v; }
static double num_f(Node *n) { double v; memcpy(&v, R.nums + (size_t)n->u * 8, 8); return v; }

/* ---------------------------------------------------------------- small helpers */

#define KEEP(v) push(v)
#define EV(dst, node) do { dst = eval(node, e); if (R.ctl) { R.sp = base; return NIL; } } while (0)

static TV sym_str(int32_t s) {
    if (!R.symstr[s]) R.symstr[s] = str_c(SYM(s)).u.o;
    return mk_obj(R.symstr[s]);
}
static void repr_buf(TV v, char *out, size_t n) {
    SB b = {0};
    to_sb(v, &b, true);
    snprintf(out, n, "%s", b.p ? b.p : "");
    free(b.p);
}
static void show_buf(TV v, char *out, size_t n) {
    SB b = {0};
    to_sb(v, &b, false);
    snprintf(out, n, "%s", b.p ? b.p : "");
    free(b.p);
}
static bool callable(TV v) { return v.t == T_FN || v.t == T_BUILTIN; }

static TV fn_new(Node *def, Env *env) {
    Fn *f = (Fn *)alloc(T_FN, sizeof(Fn));
    f->def = def;
    f->env = env;
    return mk_obj(&f->h);
}

static bool seconds_of(TV v, double *out) {
    static const int8_t T[8] = {0, 0, 1};
    if (v.t == T_QTY) { if (!dim_eq(QTY(v)->dim, T)) return false; *out = QTY(v)->si; return true; }
    return as_f64(v, out);
}
static bool radians_of(TV v, double *out) {
    static const int8_t A[8] = {0, 0, 0, 0, 0, 0, 0, 1};
    if (v.t == T_QTY) { if (!dim_eq(QTY(v)->dim, A)) return false; *out = QTY(v)->si; return true; }
    return as_f64(v, out);
}

/* ---------------------------------------------------------------- types */

static bool satisfies(Node *impls, int32_t want) {
    int32_t todo[24];
    int n = 0, seen = 0;
    for (int i = 0; i < impls->n && n < 24; i++) todo[n++] = KID(impls, i)->a;
    while (seen < n) {
        int32_t name = todo[seen++];
        if (name == want) return true;
        for (int i = 0; i < R.nifaces; i++)
            if (R.ifaces[i]->a == name) {
                Node *ext = KID(R.ifaces[i], 0);
                for (int j = 0; j < ext->n && n < 24; j++) {
                    bool dup = false;
                    for (int k = 0; k < n; k++) dup |= todo[k] == KID(ext, j)->a;
                    if (!dup) todo[n++] = KID(ext, j)->a;
                }
            }
    }
    return false;
}
/* Whether interface `name` is, or extends, `want`. */
static bool iface_is(int32_t name, int32_t want) {
    if (name == want) return true;
    for (int i = 0; i < R.nifaces; i++)
        if (R.ifaces[i]->a == name) return satisfies(KID(R.ifaces[i], 0), want);
    return false;
}
static bool is_iface(int32_t name) {
    for (int i = 0; i < R.nifaces; i++) if (R.ifaces[i]->a == name) return true;
    return false;
}

static bool type_matches(Node *ty, TV v) {
    bool optional = ty->b > 0, ok = false;
    if (ty->k == K_TUNIT) ok = v.t == T_QTY && dim_eq(QTY(v)->dim, R.units[ty->a].dim);
    else {
        const char *n = SYM(ty->a);
        if (!strcmp(n, "any")) ok = true;
        else if (!strcmp(n, "int")) ok = v.t == T_INT;
        else if (!strcmp(n, "float")) ok = v.t == T_FLOAT;
        else if (!strcmp(n, "num") || !strcmp(n, "number")) ok = is_num(v);
        else if (!strcmp(n, "str")) ok = v.t == T_STR;
        else if (!strcmp(n, "bool")) ok = v.t == T_BOOL;
        else if (!strcmp(n, "list")) ok = v.t == T_LIST;
        else if (!strcmp(n, "dict")) ok = v.t == T_DICT;
        else if (!strcmp(n, "fn")) ok = callable(v) || v.t == T_CLASS;
        else if (!strcmp(n, "nil")) ok = v.t == T_NIL;
        else if (!strcmp(n, "task")) ok = v.t == T_TASK;
        else if (!strcmp(n, "range")) ok = v.t == T_RANGE;
        else if (!strcmp(n, "quantity")) ok = v.t == T_QTY;
        else if (!strcmp(n, "signal")) ok = v.t == T_SIGNAL;
        else if (v.t == T_OBJ) {
            Node *def = ((Inst *)v.u.o)->cls->def;
            ok = def->a == ty->a || (is_iface(ty->a) && satisfies(KID(def, 3), ty->a));
        } else if (v.t == T_MACH) ok = ((Mach *)v.u.o)->ty->def->a == ty->a;
        else if (v.t == T_NATIVE) ok = !strcmp(type_name(v), n);
    }
    return ok || (optional && v.t == T_NIL);
}
__attribute__((noinline)) static void check_type(Node *ty, TV v, const char *what) {
    if (type_matches(ty, v)) return;
    char want[80], got[120], hint[120] = "", shown[64];
    const char *opt = ty->b > 0 ? "?" : "";
    if (ty->k == K_TUNIT) {
        char kind[48];
        snprintf(kind, sizeof kind, "%s", describe_dim(R.units[ty->a].dim));
        char *br = strstr(kind, " [");
        if (br) *br = 0;
        snprintf(want, sizeof want, "[%s] (%s)%s", SYM(R.units[ty->a].canon), kind, opt);
    } else snprintf(want, sizeof want, "%s%s", SYM(ty->a), opt);
    if (v.t == T_QTY) {
        show_buf(v, shown, sizeof shown);
        snprintf(got, sizeof got, "%s = %s", describe_dim(QTY(v)->dim), shown);
    } else {
        repr_buf(v, shown, sizeof shown);
        snprintf(got, sizeof got, "%s %s", type_name(v), shown);
    }
    if (ty->k == K_TUNIT && is_num(v)) {
        show_buf(v, shown, sizeof shown);
        snprintf(hint, sizeof hint, " (did you mean %s[%s]?)", shown, SYM(R.units[ty->a].canon));
    }
    fail("type error: %s expects %s, got %s%s", what, want, got, hint);
}

/* ---------------------------------------------------------------- calls */

static void hoist(Node *b, Env *e) {
    for (int i = 0; i < b->n; i++) {
        Node *s = KID(b, i);
        if (s->k == K_FN) define(e, s->a, fn_new(s, e), false);
        else if (s->k == K_MACRODEF) {
            int j;
            for (j = 0; j < R.nmacros; j++) if (R.macros[j].name == s->a) break;
            if (j == R.nmacros) R.macros = xrealloc(R.macros, ++R.nmacros * sizeof *R.macros);
            R.macros[j].name = s->a;
            R.macros[j].def = s;
        }
    }
}

/* Set at build time: whether the block declares names of its own. */
static bool needs_scope(Node *b) { return b->numt != 2; }
static TV run_block(Node *b, Env *e) {
    hoist(b, e);
    TV last = NIL;
    for (int i = 0; i < b->n; i++) {
        last = eval(KID(b, i), e);
        if (R.ctl) return NIL;
    }
    return last;
}
static TV exec_block(Node *b, Env *parent) {
    if (!needs_scope(b)) return run_block(b, parent);
    Env *e = env_new(parent);
    push(mk_obj(&e->h));
    TV r = run_block(b, e);
    R.sp--;
    return r;
}

#define NOINLINE __attribute__((noinline))
/* Error paths live in their own functions so the interpreter's recursive frames stay small. */
static NOINLINE void arity_error(Node *def, int required, int argc) {
    char want[24];
    int np = KID(def, 0)->n;
    if (required == np) snprintf(want, sizeof want, "%d", required);
    else snprintf(want, sizeof want, "%d..%d", required, np);
    fail("%s() takes %s argument%s, got %d", SYM(def->a), want, np == 1 ? "" : "s", argc);
}
static NOINLINE void no_param_error(Node *def, int32_t kw) {
    Node *params = KID(def, 0);
    SB b = {0};
    sb_puts(&b, "");
    for (int j = 0; j < params->n; j++) { if (j) sb_puts(&b, ", "); sb_puts(&b, SYM(KID(params, j)->a)); }
    char names[120];
    snprintf(names, sizeof names, "%s", b.p);
    free(b.p);
    fail("%s() has no parameter '%s' (parameters: %s)", SYM(def->a), SYM(kw), names);
}
static NOINLINE void check_named(Node *ty, TV v, const char *fmt, const char *x, const char *y) {
    if (ty->k == K_NONE || type_matches(ty, v)) return;
    char what[96];
    snprintf(what, sizeof what, fmt, x, y);
    check_type(ty, v, what);
}
static NOINLINE void check_ensures(Node *def, Env *closure, Env *env, TV *initial, TV value) {
    Node *params = KID(def, 0), *ens = KID(def, 2);
    Env *post = env_new(closure);
    push(mk_obj(&post->h));
    char prime[72];
    for (int i = 0; i < params->n; i++) {
        int32_t pn = KID(params, i)->a;
        TV *fin = lookup(env, pn);
        snprintf(prime, sizeof prime, "%s'", SYM(pn));
        define(post, pn, initial[i], false);
        define(post, intern(prime), fin ? *fin : NIL, false);
    }
    define(post, R.s_result, value, false);
    for (int i = 0; i < ens->n; i++)
        if (!truthy(eval(KID(KID(ens, i), 0), post))) {
            char shown[80];
            repr_buf(value, shown, sizeof shown);
            fail("postcondition violated in %s(): ensure %s (result' = %s)", SYM(def->a), SYM(KID(ens, i)->a), shown);
        }
    R.sp--;
}

/* The C stack is the real limit on recursion depth, so it is checked on every call. */
static NOINLINE void stack_check(void) {
    char here;
    size_t used = R.stack_base > &here ? (size_t)(R.stack_base - &here) : (size_t)(&here - R.stack_base);
    if (used > R.stack_limit) fail("stack overflow: calls nested too deeply for this board's stack (%u bytes)", (unsigned)R.stack_limit);
}

static NOINLINE TV call_def(Node *def, Env *closure, int argc, TV *argv, int nkw, int32_t *kwn, TV *kwv) {
    Node *params = KID(def, 0);
    int np = params->n, required = 0, base = R.sp;
    for (int i = 0; i < np; i++) required += KID(KID(params, i), 0)->k == K_NONE;
    if ((!nkw && argc < required) || argc > np) arity_error(def, required, argc);
    for (int i = 0; i < np; i++) push(i < argc ? argv[i] : UNSET);
    TV *slot = &R.stack[base];
    for (int k = 0; k < nkw; k++) {
        int i;
        for (i = 0; i < np; i++) if (KID(params, i)->a == kwn[k]) break;
        if (i == np) no_param_error(def, kwn[k]);
        if (i < argc) fail("%s() got multiple values for '%s'", SYM(def->a), SYM(kwn[k]));
        slot[i] = kwv[k];
    }
    if (R.depth >= TULPA_DYN_DEPTH) fail("maximum recursion depth (%d) exceeded", TULPA_DYN_DEPTH);
    stack_check();
    Env *env = env_new(closure);
    push(mk_obj(&env->h));
    for (int i = 0; i < np; i++) {
        Node *p = KID(params, i);
        TV v = slot[i];
        if (v.t == T_UNSET) {
            if (KID(p, 0)->k == K_NONE) fail("%s() missing argument '%s'", SYM(def->a), SYM(p->a));
            v = eval(KID(p, 0), env);
        }
        if (KID(p, 1)->k != K_NONE) check_named(KID(p, 1), v, "%s() parameter '%s'", SYM(def->a), SYM(p->a));
        define(env, p->a, v, false);
        slot[i] = v; /* the initial value, for postconditions */
    }
    Node *req = KID(def, 1);
    for (int i = 0; i < req->n; i++)
        if (!truthy(eval(KID(KID(req, i), 0), env)))
            fail("precondition violated in %s(): require %s", SYM(def->a), SYM(KID(req, i)->a));
    R.depth++;
    safepoint();
    TV value = run_block(KID(def, 4), env);
    R.depth--;
    if (R.ctl == C_RET) { value = R.ret; R.ret = NIL; R.ctl = C_NONE; }
    else if (R.ctl) { R.ctl = C_NONE; fail("'break' or 'continue' outside of a loop"); }
    push(value);
    if (KID(def, 3)->k != K_NONE) check_named(KID(def, 3), value, "%s() return value%s", SYM(def->a), "");
    if (KID(def, 2)->n) check_ensures(def, closure, env, slot, value);
    R.sp = base;
    return value;
}

static TV construct(Class *c, int argc, TV *argv, int nkw, int32_t *kwn, TV *kwv);
static TV instantiate(Class *c, int argc, TV *argv, int nkw, int32_t *kwn, TV *kwv);

static TV call(TV f, int argc, TV *argv, int nkw, int32_t *kwn, TV *kwv) {
    switch (f.t) {
    case T_FN: return call_def(((Fn *)f.u.o)->def, ((Fn *)f.u.o)->env, argc, argv, nkw, kwn, kwv);
    case T_BUILTIN:
        if (nkw) fail("builtin %s() does not take keyword arguments", builtin_name((int)f.u.i));
        return builtin_call((int)f.u.i, argc, argv);
    case T_CLASS: return construct((Class *)f.u.o, argc, argv, nkw, kwn, kwv);
    case T_MTYPE: return instantiate((Class *)f.u.o, argc, argv, nkw, kwn, kwv);
    default: fail("%s is not callable", type_name(f));
    }
}
static TV call1(TV f, TV a) { return call(f, 1, &a, 0, NULL, NULL); }
static TV call2(TV f, TV a, TV b) {
    TV v[2] = {a, b};
    return call(f, 2, v, 0, NULL, NULL);
}

/* ---------------------------------------------------------------- structs */

static Node *find_method(Node *def, int32_t name) {
    Node *ms = KID(def, 1);
    for (int i = 0; i < ms->n; i++) if (KID(ms, i)->a == name) return KID(ms, i);
    return NULL;
}
static int field_ix(Node *def, int32_t name) {
    Node *fs = KID(def, 0);
    for (int i = 0; i < fs->n; i++) if (KID(fs, i)->a == name) return i;
    return -1;
}
/* Calls a method, passing `self` when the method declares it. */
static TV call_with_self(Node *m, Env *env, TV self, int argc, TV *argv, int nkw, int32_t *kwn, TV *kwv) {
    Node *ps = KID(m, 0);
    if (!ps->n || KID(ps, 0)->a != R.s_self) return call_def(m, env, argc, argv, nkw, kwn, kwv);
    int base = R.sp;
    push(self);
    for (int i = 0; i < argc; i++) push(argv[i]);
    TV r = call_def(m, env, argc + 1, &R.stack[base], nkw, kwn, kwv);
    R.sp = base;
    return r;
}

NOINLINE static void check_invariants(TV o, const char *prefix) {
    Inst *in = (Inst *)o.u.o;
    Node *invs = KID(in->cls->def, 2);
    if (!invs->n) return;
    Env *scope = env_new(in->cls->env);
    push(mk_obj(&scope->h));
    define(scope, R.s_self, o, false);
    for (int i = 0; i < invs->n; i++)
        if (!truthy(eval(KID(KID(invs, i), 0), scope))) {
            char now[120];
            show_buf(o, now, sizeof now);
            fail("%sstruct invariant violated for %s: %s (now %s)", prefix, SYM(in->cls->def->a), SYM(KID(invs, i)->a), now);
        }
    R.sp--;
}

NOINLINE static TV construct(Class *c, int argc, TV *argv, int nkw, int32_t *kwn, TV *kwv) {
    Node *def = c->def, *fs = KID(def, 0);
    const char *name = SYM(def->a);
    int base = R.sp;
    if (argc > fs->n) fail("%s() takes at most %d field values, got %d", name, fs->n, argc);
    for (int k = 0; k < nkw; k++)
        if (field_ix(def, kwn[k]) < 0) {
            SB b = {0};
            for (int j = 0; j < fs->n; j++) { if (j) sb_puts(&b, ", "); sb_puts(&b, SYM(KID(fs, j)->a)); }
            char names[120];
            snprintf(names, sizeof names, "%s", b.p ? b.p : "");
            free(b.p);
            fail("%s has no field '%s' (fields: %s)", name, SYM(kwn[k]), names);
        }
    Env *scope = env_new(c->env);
    push(mk_obj(&scope->h));
    Inst *in = (Inst *)alloc(T_OBJ, sizeof(Inst) + fs->n * sizeof(TV));
    in->cls = c;
    for (int i = 0; i < fs->n; i++) in->f[i] = NIL;
    in->n = (uint16_t)fs->n;
    TV obj = mk_obj(&in->h);
    push(obj);
    for (int i = 0; i < fs->n; i++) {
        Node *p = KID(fs, i);
        TV v = UNSET;
        if (i < argc) v = argv[i];
        for (int k = 0; k < nkw; k++)
            if (kwn[k] == p->a) {
                if (v.t != T_UNSET) fail("%s(): field '%s' given twice", name, SYM(p->a));
                v = kwv[k];
            }
        if (v.t == T_UNSET) {
            if (KID(p, 0)->k == K_NONE) fail("%s(): missing field '%s'", name, SYM(p->a));
            v = eval(KID(p, 0), scope);
        }
        check_named(KID(p, 1), v, "%s.%s", name, SYM(p->a));
        define(scope, p->a, v, false);
        in->f[i] = v;
    }
    char prefix[80];
    snprintf(prefix, sizeof prefix, "constructing %s: ", name);
    check_invariants(obj, prefix);
    Node *init = find_method(def, R.s_init);
    if (init) {
        call_def(init, c->env, 1, &obj, 0, NULL, NULL);
        check_invariants(obj, "");
    }
    R.sp = base;
    return obj;
}

/* ---------------------------------------------------------------- state machines */

static bool has_reactive(void) { return R.nrules || R.nmonitors || R.ndeadlines; }

NOINLINE static TV instantiate(Class *c, int argc, TV *argv, int nkw, int32_t *kwn, TV *kwv) {
    Node *def = c->def, *params = KID(def, 0);
    const char *name = SYM(def->a);
    int np = params->n, base = R.sp;
    if (argc > np) fail("%s() takes %d argument(s), got %d", name, np, argc);
    for (int i = 0; i < np; i++) push(i < argc ? argv[i] : UNSET);
    TV *slot = &R.stack[base];
    for (int k = 0; k < nkw; k++) {
        int i;
        for (i = 0; i < np; i++) if (KID(params, i)->a == kwn[k]) break;
        if (i == np) fail("%s() has no parameter '%s'", name, SYM(kwn[k]));
        if (i < argc) fail("%s() got multiple values for '%s'", name, SYM(kwn[k]));
        slot[i] = kwv[k];
    }
    Env *env = env_new(c->env);
    push(mk_obj(&env->h));
    for (int i = 0; i < np; i++) {
        Node *p = KID(params, i);
        TV v = slot[i];
        if (v.t == T_UNSET) {
            if (KID(p, 0)->k == K_NONE) fail("%s() missing argument '%s'", name, SYM(p->a));
            v = eval(KID(p, 0), env);
        }
        check_named(KID(p, 1), v, "%s() parameter '%s'", name, SYM(p->a));
        define(env, p->a, v, false);
    }
    Mach *m = (Mach *)alloc(T_MACH, sizeof(Mach));
    m->ty = c;
    m->env = env;
    TV mv = mk_obj(&m->h);
    push(mv);
    m->history = list_new(4);
    list_push(m->history, sym_str(KID(KID(def, 1), 0)->a));
    define(env, R.s_self, mv, false);
    Node *enter = KID(KID(KID(def, 1), 0), 0);
    if (enter->k != K_NONE) { exec_block(enter, env); R.ctl = C_NONE; }
    R.sp = base;
    return mv;
}

static bool is_event(Node *def, int32_t ev) {
    Node *states = KID(def, 1), *global = KID(def, 2);
    for (int s = 0; s < states->n; s++)
        for (int t = 2; t < KID(states, s)->n; t++) if (KID(KID(states, s), t)->a == ev) return true;
    for (int t = 0; t < global->n; t++) if (KID(global, t)->a == ev) return true;
    return false;
}

/* First enabled transition for `ev`; its scope (holding the event arguments) is left on the stack. */
static Node *pick_transition(Mach *m, int32_t ev, int argc, TV *argv, Env **scope_out) {
    Node *def = m->ty->def, *st = KID(KID(def, 1), m->state), *global = KID(def, 2);
    int total = (st->n - 2) + global->n;
    for (int k = 0; k < total; k++) {
        Node *t = k < st->n - 2 ? KID(st, k + 2) : KID(global, k - (st->n - 2));
        if (t->a != ev) continue;
        Node *ps = KID(t, 0);
        if (ps->n != argc) fail("event '%s' expects %d argument(s), got %d", SYM(ev), ps->n, argc);
        Env *scope = env_new(m->env);
        push(mk_obj(&scope->h));
        for (int i = 0; i < argc; i++) define(scope, KID(ps, i)->a, argv[i], false);
        if (KID(t, 1)->k == K_NONE || truthy(eval(KID(t, 1), scope))) { *scope_out = scope; return t; }
        R.sp--;
    }
    return NULL;
}

static bool machine_send(Mach *m, int32_t ev, int argc, TV *argv) {
    int base = R.sp;
    Env *scope;
    Node *t = ev < 0 ? NULL : pick_transition(m, ev, argc, argv, &scope);
    if (!t) return false;
    Node *def = m->ty->def, *states = KID(def, 1);
    Node *action = KID(t, 2);
    if (!num_i(KID(t, 3))) { /* no target: an internal transition */
        if (action->k != K_NONE) run_block(action, scope);
    } else {
        int to = 0;
        while (to < states->n && KID(states, to)->a != t->b) to++;
        if (to == states->n) fail("machine %s has no state '%s'", SYM(def->a), SYM(t->b));
        Node *exit_ = KID(KID(states, m->state), 1);
        if (exit_->k != K_NONE) exec_block(exit_, m->env);
        if (action->k != K_NONE) run_block(action, scope);
        m->state = to;
        list_push(m->history, sym_str(t->b));
        if (m->history->n > 1000) {
            memmove(m->history->v, m->history->v + 1, (m->history->n - 1) * sizeof(TV));
            m->history->n--;
        }
        Node *enter = KID(KID(states, to), 0);
        if (enter->k != K_NONE) exec_block(enter, m->env);
    }
    R.ctl = C_NONE;
    R.sp = base;
    react();
    return true;
}

static void mermaid_edge(SB *b, Node *from, int32_t to, Node *t) {
    sb_printf(b, "    %s --> %s : %s", SYM(from->a), SYM(to), SYM(t->a));
    if (KID(t, 0)->n) {
        sb_putc(b, '(');
        for (int i = 0; i < KID(t, 0)->n; i++) { if (i) sb_puts(b, ", "); sb_puts(b, SYM(KID(KID(t, 0), i)->a)); }
        sb_putc(b, ')');
    }
    if (KID(t, 1)->k != K_NONE) sb_puts(b, " [guarded]");
    sb_putc(b, '\n');
}
static void mermaid(Node *def, SB *b) {
    Node *states = KID(def, 1), *global = KID(def, 2);
    sb_puts(b, "stateDiagram-v2\n");
    sb_printf(b, "    [*] --> %s\n", SYM(KID(states, 0)->a));
    for (int s = 0; s < states->n; s++) {
        Node *st = KID(states, s);
        for (int k = 2; k < st->n; k++) mermaid_edge(b, st, num_i(KID(KID(st, k), 3)) ? KID(st, k)->b : st->a, KID(st, k));
    }
    for (int k = 0; k < global->n; k++) {
        Node *t = KID(global, k);
        if (!num_i(KID(t, 3))) continue;
        for (int s = 0; s < states->n; s++) if (KID(states, s)->a != t->b) mermaid_edge(b, KID(states, s), t->b, t);
    }
}

static int32_t event_sym(TV v) {
    char buf[64];
    show_buf(v, buf, sizeof buf);
    return find_sym(buf);
}

NOINLINE static TV machine_method(TV mv, int32_t name, int argc, TV *argv) {
    Mach *m = (Mach *)mv.u.o;
    Node *def = m->ty->def, *st = KID(KID(def, 1), m->state);
    const char *s = SYM(name);
    bool reserved = !strcmp(s, "send") || !strcmp(s, "fire") || !strcmp(s, "can") || !strcmp(s, "is") ||
                    !strcmp(s, "in_state") || !strcmp(s, "events");
    if (!reserved && is_event(def, name)) return mk_bool(machine_send(m, name, argc, argv));
    if (!strcmp(s, "send") || !strcmp(s, "fire")) {
        if (!argc) fail("send() needs an event name");
        return mk_bool(machine_send(m, event_sym(argv[0]), argc - 1, argv + 1));
    }
    if (!strcmp(s, "can")) {
        if (!argc) fail("can() needs an event name");
        int base = R.sp;
        Env *scope;
        int32_t ev = event_sym(argv[0]);
        bool ok = ev >= 0 && pick_transition(m, ev, argc - 1, argv + 1, &scope) != NULL;
        R.sp = base;
        return mk_bool(ok);
    }
    if (!strcmp(s, "is") || !strcmp(s, "in_state")) {
        char want[64] = "";
        if (argc) show_buf(argv[0], want, sizeof want);
        return mk_bool(!strcmp(SYM(st->a), want));
    }
    if (!strcmp(s, "events")) {
        List *l = list_new(4);
        Node *global = KID(def, 2);
        int32_t prev = -1;
        for (int k = 0; k < st->n - 2 + global->n; k++) {
            Node *t = k < st->n - 2 ? KID(st, k + 2) : KID(global, k - (st->n - 2));
            if (t->a != prev) list_push(l, sym_str(t->a));
            prev = t->a;
        }
        return mk_obj(&l->h);
    }
    if (!strcmp(s, "restart") || !strcmp(s, "reset")) {
        m->state = 0;
        m->history->n = 0;
        list_push(m->history, sym_str(KID(KID(def, 1), 0)->a));
        Node *enter = KID(KID(KID(def, 1), 0), 0);
        if (enter->k != K_NONE) { exec_block(enter, m->env); R.ctl = C_NONE; }
        return NIL;
    }
    if (!strcmp(s, "mermaid") || !strcmp(s, "diagram")) {
        SB b = {0};
        mermaid(def, &b);
        return sb_done(&b);
    }
    fail("machine %s has no event or method '%s'", SYM(def->a), s);
}

/* ---------------------------------------------------------------- signals */

static TV signal_new(TV value, int64_t cap, TV derive) {
    Signal *s = (Signal *)alloc(T_SIGNAL, sizeof(Signal));
    s->value = value;
    s->prev = NIL;
    s->derive = derive;
    s->capacity = cap < 1 ? 1 : (int32_t)cap;
    TV sv = mk_obj(&s->h);
    push(sv);
    s->history = list_new(4);
    s->subs = list_new(0);
    if (derive.t == T_NIL) list_push(s->history, value);
    R.sp--;
    return sv;
}
static TV signal_get(Signal *s) {
    if (s->derive.t != T_NIL) return call(s->derive, 0, NULL, 0, NULL, NULL);
    return s->value;
}
static void signal_set(Signal *s, TV v) {
    if (s->derive.t != T_NIL) fail("cannot set a derived signal");
    int base = R.sp;
    TV old = s->value;
    push(old);
    push(v);
    s->prev = old;
    s->value = v;
    s->prev_at = s->changed_at;
    s->changed_at = now_secs();
    list_push(s->history, v);
    while ((int32_t)s->history->n > s->capacity) {
        memmove(s->history->v, s->history->v + 1, (s->history->n - 1) * sizeof(TV));
        s->history->n--;
    }
    uint32_t n = s->subs->n;
    for (uint32_t i = 0; i < n && i < s->subs->n; i++) call2(s->subs->v[i], v, old);
    R.sp = base;
    react();
}
NOINLINE static TV signal_method(TV sv, const char *name, int argc, TV *argv) {
    Signal *s = (Signal *)sv.u.o;
    List *h = s->history;
    if (!strcmp(name, "get")) return signal_get(s);
    if (!strcmp(name, "set")) {
        if (!argc) fail("set() needs a value");
        signal_set(s, argv[0]);
        return NIL;
    }
    if (!strcmp(name, "update")) {
        if (!argc) fail("update() needs a function");
        TV cur = signal_get(s);
        push(cur);
        TV v = call1(argv[0], cur);
        push(v);
        signal_set(s, v);
        R.sp -= 2;
        return v;
    }
    if (!strcmp(name, "prev")) return s->prev;
    if (!strcmp(name, "history")) return list_from(h->v, h->n);
    if (!strcmp(name, "subscribe") || !strcmp(name, "on_change")) {
        if (!argc) fail("subscribe() needs a function");
        list_push(s->subs, argv[0]);
        return NIL;
    }
    if (!strcmp(name, "rate")) {
        static const int8_t T[8] = {0, 0, 1};
        double dt = s->changed_at - s->prev_at;
        if (s->prev.t == T_NIL || dt <= 0) return mk_float(0);
        TV dv = binary(s->value, OP_SUB, s->prev);
        push(dv);
        TV r = binary(dv, OP_DIV, mk_qty(dt, T, -1));
        R.sp--;
        return r;
    }
    if (!strcmp(name, "avg") || !strcmp(name, "mean")) {
        int64_t n = h->n, want;
        if (argc && as_i64(argv[0], &want)) n = want < 1 ? 1 : want;
        if (n > h->n) n = h->n;
        if (!n) return NIL;
        TV acc = mk_int(0);
        for (int64_t i = 0; i < n; i++) acc = binary(acc, OP_ADD, h->v[h->n - 1 - i]);
        push(acc);
        TV r = binary(acc, OP_DIV, mk_float((double)n));
        R.sp--;
        return r;
    }
    if (!strcmp(name, "min") || !strcmp(name, "max")) {
        if (!h->n) return NIL;
        TV best = h->v[0];
        for (uint32_t i = 1; i < h->n; i++) {
            int c = compare(h->v[i], best);
            if (name[1] == 'a' ? c > 0 : c < 0) best = h->v[i];
        }
        return best;
    }
    fail("signal has no method '%s'", name);
}

/* ---------------------------------------------------------------- quantities */

NOINLINE static TV quantity_method(TV qv, const char *name, int argc, TV *argv) {
    Qty *q = QTY(qv);
    double scale = q->unit >= 0 ? R.units[q->unit].scale : 1.0, shown = q->si / scale;
    if (!strcmp(name, "to") || !strcmp(name, "in") || !strcmp(name, "as")) {
        if (!argc) fail("%s() needs a unit string", name);
        int u = unit_of(argv[0]);
        if (!dim_eq(R.units[u].dim, q->dim)) {
            char have[64];
            snprintf(have, sizeof have, "%s", describe_dim(q->dim));
            fail("cannot convert %s to '%s' (%s)", have, STR(argv[0])->s, describe_dim(R.units[u].dim));
        }
        if (name[0] == 't') return mk_qty(q->si, q->dim, u);
        return mk_float(q->si / R.units[u].scale);
    }
    if (!strcmp(name, "value")) return mk_float(shown);
    if (!strcmp(name, "unit")) {
        SB b = {0};
        if (q->unit >= 0) sb_puts(&b, SYM(R.units[q->unit].canon)); else dim_name(q->dim, &b);
        return sb_done(&b);
    }
    if (!strcmp(name, "si")) return mk_float(q->si);
    if (!strcmp(name, "dim") || !strcmp(name, "kind")) return str_c(describe_dim(q->dim));
    if (!strcmp(name, "abs")) return mk_qty(fabs(q->si), q->dim, q->unit);
    if (!strcmp(name, "round")) {
        int64_t n = 0;
        if (argc) as_i64(argv[0], &n);
        double p = pow(10, (double)n);
        return mk_qty(round(shown * p) / p * scale, q->dim, q->unit);
    }
    fail("quantity has no method '%s'", name);
}

/* ---------------------------------------------------------------- fields and methods */

NOINLINE static TV get_field(TV o, int32_t name) {
    const char *f = SYM(name);
    switch (o.t) {
    case T_OBJ: {
        Inst *in = (Inst *)o.u.o;
        int i = field_ix(in->cls->def, name);
        if (i < 0) fail("%s has no field '%s'", SYM(in->cls->def->a), f);
        return in->f[i];
    }
    case T_MACH: {
        Mach *m = (Mach *)o.u.o;
        if (!strcmp(f, "state")) return sym_str(KID(KID(m->ty->def, 1), m->state)->a);
        if (!strcmp(f, "history")) return list_from(m->history->v, m->history->n);
        for (int i = 0; i < m->env->n; i++) if (m->env->names[i] == name) return m->env->vals[i];
        fail("machine %s has no variable '%s'", SYM(m->ty->def->a), f);
    }
    case T_SIGNAL:
        if (!strcmp(f, "value")) return signal_get((Signal *)o.u.o);
        if (!strcmp(f, "prev")) return ((Signal *)o.u.o)->prev;
        fail("signal has no field '%s'", f);
    case T_QTY:
        if (!strcmp(f, "value") || !strcmp(f, "unit") || !strcmp(f, "si")) return quantity_method(o, f, 0, NULL);
        fail("quantity has no field '%s'", f);
    case T_DICT: {
        int i = dict_find_c(DICT(o), f);
        if (i < 0) fail("dict has no field '%s'", f);
        return DICT(o)->v[i];
    }
    case T_LIST:
        if (*f && strspn(f, "0123456789") == strlen(f)) return index_value(o, mk_int(atoi(f)));
        /* fall through */
    default: fail("%s has no field '%s' (did you mean .%s()?)", type_name(o), f, f);
    }
}

/* Sets a field of a struct that has invariants; a violation restores the old value. */
static NOINLINE void set_checked(TV o, int i, TV v) {
    Inst *in = (Inst *)o.u.o;
    TV old = in->f[i];
    push(old);
    in->f[i] = v;
    Try t = {.sp = R.sp, .depth = R.depth, .line = R.line, .reacting = R.reacting};
    if (R.ntry >= 32) fail("try blocks nested too deeply");
    R.tries[R.ntry++] = &t;
    if (setjmp(t.jb)) { /* never leave the object in a state that violates its invariant */
        R.ntry--;
        R.sp = t.sp;
        R.depth = t.depth;
        ((Inst *)o.u.o)->f[i] = R.stack[t.sp - 1];
        char msg[240];
        snprintf(msg, sizeof msg, "%s", R.errmsg);
        fail("%s", msg);
    }
    check_invariants(o, "");
    R.ntry--;
    R.sp--;
}

static void set_field(TV o, int32_t name, TV v) {
    const char *f = SYM(name);
    switch (o.t) {
    case T_OBJ: {
        Inst *in = (Inst *)o.u.o;
        Node *def = in->cls->def;
        int i = field_ix(def, name);
        if (i < 0) fail("%s has no field '%s'", SYM(def->a), f);
        Node *ty = KID(KID(KID(def, 0), i), 1);
        check_named(ty, v, "%s.%s", SYM(def->a), f);
        if (!KID(def, 2)->n) { in->f[i] = v; return; }
        set_checked(o, i, v);
        return;
    }
    case T_MACH: {
        Env *env = ((Mach *)o.u.o)->env;
        for (int i = 0; i < env->n; i++) if (env->names[i] == name) { env->vals[i] = v; return; }
        fail("machine has no variable '%s'", f);
    }
    case T_SIGNAL:
        if (strcmp(f, "value")) fail("signal has no settable field '%s'", f);
        signal_set((Signal *)o.u.o, v);
        return;
    default: {
        push(v);
        TV key = sym_str(name);
        R.sp--;
        set_index(o, key, v);
    }
    }
}

static NOINLINE void check_after(TV o, TV r, const char *method) {
    char prefix[96];
    push(r);
    snprintf(prefix, sizeof prefix, "after %s.%s(): ", SYM(((Inst *)o.u.o)->cls->def->a), method);
    check_invariants(o, prefix);
    R.sp--;
}
NOINLINE static TV call_method(TV o, int32_t name, int argc, TV *argv, int nkw, int32_t *kwn, TV *kwv) {
    const char *s = SYM(name);
    switch (o.t) {
    case T_OBJ: {
        Inst *in = (Inst *)o.u.o;
        Node *def = in->cls->def, *m = find_method(def, name);
        if (m) {
            TV r = call_with_self(m, in->cls->env, o, argc, argv, nkw, kwn, kwv);
            if (KID(def, 2)->n) check_after(o, r, s);
            return r;
        }
        int i = field_ix(def, name);
        if (i >= 0 && callable(in->f[i])) return call(in->f[i], argc, argv, nkw, kwn, kwv);
        fail("%s has no method '%s'", SYM(def->a), s);
    }
    case T_CLASS: {
        Class *c = (Class *)o.u.o;
        Node *m = find_method(c->def, name);
        if (m) return call_def(m, c->env, argc, argv, nkw, kwn, kwv);
        if (!strcmp(s, "fields")) {
            List *l = list_new(KID(c->def, 0)->n);
            for (int i = 0; i < KID(c->def, 0)->n; i++) list_push(l, sym_str(KID(KID(c->def, 0), i)->a));
            return mk_obj(&l->h);
        }
        if (!strcmp(s, "name")) return sym_str(c->def->a);
        fail("struct %s has no static method '%s'", SYM(c->def->a), s);
    }
    case T_MACH: return machine_method(o, name, argc, argv);
    case T_MTYPE: {
        Node *def = ((Class *)o.u.o)->def;
        if (!strcmp(s, "mermaid") || !strcmp(s, "diagram")) {
            SB b = {0};
            mermaid(def, &b);
            return sb_done(&b);
        }
        if (!strcmp(s, "states")) {
            List *l = list_new(KID(def, 1)->n);
            for (int i = 0; i < KID(def, 1)->n; i++) list_push(l, sym_str(KID(KID(def, 1), i)->a));
            return mk_obj(&l->h);
        }
        fail("machine %s has no method '%s'", SYM(def->a), s);
    }
    case T_SIGNAL: return signal_method(o, s, argc, argv);
    case T_QTY: return quantity_method(o, s, argc, argv);
    case T_DICT: {
        int i = dict_find_c(DICT(o), s);
        if (i >= 0) {
            TV f = DICT(o)->v[i];
            if (callable(f) || f.t == T_CLASS || f.t == T_MTYPE) return call(f, argc, argv, nkw, kwn, kwv);
            if (nkw) return call(f, argc, argv, nkw, kwn, kwv);
        } else if (nkw) fail("module has no member '%s'", s);
        return builtin_method(o, s, argc, argv);
    }
    case T_NATIVE: {
        if (nkw) fail("%s.%s() does not take keyword arguments", type_name(o), s);
        TV r = native_method(o, s, argc, argv);
        if (has_reactive()) { push(r); react(); R.sp--; }
        return r;
    }
    default:
        if (nkw) fail("%s.%s() does not take keyword arguments", type_name(o), s);
        return builtin_method(o, s, argc, argv);
    }
}

static void stringify(TV v, SB *b) {
    if (v.t == T_OBJ) {
        Inst *in = (Inst *)v.u.o;
        Node *m = find_method(in->cls->def, R.s_to_str);
        if (m) {
            TV r = call_def(m, in->cls->env, 1, &v, 0, NULL, NULL);
            to_sb(r, b, false);
            return;
        }
    }
    to_sb(v, b, false);
}

/* Binary operator with struct operator overloading (op_add, op_mul, op_eq, op_cmp, ...). */
NOINLINE static TV binary_op(TV a, int op, TV b) {
    if (a.t != T_OBJ && b.t != T_OBJ) return binary(a, op, b);
    const char *name = "", *rname = "";
    switch (op) {
    case OP_ADD: name = "op_add"; rname = "op_radd"; break;
    case OP_SUB: name = "op_sub"; break;
    case OP_MUL: name = "op_mul"; rname = "op_rmul"; break;
    case OP_DIV: name = "op_div"; break;
    case OP_MOD: name = "op_mod"; break;
    case OP_EQ: case OP_NE: name = "op_eq"; break;
    case OP_LT: case OP_LE: case OP_GT: case OP_GE: name = "op_cmp"; break;
    default: break;
    }
    int sym = *name ? find_sym(name) : -1;
    Node *m = (a.t == T_OBJ && sym >= 0) ? find_method(((Inst *)a.u.o)->cls->def, sym) : NULL;
    if (m) {
        TV args[2] = {a, b};
        TV r = call_def(m, ((Inst *)a.u.o)->cls->env, 2, args, 0, NULL, NULL);
        if (op == OP_NE) return mk_bool(!truthy(r));
        if (op >= OP_LT && op <= OP_GE) {
            double n;
            if (!as_f64(r, &n)) fail("op_cmp must return a number");
            return mk_bool(op == OP_LT ? n < 0 : op == OP_LE ? n <= 0 : op == OP_GT ? n > 0 : n >= 0);
        }
        return r;
    }
    if (b.t == T_OBJ && (op == OP_ADD || op == OP_MUL)) {
        Node *def = ((Inst *)b.u.o)->cls->def;
        int rs = find_sym(rname);
        m = rs >= 0 ? find_method(def, rs) : NULL;
        if (!m && sym >= 0) m = find_method(def, sym);
        if (m) {
            TV args[2] = {b, a};
            return call_def(m, ((Inst *)b.u.o)->cls->env, 2, args, 0, NULL, NULL);
        }
    }
    return binary(a, op, b);
}
/* ---------------------------------------------------------------- time and reactive rules */

static double now_secs(void) { return (double)tulpa_hal_micros() / 1e6; }

static bool has_timed(void) {
    if (R.ndeadlines) return true;
    for (int i = 0; i < R.nrules; i++) if (R.rules[i].has_hold) return true;
    return false;
}

static void react_inner(void) {
    for (int round = 0; round < 100; round++) {
        bool fired = false;
        for (int i = 0; i < R.nrules; i++) {
            bool raw = truthy(eval(R.rules[i].cond, R.rules[i].env));
            Rule *r = &R.rules[i]; /* re-read: a rule body may register more rules */
            bool now = raw;
            if (r->has_hold) {
                if (raw) {
                    double t = now_secs();
                    if (!r->has_since) { r->has_since = true; r->since = t; }
                    now = t - r->since >= r->hold - 1e-9;
                } else {
                    r->has_since = false;
                    now = false;
                }
            }
            if (now != r->last) {
                r->last = now;
                Node *block = now ? r->body : r->els;
                if (block && block->k != K_NONE) {
                    exec_block(block, r->env);
                    R.ctl = C_NONE;
                    fired = true;
                }
            }
        }
        for (int i = 0; i < R.nmonitors; i++) {
            bool ok = truthy(eval(R.monitors[i].expr, R.monitors[i].env));
            Monitor *m = &R.monitors[i];
            if (ok) { m->tripped = false; continue; }
            if (m->tripped) continue;
            m->tripped = true;
            if (!m->handler || m->handler->k == K_NONE) fail("safety envelope violated: always %s", SYM(m->text));
            exec_block(m->handler, m->env);
            R.ctl = C_NONE;
            fired = true;
        }
        for (int i = 0; i < R.ndeadlines; i++) {
            bool trig = truthy(eval(R.deadlines[i].trigger, R.deadlines[i].env));
            Deadline *d = &R.deadlines[i];
            double now = now_secs();
            if (trig && !d->last) { d->armed = true; d->armed_at = now; }
            d->last = trig;
            if (!d->armed) continue;
            bool held = truthy(eval(d->resp, d->env));
            d = &R.deadlines[i];
            if (held) { d->armed = false; continue; }
            if (now - d->armed_at > d->within + 1e-9) {
                d->armed = false;
                if (!d->handler || d->handler->k == K_NONE)
                    fail("deadline missed: response '%s' did not hold within %s of the trigger", SYM(d->text), d->shown->s);
                exec_block(d->handler, d->env);
                R.ctl = C_NONE;
                fired = true;
            }
        }
        if (!fired) return;
    }
    fail("reactive rules did not settle after 100 rounds (a when-rule keeps re-triggering itself)");
}

static void react(void) {
    if (R.reacting || !has_reactive()) return;
    R.reacting = true;
    react_inner();
    R.reacting = false;
}

static void sleep_secs(double secs) {
    if (secs < 0) secs = 0;
    if (!has_timed()) {
        tulpa_sleep(secs);
        react();
        return;
    }
    /* timed rules (`when ... for`, deadlines) are checked every millisecond */
    uint64_t end = tulpa_hal_micros() + (uint64_t)(secs * 1e6 + 0.5);
    for (;;) {
        uint64_t now = tulpa_hal_micros();
        if (now >= end) break;
        tulpa_hal_delay_us(end - now < 1000 ? end - now : 1000);
        react();
    }
}

/* ---------------------------------------------------------------- tasks */

static TV force_task(Task *t) {
    switch (t->state) {
    case 0: {
        t->state = 1;
        Try tr = {.sp = R.sp, .depth = R.depth, .line = R.line, .reacting = R.reacting};
        if (R.ntry >= 32) fail("try blocks nested too deeply");
        R.tries[R.ntry++] = &tr;
        if (setjmp(tr.jb)) {
            R.ntry--;
            R.sp = tr.sp;
            R.depth = tr.depth;
            R.reacting = tr.reacting;
            R.ctl = C_NONE;
            char msg[240];
            snprintf(msg, sizeof msg, "%s", R.errmsg);
            t->err = (Str *)str_c(msg).u.o;
            t->state = 3;
            fail("%s", msg);
        }
        TV r = call(t->f, (int)t->args->n, t->args->v, 0, NULL, NULL);
        R.ntry--;
        t->result = r;
        t->state = 2;
        return r;
    }
    case 2: return t->result;
    case 3: fail("awaited task failed: %s", t->err->s);
    default: fail("task awaited itself (cycle)");
    }
}
static TV await_value(TV v) {
    if (v.t == T_TASK) return force_task((Task *)v.u.o);
    if (v.t == T_LIST) {
        List *out = list_new(LIST(v)->n);
        push(mk_obj(&out->h));
        for (uint32_t i = 0; i < LIST(v)->n; i++) list_push(out, await_value(LIST(v)->v[i]));
        R.sp--;
        return mk_obj(&out->h);
    }
    return v;
}
static void drain_tasks(void) {
    while (R.tasks->n) { /* tasks may spawn more tasks */
        List *batch = R.tasks;
        push(mk_obj(&batch->h));
        R.tasks = list_new(0);
        for (uint32_t i = 0; i < batch->n; i++) force_task((Task *)batch->v[i].u.o);
        R.sp--;
    }
}

/* ---------------------------------------------------------------- imports */

static TV import_module(int ix) {
    if (R.module_vals[ix].t != T_UNSET) return R.module_vals[ix];
    Node *m = MODULE(ix);
    const char *path = SYM(m->b);
    if (R.module_state[ix]) fail("circular import of \"%s\"", path);
    R.module_state[ix] = 1;
    Env *env = env_new(NULL);
    push(mk_obj(&env->h));
    Try t = {.sp = R.sp, .depth = R.depth, .line = R.line, .reacting = R.reacting};
    if (R.ntry >= 32) fail("try blocks nested too deeply");
    R.tries[R.ntry++] = &t;
    if (setjmp(t.jb)) {
        R.ntry--;
        R.sp = t.sp;
        R.depth = t.depth;
        R.module_state[ix] = 0;
        char msg[sizeof R.errmsg];
        snprintf(msg, sizeof msg, "%s", R.errmsg);
        fail("in module \"%s\": %s", path, msg);
    }
    run_block(m, env);
    R.ntry--;
    if (R.ctl == C_BREAK || R.ctl == C_CONT) { R.ctl = C_NONE; fail("break/continue at top level of module \"%s\"", path); }
    R.ctl = C_NONE;
    Dict *d = dict_new();
    R.module_vals[ix] = mk_obj(&d->h);
    for (int i = 0; i < env->n; i++)
        if (SYM(env->names[i])[0] != '_') dict_set(d, sym_str(env->names[i]), env->vals[i]);
    R.sp--;
    return R.module_vals[ix];
}

/* ---------------------------------------------------------------- patterns */

static bool matches(Node *p, TV v, Env *scope) {
    switch (p->k) {
    case K_PWILD: return true;
    case K_PBIND: define(scope, p->a, v, false); return true;
    case K_PLIT: return equals(eval(KID(p, 0), scope), v);
    case K_PRANGE: {
        double x, lo, hi;
        if (!as_f64(v, &x) || !as_f64(eval(KID(p, 0), scope), &lo) || !as_f64(eval(KID(p, 1), scope), &hi)) return false;
        return x >= lo && (p->a > 0 ? x <= hi : x < hi);
    }
    case K_PLIST: {
        if (v.t != T_LIST) return false;
        List *l = LIST(v);
        if ((p->b <= 0 && l->n != p->n) || l->n < p->n) return false;
        for (int i = 0; i < p->n; i++) if (!matches(KID(p, i), l->v[i], scope)) return false;
        if (p->b == 2) define(scope, p->a, list_from(l->v + p->n, l->n - p->n), false);
        return true;
    }
    default: return false;
    }
}

/* ---------------------------------------------------------------- macros */

static TV macro_arg(Node *a, Env *e) { return a->k == K_BLOCK ? exec_block(a, e) : eval(a, e); }

static TV rust_format(const char *fmt, int argc, TV *argv);

static __attribute__((noinline)) TV unwrap_or_default(Node *n, Env *e) {
    Try t = {.sp = R.sp, .depth = R.depth, .line = R.line, .reacting = R.reacting};
    if (R.ntry >= 32) fail("try blocks nested too deeply");
    R.tries[R.ntry++] = &t;
    if (!setjmp(t.jb)) {
        TV v = macro_arg(KID(n, 0), e);
        R.ntry--;
        if (R.ctl || v.t != T_NIL) return v;
    } else {
        R.ntry--;
        R.sp = t.sp;
        R.depth = t.depth;
        R.reacting = t.reacting;
        R.ctl = C_NONE;
    }
    return macro_arg(KID(n, 1), e);
}
static __attribute__((noinline)) void assert_eq_failed(TV x, TV y) {
    char sx[90], sy[90];
    repr_buf(x, sx, sizeof sx);
    repr_buf(y, sy, sizeof sy);
    fail("assertion failed: %s != %s", sx, sy);
}

static TV macro_call(Node *n, Env *e) {
    const char *name = SYM(n->a);
    int argc = n->n, base = R.sp;
#define ARGC(k) do { if (argc != (k)) fail("%s! expects %d argument(s), got %d", name, (k), argc); } while (0)
#define MA(dst, node) do { dst = macro_arg(node, e); if (R.ctl) { R.sp = base; return NIL; } } while (0)
    if (!strcmp(name, "simple_loop") || !strcmp(name, "repeat")) {
        ARGC(2);
        TV c;
        int64_t count;
        MA(c, KID(n, 0));
        if (!as_i64(c, &count)) fail("%s! count must be an integer", name);
        for (int64_t i = 0; i < count; i++) {
            safepoint();
            macro_arg(KID(n, 1), e);
            if (R.ctl == C_BREAK) { R.ctl = C_NONE; break; }
            if (R.ctl == C_CONT) R.ctl = C_NONE;
            if (R.ctl) return NIL;
        }
        return NIL;
    }
    if (!strcmp(name, "every")) {
        if (argc != 2 && argc != 3) fail("every! expects (period_ms, body) or (period_ms, count, body)");
        TV pv, cv;
        double period;
        int64_t count = -1;
        MA(pv, KID(n, 0));
        if (pv.t == T_QTY) {
            if (!seconds_of(pv, &period)) fail("every! period must be milliseconds or a time quantity like 20[ms]");
            period *= 1000;
        } else if (!as_f64(pv, &period)) fail("every! period must be milliseconds or a time quantity like 20[ms]");
        if (argc == 3) {
            MA(cv, KID(n, 1));
            if (!as_i64(cv, &count)) fail("every! count must be an integer");
        }
        double dt = (period < 0 ? 0 : period) / 1000.0, next = now_secs();
        int64_t i = 0;
        while (count < 0 || i < count) {
            safepoint();
            macro_arg(KID(n, argc - 1), e);
            if (R.ctl == C_BREAK) { R.ctl = C_NONE; break; }
            if (R.ctl == C_CONT) R.ctl = C_NONE;
            if (R.ctl) return NIL;
            i++;
            react();
            next += dt;
            double now = now_secs();
            if (next > now) sleep_secs(next - now);
            else next = now; /* overran the period; don't try to catch up */
        }
        return mk_int(i);
    }
    if (!strcmp(name, "time_execution")) {
        ARGC(1);
        uint64_t t0 = tulpa_hal_micros();
        TV v;
        MA(v, KID(n, 0));
        char buf[64];
        snprintf(buf, sizeof buf, "Execution time: %.3fms\n", (double)(tulpa_hal_micros() - t0) / 1000.0);
        tulpa_print_str(buf);
        return v;
    }
    if (!strcmp(name, "log_message")) {
        ARGC(1);
        TV m;
        MA(m, KID(n, 0));
        SB b = {0};
        uint64_t s = tulpa_hal_micros() / 1000000u;
        sb_printf(&b, "[%02u:%02u:%02u] ", (unsigned)(s / 3600 % 24), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
        to_sb(m, &b, false);
        sb_putc(&b, '\n');
        tulpa_print_str(b.p);
        free(b.p);
        return NIL;
    }
    if (!strcmp(name, "println") || !strcmp(name, "print") || !strcmp(name, "format")) {
        for (int i = 0; i < argc; i++) { TV v; MA(v, KID(n, i)); push(v); }
        TV s;
        if (!argc) s = str_c("");
        else {
            if (R.stack[base].t != T_STR) fail("%s! first argument must be a format string, got %s", name, type_name(R.stack[base]));
            s = rust_format(STR(R.stack[base])->s, argc - 1, &R.stack[base + 1]);
        }
        R.sp = base;
        if (name[0] == 'f') return s;
        tulpa_print_str(STR(s)->s);
        if (name[5] == 'l') tulpa_print_nl();
        return NIL;
    }
    if (!strcmp(name, "vec")) {
        for (int i = 0; i < argc; i++) { TV v; MA(v, KID(n, i)); push(v); }
        TV l = list_from(&R.stack[base], (uint32_t)argc);
        R.sp = base;
        return l;
    }
    if (!strcmp(name, "assert_eq")) {
        if (argc < 2) fail("assert_eq! expects two values");
        TV x, y;
        MA(x, KID(n, 0));
        push(x);
        MA(y, KID(n, 1));
        R.sp = base;
        if (!equals(x, y)) assert_eq_failed(x, y);
        return NIL;
    }
    if (!strcmp(name, "assert")) {
        ARGC(1);
        TV v;
        MA(v, KID(n, 0));
        if (!truthy(v)) fail("assertion failed");
        return NIL;
    }
    if (!strcmp(name, "dbg")) {
        ARGC(1);
        TV v;
        MA(v, KID(n, 0));
        return v; /* the host prints dbg! to stderr; firmware has one console, so it stays quiet */
    }
    if (!strcmp(name, "unwrap_or_default")) {
        ARGC(2);
        return unwrap_or_default(n, e);
    }
    if (!strcmp(name, "define_test")) {
        ARGC(2); /* tests run on the host with `tulpa test`; firmware skips them */
        return NIL;
    }
    for (int i = 0; i < R.nmacros; i++)
        if (R.macros[i].name == n->a) {
            Node *def = R.macros[i].def, *params = KID(def, 0);
            if (params->n != argc) fail("%s! expects %d argument(s), got %d", name, params->n, argc);
            Env *scope = env_new(e);
            push(mk_obj(&scope->h));
            for (int k = 0; k < argc; k++) {
                Thunk *t = (Thunk *)alloc(T_THUNK, sizeof(Thunk));
                t->node = KID(n, k);
                t->env = e;
                define(scope, KID(params, k)->a, mk_obj(&t->h), false);
            }
            TV r = run_block(KID(def, 1), scope);
            R.sp = base;
            return r;
        }
    fail("unknown macro '%s!'", name);
#undef ARGC
#undef MA
}

/* ---------------------------------------------------------------- statements and expressions */

/* Binds the names in KID(n, first..) to the items of list `v`. */
static __attribute__((noinline)) void destructure(Env *e, Node *n, int first, TV v, bool konst) {
    int names = n->n - first;
    if (v.t != T_LIST) fail("cannot unpack %s into %d names", type_name(v), names);
    if ((int)LIST(v)->n != names) fail("cannot unpack %u values into %d names", (unsigned)LIST(v)->n, names);
    for (int i = 0; i < names; i++) define(e, KID(n, first + i)->a, LIST(v)->v[i], konst);
}

static bool assign_var(Env *e, int32_t name, TV v) {
    for (; e; e = e->up)
        for (int i = 0; i < e->n; i++)
            if (e->names[i] == name) {
                if (e->konst[i]) fail("cannot assign to constant '%s'", SYM(name));
                e->vals[i] = v;
                return true;
            }
    return false;
}

static TV global_value(int code) {
    switch (code) {
    case -2: return mk_float(3.14159265358979323846);
    case -3: return mk_float(6.28318530717958647692);
    case -4: return mk_float(2.71828182845904523536);
    case -5: return mk_int(1);
    default: return mk_int(0);
    }
}

/* Evaluates call arguments onto the stack: positionals first, then keyword values. */
static __attribute__((noinline)) void no_match(TV v) {
    char shown[100];
    repr_buf(v, shown, sizeof shown);
    fail("no match arm matched value %s", shown);
}
#define MAX_KW 12
static __attribute__((noinline)) int eval_args(Node *n, int first, Env *e, int *nkw, int32_t *kwn) {
    int total = n->n - first, base = R.sp, npos = 0;
    *nkw = 0;
    if (total > 32) fail("too many call arguments");
    int32_t tag[32];
    for (int i = 0; i < total; i++) {
        Node *arg = KID(n, first + i);
        tag[i] = arg->k == K_NAMED ? arg->a : -1;
        TV v = eval(arg->k == K_NAMED ? KID(arg, 0) : arg, e);
        if (R.ctl) return -1;
        push(v);
        if (tag[i] < 0) npos++;
        else {
            if (*nkw >= MAX_KW) fail("too many keyword arguments");
            kwn[(*nkw)++] = tag[i];
        }
    }
    if (*nkw) {
        TV tmp[32];
        int p = 0, k = npos;
        for (int i = 0; i < total; i++) tmp[tag[i] < 0 ? p++ : k++] = R.stack[base + i];
        memcpy(&R.stack[base], tmp, (size_t)total * sizeof(TV));
    }
    return npos;
}

static TV ev_call(Node *n, Env *e) __attribute__((noinline));
static TV ev_bind(Node *n, Env *e) __attribute__((noinline));
static TV ev_loop(Node *n, Env *e) __attribute__((noinline));
static TV ev_decl(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_fstr(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_path(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_list(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_repeat(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_dict(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_range(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_macro(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_match(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_spawn(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_await(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_named(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_assert(Node *n, Env *e) __attribute__((noinline));
static TV ev_misc_k_try(Node *n, Env *e) __attribute__((noinline));
static TV ev_call(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_CALL: {
        int nkw, npos;
        int32_t kwn[MAX_KW];
        EV(a, KID(n, 0));
        push(a);
        npos = eval_args(n, 1, e, &nkw, kwn);
        if (npos < 0) { R.sp = base; return NIL; }
        if (LINE(n)) R.line = LINE(n);
        a = call(a, npos, &R.stack[base + 1], nkw, kwn, &R.stack[base + 1 + npos]);
        R.sp = base;
        return a;
    }
    case K_MCALL: {
        int nkw, npos;
        int32_t kwn[MAX_KW];
        EV(a, KID(n, 0));
        push(a);
        npos = eval_args(n, 1, e, &nkw, kwn);
        if (npos < 0) { R.sp = base; return NIL; }
        if (LINE(n)) R.line = LINE(n);
        a = call_method(a, n->a, npos, &R.stack[base + 1], nkw, kwn, &R.stack[base + 1 + npos]);
        R.sp = base;
        return a;
    }
    default: return NIL;
    }
}

static TV ev_bind(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_LET: {
        if (LINE(n)) R.line = LINE(n);
        EV(a, KID(n, 0));
        int names = n->n - 1;
        if (names == 1) define(e, KID(n, 1)->a, a, n->a > 0);
        else destructure(e, n, 1, a, n->a > 0);
        return NIL;
    }
    case K_ASSIGN: {
        Node *t = KID(n, 0);
        if (LINE(n)) R.line = LINE(n);
        TV rhs;
        EV(rhs, KID(n, 1));
        push(rhs);
        if (t->k == K_ID) {
            if (n->a > 0) {
                TV *cur = lookup(e, t->a);
                if (!cur) fail("undefined variable '%s'", SYM(t->a));
                rhs = binary_op(*cur, n->a, rhs);
            }
            if (!assign_var(e, t->a, rhs))
                fail("assignment to undeclared variable '%s' (use 'let %s = ...')", SYM(t->a), SYM(t->a));
        } else if (t->k == K_INDEX) {
            EV(a, KID(t, 0));
            push(a);
            EV(b, KID(t, 1));
            push(b);
            if (n->a > 0) rhs = binary_op(index_value(a, b), n->a, rhs);
            set_index(a, b, rhs);
        } else {
            EV(a, KID(t, 0));
            push(a);
            if (n->a > 0) {
                b = get_field(a, t->a);
                push(b);
                rhs = binary_op(b, n->a, rhs);
                push(rhs);
            }
            set_field(a, t->a, rhs);
        }
        R.sp = base;
        react();
        return NIL;
    }
    default: return NIL;
    }
}

static TV ev_loop(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_WHILE: {
        Node *invs = KID(n, 1);
        for (;;) {
            safepoint();
            if (LINE(n)) R.line = LINE(n);
            for (int i = 0; i < invs->n; i++) {
                EV(a, KID(KID(invs, i), 0));
                if (!truthy(a)) fail("loop invariant violated: %s", SYM(KID(invs, i)->a));
            }
            EV(a, KID(n, 0));
            if (!truthy(a)) break;
            exec_block(KID(n, 2), e);
            if (R.ctl == C_BREAK) { R.ctl = C_NONE; break; }
            if (R.ctl == C_CONT) R.ctl = C_NONE;
            if (R.ctl) return NIL;
        }
        return NIL;
    }
    case K_LOOP:
        for (;;) {
            safepoint();
            exec_block(KID(n, 0), e);
            if (R.ctl == C_BREAK) { R.ctl = C_NONE; break; }
            if (R.ctl == C_CONT) R.ctl = C_NONE;
            if (R.ctl) return NIL;
        }
        return NIL;
    case K_FOR: {
        int names = n->n - 2;
        if (LINE(n)) R.line = LINE(n);
        EV(a, KID(n, 0));
        push(a);
        Node *body = KID(n, 1);
        /* a range is walked without building its item list */
        bool is_range = a.t == T_RANGE;
        int64_t lo = 0, hi = 0;
        List *items = NULL;
        if (is_range) {
            Range *r = (Range *)a.u.o;
            lo = r->a;
            hi = r->incl ? r->b + 1 : r->b;
        } else {
            b = iterate(a, names);
            push(b);
            items = LIST(b);
            hi = items->n;
        }
        int top = R.sp;
        for (int64_t i = lo; i < hi; i++) {
            safepoint();
            TV item = is_range ? mk_int(i) : items->v[i];
            Env *scope = env_new(e);
            push(mk_obj(&scope->h));
            if (names == 1) define(scope, KID(n, 2)->a, item, false);
            else {
                if (LINE(n)) R.line = LINE(n);
                destructure(scope, n, 2, item, false);
            }
            run_block(body, scope);
            R.sp = top;
            if (R.ctl == C_BREAK) { R.ctl = C_NONE; break; }
            if (R.ctl == C_CONT) R.ctl = C_NONE;
            if (R.ctl) { R.sp = base; return NIL; }
        }
        R.sp = base;
        return NIL;
    }
    default: return NIL;
    }
}

static TV ev_decl(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_STRUCT: {
        Node *impls = KID(n, 3);
        for (int i = 0; i < impls->n; i++) {
            int32_t iface = KID(impls, i)->a;
            if (!is_iface(iface))
                fail("struct %s implements unknown interface '%s' (declare it, or import the module that does)", SYM(n->a), SYM(iface));
            /* every method of the interface and of the interfaces it extends */
            for (int k = 0; k < R.nifaces; k++) {
                Node *def = R.ifaces[k];
                if (!iface_is(iface, def->a)) continue;
                Node *sigs = KID(def, 1);
                for (int s = 0; s < sigs->n; s++) {
                    Node *m = find_method(n, KID(sigs, s)->a);
                    if (!m) {
                        SB ps = {0};
                        sb_puts(&ps, "");
                        Node *names = KID(KID(sigs, s), 1);
                        for (int q = 0; q < names->n; q++) { if (q) sb_puts(&ps, ", "); sb_puts(&ps, SYM(KID(names, q)->a)); }
                        char shown[100];
                        snprintf(shown, sizeof shown, "%s", ps.p);
                        free(ps.p);
                        fail("struct %s implements %s but has no method %s(%s)", SYM(n->a), SYM(def->a), SYM(KID(sigs, s)->a), shown);
                    }
                    if (KID(m, 0)->n != KID(sigs, s)->b)
                        fail("%s.%s() takes %d parameter(s) but %s.%s declares %d", SYM(n->a), SYM(m->a), KID(m, 0)->n,
                             SYM(def->a), SYM(m->a), (int)KID(sigs, s)->b);
                }
            }
        }
        Class *c = (Class *)alloc(T_CLASS, sizeof(Class));
        c->def = n;
        c->env = e;
        define(e, n->a, mk_obj(&c->h), false);
        return NIL;
    }
    case K_IFACE: {
        Node *ext = KID(n, 0);
        if (LINE(n)) R.line = LINE(n);
        for (int i = 0; i < ext->n; i++)
            if (!is_iface(KID(ext, i)->a)) fail("interface %s extends unknown interface '%s'", SYM(n->a), SYM(KID(ext, i)->a));
        int j;
        for (j = 0; j < R.nifaces; j++) if (R.ifaces[j]->a == n->a) break;
        if (j == R.nifaces) R.ifaces = xrealloc(R.ifaces, ++R.nifaces * sizeof(Node *));
        R.ifaces[j] = n;
        SB sb = {0};
        sb_printf(&sb, "<interface %s>", SYM(n->a));
        define(e, n->a, sb_done(&sb), false);
        return NIL;
    }
    case K_MACHINE: {
        Class *c = (Class *)alloc(T_MTYPE, sizeof(Class));
        c->def = n;
        c->env = e;
        define(e, n->a, mk_obj(&c->h), false);
        return NIL;
    }
    case K_WHEN: {
        double hold = 0;
        if (LINE(n)) R.line = LINE(n);
        if (KID(n, 1)->k != K_NONE) {
            EV(a, KID(n, 1));
            if (!seconds_of(a, &hold)) fail("`when ... for` needs a duration, e.g. 50[ms] or 0.05");
        }
        R.rules = xrealloc(R.rules, (R.nrules + 1) * sizeof(Rule));
        R.rules[R.nrules++] = (Rule){.cond = KID(n, 0), .body = KID(n, 2), .els = KID(n, 3), .env = e,
                                     .has_hold = KID(n, 1)->k != K_NONE, .hold = hold};
        react();
        return NIL;
    }
    case K_ALWAYS:
        if (LINE(n)) R.line = LINE(n);
        R.monitors = xrealloc(R.monitors, (R.nmonitors + 1) * sizeof(Monitor));
        R.monitors[R.nmonitors++] = (Monitor){.expr = KID(n, 0), .handler = KID(n, 1), .env = e, .text = n->a};
        react();
        return NIL;
    case K_DEADLINE: {
        double secs;
        if (LINE(n)) R.line = LINE(n);
        EV(a, KID(n, 1));
        if (!seconds_of(a, &secs)) fail("`within` needs a duration, e.g. 200[ms] or 0.2");
        R.deadlines = xrealloc(R.deadlines, (R.ndeadlines + 1) * sizeof(Deadline));
        R.deadlines[R.ndeadlines] = (Deadline){.trigger = KID(n, 0), .resp = KID(n, 2), .handler = KID(n, 3), .env = e,
                                               .text = n->a, .within = secs};
        R.deadlines[R.ndeadlines].shown = (Str *)to_str(a).u.o;
        R.ndeadlines++;
        react();
        return NIL;
    }
    case K_IMPORT: {
        if (LINE(n)) R.line = LINE(n);
        a = import_module(n->a);
        Node *names = KID(n, 0);
        if (!names->n) {
            define(e, n->b >= 0 ? n->b : MODULE(n->a)->a, a, false);
            return NIL;
        }
        for (int i = 0; i < names->n; i++) {
            int32_t nm = KID(names, i)->a;
            int ix = dict_find_c(DICT(a), SYM(nm));
            if (ix < 0) fail("module \"%s\" has no export '%s'", SYM(MODULE(n->a)->b), SYM(nm));
            define(e, nm, DICT(a)->v[ix], false);
        }
        return NIL;
    }
    default: return NIL;
    }
}

static TV ev_misc_k_fstr(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_FSTR: {
        SB sb = {0};
        for (int i = 0; i < n->n; i++) {
            if (KID(n, i)->k == K_STR) { sb_puts(&sb, SYM(KID(n, i)->a)); continue; }
            a = eval(KID(n, i), e);
            if (R.ctl) { free(sb.p); return NIL; }
            push(a);
            stringify(a, &sb);
            R.sp = base;
        }
        return sb_done(&sb);
    }
    default: return NIL;
    }
}

static TV ev_misc_k_path(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_PATH:
        if (R.path_cache[n->u] >= 0) { TV f = {.t = T_BUILTIN}; f.u.i = R.path_cache[n->u]; return f; }
        if (!path_value(SYM(n->a), SYM(n->b), &a)) {
            if (LINE(n)) R.line = LINE(n);
            fail("unknown item '%s::%s'", SYM(n->a), SYM(n->b));
        }
        if (a.t == T_BUILTIN) R.path_cache[n->u] = (int16_t)a.u.i;
        return a;
    default: return NIL;
    }
}

static TV ev_misc_k_list(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_LIST:
        for (int i = 0; i < n->n; i++) { EV(a, KID(n, i)); push(a); }
        a = list_from(&R.stack[base], n->n);
        R.sp = base;
        return a;
    default: return NIL;
    }
}

static TV ev_misc_k_repeat(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_REPEAT: {
        int64_t count;
        EV(a, KID(n, 0));
        push(a);
        EV(b, KID(n, 1));
        if (!as_i64(b, &count)) fail("repeat count must be an integer");
        List *l = list_new(count > 0 ? (uint32_t)count : 0);
        for (int64_t i = 0; i < count; i++) list_push(l, a);
        R.sp = base;
        return mk_obj(&l->h);
    }
    default: return NIL;
    }
}

static TV ev_misc_k_dict(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_DICT: {
        Dict *d = dict_new();
        push(mk_obj(&d->h));
        for (int i = 0; i + 1 < n->n; i += 2) {
            EV(a, KID(n, i));
            push(a);
            EV(b, KID(n, i + 1));
            dict_set(d, a, b);
            R.sp = base + 1;
        }
        R.sp = base;
        return mk_obj(&d->h);
    }
    default: return NIL;
    }
}

static TV ev_misc_k_range(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_RANGE: {
        int64_t lo, hi;
        EV(a, KID(n, 0));
        EV(b, KID(n, 1));
        if (!as_i64(a, &lo) || !as_i64(b, &hi)) fail("range bounds must be integers");
        Range *r = (Range *)alloc(T_RANGE, sizeof(Range));
        r->a = lo;
        r->b = hi;
        r->incl = n->a > 0;
        return mk_obj(&r->h);
    }
    default: return NIL;
    }
}

static TV ev_misc_k_macro(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_MACRO:
        if (LINE(n)) R.line = LINE(n);
        return macro_call(n, e);
    default: return NIL;
    }
}

static TV ev_misc_k_match(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_MATCH: {
        EV(a, KID(n, 0));
        push(a);
        for (int i = 1; i < n->n; i++) {
            Node *arm = KID(n, i), *pats = KID(arm, 0);
            for (int p = 0; p < pats->n; p++) {
                Env *scope = env_new(e);
                push(mk_obj(&scope->h));
                if (matches(KID(pats, p), a, scope) && (KID(arm, 1)->k == K_NONE || truthy(eval(KID(arm, 1), scope)))) {
                    b = run_block(KID(arm, 2), scope);
                    R.sp = base;
                    return b;
                }
                R.sp = base + 1;
            }
        }
        if (LINE(n)) R.line = LINE(n);
        no_match(a);
        return NIL;
    }
    default: return NIL;
    }
}

static TV ev_misc_k_spawn(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_SPAWN: {
        Node *x = KID(n, 0);
        List *args = list_new(0);
        push(mk_obj(&args->h));
        if (x->k == K_CALL) {
            EV(a, KID(x, 0));
            push(a);
            for (int i = 1; i < x->n; i++) { EV(b, KID(x, i)); list_push(args, b); }
        } else {
            EV(a, x);
            push(a);
        }
        if (!callable(a)) {
            if (LINE(n)) R.line = LINE(n);
            fail("cannot spawn a %s", type_name(a));
        }
        Task *t = (Task *)alloc(T_TASK, sizeof(Task));
        t->f = a;
        t->args = args;
        t->result = NIL;
        list_push(R.tasks, mk_obj(&t->h));
        R.sp = base;
        return mk_obj(&t->h);
    }
    default: return NIL;
    }
}

static TV ev_misc_k_await(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_AWAIT:
        EV(a, KID(n, 0));
        push(a);
        if (LINE(n)) R.line = LINE(n);
        a = await_value(a);
        R.sp = base;
        return a;
    default: return NIL;
    }
}

static TV ev_misc_k_named(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_NAMED: fail("keyword argument '%s:' is only allowed inside a call", SYM(n->a));

    default: return NIL;
    }
}

static TV ev_misc_k_assert(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_ASSERT:
        if (LINE(n)) R.line = LINE(n);
        EV(a, KID(n, 0));
        if (!truthy(a)) {
            char extra[120] = "";
            if (KID(n, 1)->k != K_NONE) {
                EV(b, KID(n, 1));
                extra[0] = ':';
                extra[1] = ' ';
                show_buf(b, extra + 2, sizeof extra - 2);
            }
            if (LINE(n)) R.line = LINE(n);
            fail("assertion failed: %s%s", SYM(n->a), extra);
        }
        return NIL;
    default: return NIL;
    }
}

static TV ev_misc_k_try(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    (void)base; (void)a; (void)b; (void)e;
    switch (n->k) {
    case K_TRY: {
        Try t = {.sp = R.sp, .depth = R.depth, .line = R.line, .reacting = R.reacting};
        if (R.ntry >= 32) fail("try blocks nested too deeply");
        R.tries[R.ntry++] = &t;
        if (!setjmp(t.jb)) {
            a = exec_block(KID(n, 0), e);
            R.ntry--;
            return a;
        }
        R.ntry--;
        R.sp = t.sp;
        R.depth = t.depth;
        R.reacting = t.reacting;
        R.ctl = C_NONE;
        Env *scope = env_new(e);
        push(mk_obj(&scope->h));
        if (n->a >= 0) define(scope, n->a, str_c(R.errmsg), false);
        a = exec_block(KID(n, 1), scope);
        R.sp = t.sp;
        return a;
    }
    default: return NIL;
    }
}

static TV eval(Node *n, Env *e) {
    int base = R.sp;
    TV a, b;
    switch (n->k) {
    case K_NONE: case K_NIL: return NIL;
    case K_INT: return mk_int(num_i(n));
    case K_FLOAT: return mk_float(num_f(n));
    case K_BOOL: return mk_bool(n->a > 0);
    case K_STR: return sym_str(n->a);
    case K_ID: {
        TV *v = lookup(e, n->a);
        if (v) {
            if (v->t != T_THUNK) return *v;
            Thunk *t = (Thunk *)v->u.o;
            return macro_arg(t->node, t->env);
        }
        int g = R.sym_builtin[n->a];
        if (g >= 0) { TV f = {.t = T_BUILTIN}; f.u.i = g; return f; }
        if (g < -1) return global_value(g);
        if (LINE(n)) R.line = LINE(n);
        fail("undefined variable '%s'", SYM(n->a));
    }
    case K_UNARY:
        EV(a, KID(n, 0));
        if (LINE(n)) R.line = LINE(n);
        return unary(n->a, a);
    case K_BIN:
        EV(a, KID(n, 0));
        if (a.t >= T_STR) {
            push(a);
            EV(b, KID(n, 1));
            push(b);
        } else EV(b, KID(n, 1));
        if (LINE(n)) R.line = LINE(n);
        a = binary_op(a, n->a, b);
        R.sp = base;
        return a;
    case K_LOGIC:
        EV(a, KID(n, 0));
        if (truthy(a) != (n->a > 0)) return a;
        return eval(KID(n, 1), e);
    case K_INDEX:
        EV(a, KID(n, 0));
        push(a);
        EV(b, KID(n, 1));
        if (LINE(n)) R.line = LINE(n);
        a = index_value(a, b);
        R.sp = base;
        return a;
    case K_FIELD:
        EV(a, KID(n, 0));
        if (LINE(n)) R.line = LINE(n);
        push(a);
        a = get_field(a, n->a);
        R.sp = base;
        return a;
    case K_LAMBDA: return fn_new(KID(n, 0), e);
    case K_FN:
        define(e, n->a, fn_new(n, e), false);
        return NIL;
    case K_IF:
        EV(a, KID(n, 0));
        if (truthy(a)) return exec_block(KID(n, 1), e);
        if (KID(n, 2)->k == K_NONE) return NIL;
        return KID(n, 2)->k == K_BLOCK ? exec_block(KID(n, 2), e) : eval(KID(n, 2), e);
    case K_BLOCK: return exec_block(n, e);
    case K_QTY: return mk_qty(num_f(n) * R.units[n->a].scale, R.units[n->a].dim, n->a);
    case K_RETURN:
        if (LINE(n)) R.line = LINE(n);
        a = NIL;
        if (n->n && KID(n, 0)->k != K_NONE) EV(a, KID(n, 0));
        R.ret = a;
        R.ctl = C_RET;
        return NIL;
    case K_BREAK: R.ctl = C_BREAK; return NIL;
    case K_CONTINUE: R.ctl = C_CONT; return NIL;
    case K_MACRODEF: return NIL; /* registered when its block was entered */
    case K_CALL: case K_MCALL: return ev_call(n, e);
    case K_LET: case K_ASSIGN: return ev_bind(n, e);
    case K_WHILE: case K_LOOP: case K_FOR: return ev_loop(n, e);
    case K_STRUCT: case K_IFACE: case K_MACHINE: case K_WHEN: case K_ALWAYS: case K_DEADLINE: case K_IMPORT: return ev_decl(n, e);
    case K_FSTR: return ev_misc_k_fstr(n, e);
    case K_PATH: return ev_misc_k_path(n, e);
    case K_LIST: return ev_misc_k_list(n, e);
    case K_REPEAT: return ev_misc_k_repeat(n, e);
    case K_DICT: return ev_misc_k_dict(n, e);
    case K_RANGE: return ev_misc_k_range(n, e);
    case K_MACRO: return ev_misc_k_macro(n, e);
    case K_MATCH: return ev_misc_k_match(n, e);
    case K_SPAWN: return ev_misc_k_spawn(n, e);
    case K_AWAIT: return ev_misc_k_await(n, e);
    case K_NAMED: return ev_misc_k_named(n, e);
    case K_ASSERT: return ev_misc_k_assert(n, e);
    case K_TRY: return ev_misc_k_try(n, e);
    default: fail("internal: cannot evaluate node kind %d", n->k);
    }
}

/* ---------------------------------------------------------------- entry point */

void tulpa_dyn_run(const uint8_t *program, int64_t len) {
    memset(&R, 0, sizeof R);
    char here;
    R.stack_base = &here;
    R.stack_limit = TULPA_DYN_C_STACK;
    R.threshold = TULPA_DYN_GC_BYTES;
    R.rng = (tulpa_hal_micros() * 2654435761u) | 1;
    load(program, (size_t)len);
    R.s_self = intern("self");
    R.s_result = intern("result'");
    R.s_init = intern("init");
    R.s_to_str = intern("to_str");
    R.globals = env_new(NULL);
    R.tasks = list_new(0);
    R.keep = list_new(0);
    R.ret = NIL;
    run_block(MODULE(0), R.globals);
    R.ctl = C_NONE;
    drain_tasks();
}
/* ---------------------------------------------------------------- builtin helpers */

static void arity(const char *name, int argc, int min, int max) {
    if (argc >= min && argc <= max) return;
    if (min == max) fail("%s() takes %d argument(s), got %d", name, min, argc);
    fail("%s() takes %d..%d argument(s), got %d", name, min, max, argc);
}
static double num(const char *name, TV v) {
    double d;
    if (!as_f64(v, &d)) fail("%s() expected a number, got %s", name, type_name(v));
    return d;
}
static int64_t intarg(const char *name, TV v) {
    int64_t i;
    if (!as_i64(v, &i)) fail("%s() expected an integer, got %s", name, type_name(v));
    return i;
}
static const char *sarg(const char *name, TV v) {
    if (v.t != T_STR) fail("%s() expected a string, got %s", name, type_name(v));
    return STR(v)->s;
}
/* bytes of a list or string, into a malloc'd buffer the caller frees */
static uint8_t *to_bytes(TV v, size_t *n) {
    if (v.t == T_STR) {
        uint8_t *b = xmalloc(STR(v)->len + 1);
        memcpy(b, STR(v)->s, STR(v)->len);
        *n = STR(v)->len;
        return b;
    }
    if (v.t == T_INT) {
        if (v.u.i < 0 || v.u.i > 255) fail("byte value %lld out of range 0..255", (long long)v.u.i);
        uint8_t *b = xmalloc(1);
        b[0] = (uint8_t)v.u.i;
        *n = 1;
        return b;
    }
    if (v.t != T_LIST) fail("expected bytes (list or str), got %s", type_name(v));
    for (uint32_t i = 0; i < LIST(v)->n; i++) {
        TV x = LIST(v)->v[i];
        int64_t k;
        if (!as_i64(x, &k)) fail("expected byte, got %s", type_name(x));
        if (k < 0 || k > 255) fail("byte value %lld out of range 0..255", (long long)k);
    }
    uint8_t *b = xmalloc(LIST(v)->n + 1);
    for (uint32_t i = 0; i < LIST(v)->n; i++) { int64_t k = 0; as_i64(LIST(v)->v[i], &k); b[i] = (uint8_t)k; }
    *n = LIST(v)->n;
    return b;
}
static TV from_bytes(const uint8_t *b, size_t n) {
    List *l = list_new((uint32_t)n);
    for (size_t i = 0; i < n; i++) l->v[i] = mk_int(b[i]);
    l->n = (uint32_t)n;
    return mk_obj(&l->h);
}
static uint64_t rand_u64(void) {
    uint64_t x = R.rng;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    R.rng = x;
    return x * 0x2545F4914F6CDD1DULL;
}
static void no_host(const char *name) { fail("%s() needs a host computer; it is not available in firmware", name); }

/* Sorts list items (insertion sort: stable, and safe when the key function fails part-way). */
static TV sort_values(TV items, TV *key) {
    List *src = LIST(items);
    int base = R.sp;
    List *volatile keys = src;
    if (key) {
        List *k = list_new(src->n);
        push(mk_obj(&k->h));
        for (uint32_t i = 0; i < src->n; i++) list_push(k, call1(*key, src->v[i]));
        keys = k;
    }
    uint32_t n = src->n;
    uint32_t *idx = xmalloc((n + 1) * sizeof(uint32_t));
    for (uint32_t i = 0; i < n; i++) idx[i] = i;
    Try t = {.sp = R.sp, .depth = R.depth, .line = R.line, .reacting = R.reacting};
    if (R.ntry >= 32) { free(idx); fail("try blocks nested too deeply"); }
    R.tries[R.ntry++] = &t;
    if (setjmp(t.jb)) {
        R.ntry--;
        free(idx);
        char msg[240];
        snprintf(msg, sizeof msg, "%s", R.errmsg);
        fail("%s", msg);
    }
    /* merge sort keeps large lists fast */
    uint32_t *tmp = xmalloc((n + 1) * sizeof(uint32_t));
    for (uint32_t w = 1; w < n; w *= 2) {
        for (uint32_t lo = 0; lo < n; lo += 2 * w) {
            uint32_t mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            uint32_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) tmp[k++] = compare(keys->v[idx[j]], keys->v[idx[i]]) < 0 ? idx[j++] : idx[i++];
            while (i < mid) tmp[k++] = idx[i++];
            while (j < hi) tmp[k++] = idx[j++];
        }
        memcpy(idx, tmp, n * sizeof(uint32_t));
    }
    free(tmp);
    R.ntry--;
    List *out = list_new(n);
    for (uint32_t i = 0; i < n; i++) out->v[i] = src->v[idx[i]];
    out->n = n;
    free(idx);
    R.sp = base;
    return mk_obj(&out->h);
}

/* ---------------------------------------------------------------- formatting */

static void pad_to(SB *out, const char *body, size_t width, char fill, char align) {
    size_t len = u8_count(body, strlen(body)), pad = width > len ? width - len : 0;
    size_t left = align == '>' ? pad : align == '^' ? pad / 2 : 0;
    for (size_t i = 0; i < left; i++) sb_putc(out, fill);
    sb_puts(out, body);
    for (size_t i = 0; i < pad - left; i++) sb_putc(out, fill);
}

static void radix_str(int64_t v, int radix, bool upper, const char *prefix, SB *b) {
    /* like Rust: negative numbers print as two's complement */
    uint64_t u = (uint64_t)v;
    char t[72];
    int n = 0;
    do {
        int d = (int)(u % (unsigned)radix);
        t[n++] = (char)(d < 10 ? '0' + d : (upper ? 'A' : 'a') + d - 10);
        u /= (unsigned)radix;
    } while (u);
    sb_puts(b, prefix);
    while (n) sb_putc(b, t[--n]);
}

static void format_spec(TV v, const char *spec, SB *out) {
    if (!*spec) { to_sb(v, out, false); return; }
    if (!strcmp(spec, "?")) { to_sb(v, out, true); return; }
    if (v.t == T_QTY) {
        Qty *q = QTY(v);
        format_spec(mk_float(q->unit >= 0 ? q->si / R.units[q->unit].scale : q->si), spec, out);
        sb_putc(out, ' ');
        if (q->unit >= 0) sb_puts(out, SYM(R.units[q->unit].canon)); else dim_name(q->dim, out);
        return;
    }
    const char *p = spec;
    char fill = ' ', align = 0;
    if (p[0] && (p[1] == '<' || p[1] == '>' || p[1] == '^')) { fill = p[0]; align = p[1]; p += 2; }
    else if (*p == '<' || *p == '>' || *p == '^') align = *p++;
    bool plus = false, alt = false, zero = false, has_prec = false;
    if (*p == '+') { plus = true; p++; }
    if (*p == '#') { alt = true; p++; }
    if (*p == '0') { zero = true; p++; }
    size_t width = 0, prec = 0;
    while (*p >= '0' && *p <= '9') width = width * 10 + (size_t)(*p++ - '0');
    if (*p == '.') {
        p++;
        if (!(*p >= '0' && *p <= '9')) fail("bad precision in format spec '%s'", spec);
        has_prec = true;
        while (*p >= '0' && *p <= '9') prec = prec * 10 + (size_t)(*p++ - '0');
    }
    const char *ty = p;
    bool numeric = is_num(v);
    double f = 0;
    int64_t iv = 0;
    SB body = {0};
    sb_puts(&body, "");
#define NEED_INT() do { if (!as_i64(v, &iv)) { free(body.p); fail("format type '%s' needs an integer, got %s", ty, type_name(v)); } } while (0)
#define NEED_NUM() do { if (!as_f64(v, &f)) { free(body.p); fail("format() expected a number, got %s", type_name(v)); } } while (0)
    if (!strcmp(ty, "x")) { NEED_INT(); radix_str(iv, 16, false, alt ? "0x" : "", &body); }
    else if (!strcmp(ty, "X")) { NEED_INT(); radix_str(iv, 16, true, alt ? "0x" : "", &body); }
    else if (!strcmp(ty, "b")) { NEED_INT(); radix_str(iv, 2, false, alt ? "0b" : "", &body); }
    else if (!strcmp(ty, "o")) { NEED_INT(); radix_str(iv, 8, false, alt ? "0o" : "", &body); }
    else if (!strcmp(ty, "d")) { NEED_INT(); fmt_i64(iv, &body); }
    else if (!strcmp(ty, "e")) {
        NEED_NUM();
        char t[64];
        snprintf(t, sizeof t, "%.*e", (int)(has_prec ? prec : 6), f);
        /* Rust writes 1.5e3 where C writes 1.5e+03 */
        char *ex = strchr(t, 'e');
        if (ex) {
            int en = atoi(ex + 1);
            *ex = 0;
            sb_printf(&body, "%se%d", t, en);
        } else sb_puts(&body, t);
    } else if (!strcmp(ty, "%")) { NEED_NUM(); sb_printf(&body, "%.*f%%", (int)(has_prec ? prec : 6), f * 100.0); }
    else if (!strcmp(ty, "f")) { NEED_NUM(); sb_printf(&body, "%.*f", (int)(has_prec ? prec : 6), f); }
    else if (!strcmp(ty, "s") || !*ty) {
        if (has_prec && numeric) { as_f64(v, &f); sb_printf(&body, "%.*f", (int)prec, f); }
        else {
            to_sb(v, &body, false);
            if (has_prec) {
                size_t i = 0, chars = 0;
                while (i < body.n && chars < prec) { i++; while (i < body.n && ((unsigned char)body.p[i] & 0xC0) == 0x80) i++; chars++; }
                body.n = i;
                body.p[i] = 0;
            }
        }
    } else if (!strcmp(ty, "?")) to_sb(v, &body, true);
    else { free(body.p); fail("unknown format type '%s'", ty); }
#undef NEED_INT
#undef NEED_NUM
    if (plus && numeric && as_f64(v, &f) && f >= 0) {
        SB s = {0};
        sb_putc(&s, '+');
        sb_puts(&s, body.p);
        free(body.p);
        body = s;
    }
    size_t len = u8_count(body.p, body.n);
    if (width > len) {
        if (zero && !align) {
            const char *rest = body.p;
            if (*rest == '-' || *rest == '+') sb_putc(out, *rest++);
            if (alt && strlen(rest) > 2 && rest[0] == '0') { sb_put(out, rest, 2); rest += 2; }
            for (size_t i = 0; i < width - len; i++) sb_putc(out, '0');
            sb_puts(out, rest);
        } else pad_to(out, body.p, width, fill, align ? align : numeric ? '>' : '<');
    } else sb_puts(out, body.p);
    free(body.p);
}

/* Rust-style format strings: {}, {:?}, {:.2}, {:#04x}, {0}, {{ and }}. */
static TV rust_format(const char *fmt, int argc, TV *argv) {
    SB out = {0};
    int next = 0;
    for (const char *p = fmt; *p;) {
        if (p[0] == '{' && p[1] == '{') { sb_putc(&out, '{'); p += 2; continue; }
        if (p[0] == '}' && p[1] == '}') { sb_putc(&out, '}'); p += 2; continue; }
        if (*p != '{') { sb_putc(&out, *p++); continue; }
        const char *end = strchr(p, '}');
        if (!end) { free(out.p); fail("unclosed '{' in format string"); }
        char inner[48];
        size_t n = (size_t)(end - p - 1);
        if (n >= sizeof inner) n = sizeof inner - 1;
        memcpy(inner, p + 1, n);
        inner[n] = 0;
        char *spec = strchr(inner, ':');
        if (spec) *spec++ = 0; else spec = inner + n;
        int idx;
        if (!*inner) idx = next++;
        else {
            if (strspn(inner, "0123456789") != strlen(inner)) { free(out.p); fail("named format arguments are not supported: {%s}", inner); }
            idx = atoi(inner);
        }
        if (idx >= argc) { free(out.p); fail("format string refers to argument %d, but only %d given", idx, argc); }
        format_spec(argv[idx], spec, &out);
        p = end + 1;
    }
    return sb_done(&out);
}

/* ---------------------------------------------------------------- global builtins */

#define B(name) static TV b_##name(int argc, TV *argv)
#define ITEMS(v) (push(iterate(v, 1)), LIST(R.stack[R.sp - 1]))

B(print) {
    SB b = {0};
    for (int i = 0; i < argc; i++) { if (i) sb_putc(&b, ' '); stringify(argv[i], &b); }
    sb_putc(&b, '\n');
    tulpa_print_str(b.p);
    free(b.p);
    return NIL;
}
B(input) { (void)argc; (void)argv; no_host("input"); return NIL; }
B(len) {
    arity("len", argc, 1, 1);
    TV v = argv[0];
    switch (v.t) {
    case T_STR: return mk_int((int64_t)u8_count(STR(v)->s, STR(v)->len));
    case T_LIST: return mk_int(LIST(v)->n);
    case T_DICT: return mk_int(DICT(v)->n);
    case T_RANGE: { Range *r = (Range *)v.u.o; int64_t n = r->incl ? r->b - r->a + 1 : r->b - r->a; return mk_int(n < 0 ? 0 : n); }
    default: fail("len() of %s", type_name(v));
    }
}
B(str) { arity("str", argc, 0, 1); return argc ? to_str(argv[0]) : str_c(""); }
B(repr) { arity("repr", argc, 1, 1); SB b = {0}; to_sb(argv[0], &b, true); return sb_done(&b); }
B(int) {
    arity("int", argc, 1, 2);
    TV v = argv[0];
    if (v.t == T_INT) return v;
    if (v.t == T_FLOAT) return mk_int((int64_t)trunc(v.u.f));
    if (v.t == T_BOOL) return mk_int(v.u.i);
    if (v.t != T_STR) fail("int() of %s", type_name(v));
    int radix = argc > 1 ? (int)intarg("int", argv[1]) : 10;
    char buf[80];
    size_t n = 0;
    const char *s = STR(v)->s;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    for (; *s && n < sizeof buf - 1; s++) if (*s != '_') buf[n++] = *s;
    while (n && (buf[n - 1] == ' ' || buf[n - 1] == '\n' || buf[n - 1] == '\t' || buf[n - 1] == '\r')) n--;
    buf[n] = 0;
    const char *t = buf;
    bool neg = *t == '-';
    if (neg) t++;
    if (radix == 10) {
        if (t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) { radix = 16; t += 2; }
        else if (t[0] == '0' && t[1] == 'b') { radix = 2; t += 2; }
    }
    char *end;
    unsigned long long u = strtoull(t, &end, radix);
    if (!*t || *end || *t == '-' || *t == '+' || radix < 2 || radix > 36) {
        char shown[80];
        repr_buf(v, shown, sizeof shown);
        fail("int(): invalid literal %s", shown);
    }
    return mk_int(neg ? -(int64_t)u : (int64_t)u);
}
B(float) {
    arity("float", argc, 1, 1);
    TV v = argv[0];
    if (v.t == T_STR) {
        char *end;
        const char *s = STR(v)->s;
        while (*s == ' ') s++;
        double d = strtod(s, &end);
        while (*end == ' ' || *end == '\n') end++;
        if (end == s || *end) {
            char shown[80];
            repr_buf(v, shown, sizeof shown);
            fail("float(): invalid literal %s", shown);
        }
        return mk_float(d);
    }
    if (v.t == T_QTY) {
        SB b = {0};
        if (QTY(v)->unit >= 0) sb_puts(&b, SYM(R.units[QTY(v)->unit].canon)); else dim_name(QTY(v)->dim, &b);
        char unit[40];
        snprintf(unit, sizeof unit, "%s", b.p);
        free(b.p);
        fail("float() of a quantity is ambiguous; use .in(\"%s\") or .si", unit);
    }
    return mk_float(num("float", v));
}
B(bool) { arity("bool", argc, 1, 1); return mk_bool(truthy(argv[0])); }
B(implements) {
    arity("implements", argc, 2, 2);
    if (argv[1].t != T_STR) fail("implements() expects an interface name");
    int want = find_sym(STR(argv[1])->s);
    if (want < 0 || !is_iface(want)) fail("implements(): unknown interface '%s'", STR(argv[1])->s);
    return mk_bool(argv[0].t == T_OBJ && satisfies(KID(((Inst *)argv[0].u.o)->cls->def, 3), want));
}
B(type) { arity("type", argc, 1, 1); return str_c(type_name(argv[0])); }
B(list) { arity("list", argc, 0, 1); return argc ? iterate(argv[0], 1) : mk_obj(&list_new(0)->h); }
B(dict) {
    arity("dict", argc, 0, 1);
    Dict *d = dict_new();
    if (!argc) return mk_obj(&d->h);
    push(mk_obj(&d->h));
    if (argv[0].t == T_DICT) {
        for (uint32_t i = 0; i < DICT(argv[0])->n; i++) dict_set(d, DICT(argv[0])->k[i], DICT(argv[0])->v[i]);
    } else {
        List *l = ITEMS(argv[0]);
        for (uint32_t i = 0; i < l->n; i++) {
            if (l->v[i].t != T_LIST || LIST(l->v[i])->n != 2) fail("dict() expects a list of [key, value] pairs");
            dict_set(d, LIST(l->v[i])->v[0], LIST(l->v[i])->v[1]);
        }
        R.sp--;
    }
    R.sp--;
    return mk_obj(&d->h);
}
B(range) {
    arity("range", argc, 1, 3);
    int64_t x = intarg("range", argv[0]), y = argc > 1 ? intarg("range", argv[1]) : 0;
    if (argc < 3) {
        Range *r = (Range *)alloc(T_RANGE, sizeof(Range));
        r->a = argc == 1 ? 0 : x;
        r->b = argc == 1 ? x : y;
        return mk_obj(&r->h);
    }
    int64_t step = intarg("range", argv[2]);
    if (!step) fail("range() step must not be zero");
    List *l = list_new(0);
    for (int64_t k = x; (step > 0 && k < y) || (step < 0 && k > y); k += step) list_push(l, mk_int(k));
    return mk_obj(&l->h);
}
B(abs) {
    arity("abs", argc, 1, 1);
    if (argv[0].t == T_INT) return mk_int(argv[0].u.i < 0 ? -argv[0].u.i : argv[0].u.i);
    if (argv[0].t == T_QTY) return mk_qty(fabs(QTY(argv[0])->si), QTY(argv[0])->dim, QTY(argv[0])->unit);
    return mk_float(fabs(num("abs", argv[0])));
}
static TV extreme(const char *name, int argc, TV *argv, bool want_max) {
    int base = R.sp;
    TV *vals = argv;
    int n = argc;
    if (argc == 1) { List *l = ITEMS(argv[0]); vals = l->v; n = (int)l->n; }
    if (!n) fail("%s() of empty sequence", name);
    TV best = vals[0];
    for (int i = 1; i < n; i++) {
        int c = compare(vals[i], best);
        if (want_max ? c > 0 : c < 0) best = vals[i];
    }
    R.sp = base;
    return best;
}
B(min) { return extreme("min", argc, argv, false); }
B(max) { return extreme("max", argc, argv, true); }
B(sum) {
    arity("sum", argc, 1, 2);
    int base = R.sp;
    List *l = ITEMS(argv[0]);
    TV acc = argc > 1 ? argv[1] : mk_int(0);
    push(acc);
    for (uint32_t i = 0; i < l->n; i++) { acc = binary(acc, OP_ADD, l->v[i]); R.stack[base + 1] = acc; }
    R.sp = base;
    return acc;
}
static TV int_if_whole(double f) {
    if (f == floor(f) && fabs(f) < 9.0e15) return mk_int((int64_t)f);
    return mk_float(f);
}
B(round) {
    arity("round", argc, 1, 2);
    if (argv[0].t == T_QTY) return quantity_method(argv[0], "round", argc - 1, argv + 1);
    double x = num("round", argv[0]);
    if (argc == 1) return mk_int((int64_t)round(x));
    double p = pow(10, (double)intarg("round", argv[1]));
    return mk_float(round(x * p) / p);
}
B(floor) { arity("floor", argc, 1, 1); return int_if_whole(floor(num("floor", argv[0]))); }
B(ceil) { arity("ceil", argc, 1, 1); return int_if_whole(ceil(num("ceil", argv[0]))); }
B(sqrt) {
    arity("sqrt", argc, 1, 1);
    if (argv[0].t == T_QTY) {
        Qty *q = QTY(argv[0]);
        int8_t d[8];
        for (int i = 0; i < 8; i++) {
            if (q->dim[i] % 2) fail("sqrt() of %s has no unit", describe_dim(q->dim));
            d[i] = (int8_t)(q->dim[i] / 2);
        }
        return mk_qty(sqrt(q->si), d, -1);
    }
    return mk_float(sqrt(num("sqrt", argv[0])));
}
static TV trig(const char *name, int argc, TV *argv, double (*f)(double)) {
    arity(name, argc, 1, 1);
    double r;
    if (!radians_of(argv[0], &r)) {
        char shown[64];
        show_buf(argv[0], shown, sizeof shown);
        fail("%s() expects an angle (radians or e.g. 30[deg]), got %s", name, shown);
    }
    return mk_float(f(r));
}
B(sin) { return trig("sin", argc, argv, sin); }
B(cos) { return trig("cos", argc, argv, cos); }
B(tan) { return trig("tan", argc, argv, tan); }
#define M1(name, expr) B(name) { arity(#name, argc, 1, 1); double x = num(#name, argv[0]); return mk_float(expr); }
M1(asin, asin(x)) M1(acos, acos(x)) M1(atan, atan(x)) M1(exp, exp(x)) M1(log10, log10(x))
M1(radians, x * (3.14159265358979323846 / 180.0)) M1(degrees, x * (180.0 / 3.14159265358979323846))
B(log) {
    arity("log", argc, 1, 2);
    double x = num("log", argv[0]);
    return mk_float(argc > 1 ? log(x) / log(num("log", argv[1])) : log(x));
}
B(atan2) { arity("atan2", argc, 2, 2); return mk_float(atan2(num("atan2", argv[0]), num("atan2", argv[1]))); }
B(hypot) { arity("hypot", argc, 2, 2); return mk_float(hypot(num("hypot", argv[0]), num("hypot", argv[1]))); }
B(pow) { arity("pow", argc, 2, 2); return binary(argv[0], OP_POW, argv[1]); }
B(clamp) {
    arity("clamp", argc, 3, 3);
    if (compare(argv[0], argv[1]) < 0) return argv[1];
    if (compare(argv[0], argv[2]) > 0) return argv[2];
    return argv[0];
}
B(lerp) {
    arity("lerp", argc, 3, 3);
    double x = num("lerp", argv[0]), y = num("lerp", argv[1]), t = num("lerp", argv[2]);
    return mk_float(x + (y - x) * t);
}
static void fn_and_seq(const char *name, TV *argv, TV *f, TV *s) {
    if (callable(argv[0])) { *f = argv[0]; *s = argv[1]; }
    else if (callable(argv[1])) { *f = argv[1]; *s = argv[0]; }
    else fail("%s() expects a function and a sequence", name);
}
B(map) {
    arity("map", argc, 2, 2);
    TV f, s;
    int base = R.sp;
    fn_and_seq("map", argv, &f, &s);
    List *l = ITEMS(s), *out = list_new(l->n);
    push(mk_obj(&out->h));
    for (uint32_t i = 0; i < l->n; i++) list_push(out, call1(f, l->v[i]));
    R.sp = base;
    return mk_obj(&out->h);
}
B(filter) {
    arity("filter", argc, 2, 2);
    TV f, s;
    int base = R.sp;
    fn_and_seq("filter", argv, &f, &s);
    List *l = ITEMS(s), *out = list_new(0);
    push(mk_obj(&out->h));
    for (uint32_t i = 0; i < l->n; i++) if (truthy(call1(f, l->v[i]))) list_push(out, l->v[i]);
    R.sp = base;
    return mk_obj(&out->h);
}
B(reduce) {
    arity("reduce", argc, 2, 3);
    TV f, s;
    int base = R.sp;
    fn_and_seq("reduce", argv, &f, &s);
    List *l = ITEMS(s);
    uint32_t i = 0;
    TV acc;
    if (argc > 2) acc = argv[2];
    else {
        if (!l->n) fail("reduce() of empty sequence with no initial value");
        acc = l->v[i++];
    }
    push(acc);
    for (; i < l->n; i++) { acc = call2(f, acc, l->v[i]); R.stack[base + 1] = acc; }
    R.sp = base;
    return acc;
}
B(sorted) {
    arity("sorted", argc, 1, 2);
    int base = R.sp;
    push(iterate(argv[0], 1));
    TV r = sort_values(R.stack[base], argc > 1 ? &argv[1] : NULL);
    R.sp = base;
    return r;
}
B(reversed) {
    arity("reversed", argc, 1, 1);
    TV l = iterate(argv[0], 1);
    for (uint32_t i = 0, n = LIST(l)->n; i < n / 2; i++) { TV t = LIST(l)->v[i]; LIST(l)->v[i] = LIST(l)->v[n - 1 - i]; LIST(l)->v[n - 1 - i] = t; }
    return l;
}
B(enumerate) {
    arity("enumerate", argc, 1, 2);
    int base = R.sp;
    int64_t start = argc > 1 ? intarg("enumerate", argv[1]) : 0;
    List *l = ITEMS(argv[0]), *out = list_new(l->n);
    push(mk_obj(&out->h));
    for (uint32_t i = 0; i < l->n; i++) { TV pair[2] = {mk_int((int64_t)i + start), l->v[i]}; list_push(out, list_from(pair, 2)); }
    R.sp = base;
    return mk_obj(&out->h);
}
B(zip) {
    int base = R.sp;
    uint32_t n = argc ? UINT32_MAX : 0;
    for (int i = 0; i < argc; i++) { List *l = ITEMS(argv[i]); if (l->n < n) n = l->n; }
    List *out = list_new(n);
    push(mk_obj(&out->h));
    for (uint32_t k = 0; k < n; k++) {
        List *row = list_new((uint32_t)argc);
        for (int i = 0; i < argc; i++) row->v[i] = LIST(R.stack[base + i])->v[k];
        row->n = (uint32_t)argc;
        list_push(out, mk_obj(&row->h));
    }
    R.sp = base;
    return mk_obj(&out->h);
}
B(any) {
    arity("any", argc, 1, 1);
    List *l = ITEMS(argv[0]);
    bool r = false;
    for (uint32_t i = 0; i < l->n; i++) r |= truthy(l->v[i]);
    R.sp--;
    return mk_bool(r);
}
B(all) {
    arity("all", argc, 1, 1);
    List *l = ITEMS(argv[0]);
    bool r = true;
    for (uint32_t i = 0; i < l->n; i++) r &= truthy(l->v[i]);
    R.sp--;
    return mk_bool(r);
}
B(keys) { return builtin_method(argc ? argv[0] : NIL, "keys", 0, NULL); }
B(values) { return builtin_method(argc ? argv[0] : NIL, "values", 0, NULL); }
B(items) { return builtin_method(argc ? argv[0] : NIL, "items", 0, NULL); }
B(sleep) {
    arity("sleep", argc, 1, 1);
    double s;
    if (!seconds_of(argv[0], &s)) fail("sleep() expects seconds or a time quantity like 250[ms]");
    sleep_secs(s);
    return NIL;
}
B(sleep_ms) {
    arity("sleep_ms", argc, 1, 1);
    double s;
    if (argv[0].t == T_QTY) { if (!seconds_of(argv[0], &s)) fail("sleep_ms() expects milliseconds or a time quantity"); }
    else s = num("sleep_ms", argv[0]) / 1000.0;
    sleep_secs(s);
    return NIL;
}
B(quantity) {
    arity("quantity", argc, 2, 2);
    int u = unit_of(argv[1]);
    return mk_qty(num("quantity", argv[0]) * R.units[u].scale, R.units[u].dim, u);
}
B(signal) {
    arity("signal", argc, 0, 2);
    return signal_new(argc ? argv[0] : NIL, argc > 1 ? intarg("signal", argv[1]) : 256, NIL);
}
B(derive) {
    arity("derive", argc, 1, 1);
    if (!callable(argv[0])) fail("derive() expects a function, e.g. derive(|| a.get() * 2)");
    return signal_new(NIL, 1, argv[0]);
}
B(check) { (void)argc; (void)argv; fail("check() fuzzes contracts on the host (tulpa test); it is not available in firmware"); return NIL; }
B(millis) { (void)argc; (void)argv; return mk_int((int64_t)(tulpa_hal_micros() / 1000u)); }
B(micros) { (void)argc; (void)argv; return mk_int((int64_t)tulpa_hal_micros()); }
B(now) { (void)argc; (void)argv; return mk_float(now_secs()); }
B(randint) {
    arity("randint", argc, 2, 2);
    int64_t lo = intarg("randint", argv[0]), hi = intarg("randint", argv[1]);
    if (hi < lo) fail("randint(): empty range");
    return mk_int(lo + (int64_t)(rand_u64() % ((uint64_t)(hi - lo) + 1)));
}
B(random) { (void)argc; (void)argv; return mk_float((double)(rand_u64() >> 11) / 9007199254740992.0); }
B(choice) {
    arity("choice", argc, 1, 1);
    List *l = ITEMS(argv[0]);
    if (!l->n) fail("choice() from empty sequence");
    TV v = l->v[rand_u64() % l->n];
    R.sp--;
    return v;
}
B(read_file) { (void)argc; (void)argv; no_host("read_file"); return NIL; }
B(write_file) { (void)argc; (void)argv; no_host("write_file"); return NIL; }
B(append_file) { (void)argc; (void)argv; no_host("append_file"); return NIL; }
B(format) {
    arity("format", argc, 1, 2);
    SB b = {0};
    format_spec(argv[0], argc > 1 ? sarg("format", argv[1]) : "", &b);
    return sb_done(&b);
}
static TV prefixed(const char *name, TV v, int radix, const char *prefix) {
    int64_t n = intarg(name, v);
    SB b = {0};
    if (n < 0) { sb_putc(&b, '-'); n = -n; }
    radix_str(n, radix, false, prefix, &b);
    return sb_done(&b);
}
B(hex) { arity("hex", argc, 1, 1); return prefixed("hex", argv[0], 16, "0x"); }
B(bin) { arity("bin", argc, 1, 1); return prefixed("bin", argv[0], 2, "0b"); }
B(ord) {
    arity("ord", argc, 1, 1);
    const unsigned char *s = (const unsigned char *)sarg("ord", argv[0]);
    if (!*s) fail("ord() of empty string");
    if (s[0] < 0x80) return mk_int(s[0]);
    if (s[0] < 0xE0) return mk_int(((s[0] & 0x1F) << 6) | (s[1] & 0x3F));
    if (s[0] < 0xF0) return mk_int(((s[0] & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F));
    return mk_int(((s[0] & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F));
}
B(chr) {
    arity("chr", argc, 1, 1);
    int64_t c = intarg("chr", argv[0]);
    char b[5] = {0};
    if (c < 0 || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) fail("chr() arg out of range");
    if (c < 0x80) b[0] = (char)c;
    else if (c < 0x800) { b[0] = (char)(0xC0 | (c >> 6)); b[1] = (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { b[0] = (char)(0xE0 | (c >> 12)); b[1] = (char)(0x80 | ((c >> 6) & 0x3F)); b[2] = (char)(0x80 | (c & 0x3F)); }
    else { b[0] = (char)(0xF0 | (c >> 18)); b[1] = (char)(0x80 | ((c >> 12) & 0x3F)); b[2] = (char)(0x80 | ((c >> 6) & 0x3F)); b[3] = (char)(0x80 | (c & 0x3F)); }
    return str_n(b, c == 0 ? 1 : strlen(b));
}
B(bytes) {
    arity("bytes", argc, 1, 1);
    size_t n;
    uint8_t *b = to_bytes(argv[0], &n);
    TV r = from_bytes(b, n);
    free(b);
    return r;
}
B(decode) {
    arity("decode", argc, 1, 1);
    size_t n;
    uint8_t *b = to_bytes(argv[0], &n);
    TV r = str_n((const char *)b, n);
    free(b);
    return r;
}
B(int_from_bytes) {
    arity("int_from_bytes", argc, 1, 3);
    size_t n;
    uint8_t *b = to_bytes(argv[0], &n);
    if (!n || n > 8) { free(b); fail("int_from_bytes() needs 1..8 bytes"); }
    bool little = argc > 1 && argv[1].t == T_STR && !strcmp(STR(argv[1])->s, "little");
    bool is_signed = argc > 2 && truthy(argv[2]);
    uint64_t u = 0;
    for (size_t i = 0; i < n; i++) u = (u << 8) | b[little ? n - 1 - i : i];
    free(b);
    size_t bits = n * 8;
    if (is_signed && bits < 64 && ((u >> (bits - 1)) & 1)) return mk_int((int64_t)u - ((int64_t)1 << bits));
    return mk_int((int64_t)u);
}
B(int_to_bytes) {
    arity("int_to_bytes", argc, 2, 3);
    int64_t v = intarg("int_to_bytes", argv[0]), len = intarg("int_to_bytes", argv[1]);
    if (len < 1 || len > 8) fail("int_to_bytes() length must be 1..8");
    bool little = argc > 2 && argv[2].t == T_STR && !strcmp(STR(argv[2])->s, "little");
    uint8_t out[8];
    for (int64_t k = 0; k < len; k++) out[little ? k : len - 1 - k] = (uint8_t)((v >> (8 * k)) & 0xff);
    return from_bytes(out, (size_t)len);
}
B(error) {
    char msg[200] = "error";
    if (argc) show_buf(argv[0], msg, sizeof msg);
    fail("%s", msg);
    return NIL;
}
B(exit) {
    int64_t code = 0;
    if (argc) as_i64(argv[0], &code);
    exit((int)code);
    return NIL;
}
B(join_all) { (void)argc; (void)argv; drain_tasks(); return NIL; }
B(await_all) { arity("await_all", argc, 1, 1); return await_value(argv[0]); }

/* ---------------------------------------------------------------- kin:: */

#define KG 9.81
#define RAD(x) ((x) * (3.14159265358979323846 / 180.0))
#define DEG(x) ((x) * (180.0 / 3.14159265358979323846))
B(kin_velocity) { arity("kin::velocity", argc, 3, 3); return mk_float(num("velocity", argv[0]) + num("velocity", argv[1]) * num("velocity", argv[2])); }
B(kin_position) {
    arity("kin::position", argc, 4, 4);
    double x0 = num("position", argv[0]), v0 = num("position", argv[1]), a = num("position", argv[2]), t = num("position", argv[3]);
    return mk_float(x0 + v0 * t + 0.5 * a * t * t);
}
B(kin_acceleration) {
    arity("kin::acceleration", argc, 2, 2);
    double t = num("acceleration", argv[1]);
    if (t == 0) fail("kin::acceleration: time must be non-zero");
    return mk_float(num("acceleration", argv[0]) / t);
}
B(kin_time_of_flight) { arity("kin::time_of_flight", argc, 2, 2); return mk_float(2.0 * num("tof", argv[0]) * sin(RAD(num("tof", argv[1]))) / KG); }
B(kin_range) { arity("kin::range", argc, 2, 2); double v = num("range", argv[0]); return mk_float(v * v * sin(RAD(2.0 * num("range", argv[1]))) / KG); }
B(kin_max_height) { arity("kin::max_height", argc, 2, 2); double s = num("max_height", argv[0]) * sin(RAD(num("max_height", argv[1]))); return mk_float(s * s / (2.0 * KG)); }
B(kin_fk2) {
    arity("kin::fk2", argc, 4, 4);
    double l1 = num("fk2", argv[0]), l2 = num("fk2", argv[1]), t1 = RAD(num("fk2", argv[2])), t2 = RAD(num("fk2", argv[3]));
    TV xy[2] = {mk_float(l1 * cos(t1) + l2 * cos(t1 + t2)), mk_float(l1 * sin(t1) + l2 * sin(t1 + t2))};
    return list_from(xy, 2);
}
B(kin_ik2) {
    arity("kin::ik2", argc, 4, 5);
    double l1 = num("ik2", argv[0]), l2 = num("ik2", argv[1]), x = num("ik2", argv[2]), y = num("ik2", argv[3]);
    double c2 = (x * x + y * y - l1 * l1 - l2 * l2) / (2.0 * l1 * l2);
    if (!(c2 >= -1.0 && c2 <= 1.0)) {
        SB b = {0};
        sb_puts(&b, "kin::ik2: target (");
        fmt_shortest(x, &b); sb_puts(&b, ", "); fmt_shortest(y, &b);
        sb_puts(&b, ") is out of reach");
        char msg[120];
        snprintf(msg, sizeof msg, "%s", b.p);
        free(b.p);
        fail("%s", msg);
    }
    double t2 = acos(c2);
    if (argc > 4 && truthy(argv[4])) t2 = -t2;
    double t1 = atan2(y, x) - atan2(l2 * sin(t2), l1 + l2 * cos(t2));
    TV out[2] = {mk_float(DEG(t1)), mk_float(DEG(t2))};
    return list_from(out, 2);
}
/* ---------------------------------------------------------------- str / list / dict methods */

#define IS(s) (!strcmp(name, s))
#define FIRST() (argc ? argv[0] : (fail("%s() needs an argument", name), NIL))

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

static TV str_method(TV sv, const char *name, int argc, TV *argv) {
    Str *s = STR(sv);
    const char *p = s->s;
    size_t n = s->len;
#define ARG_S(k) (argc > (k) ? sarg(name, argv[k]) : (fail("%s() needs a string argument", name), ""))
    if (IS("len")) return mk_int((int64_t)u8_count(p, n));
    if (IS("upper") || IS("lower")) {
        TV r = str_n(p, n);
        for (size_t i = 0; i < n; i++) {
            char c = STR(r)->s[i];
            unsigned char prev = i ? (unsigned char)STR(r)->s[i - 1] : 0, u = (unsigned char)c;
            if (name[0] == 'u' && c >= 'a' && c <= 'z') STR(r)->s[i] = (char)(c - 32);
            if (name[0] == 'l' && c >= 'A' && c <= 'Z') STR(r)->s[i] = (char)(c + 32);
            /* Latin-1 letters (U+00C0..U+00FE) */
            if (prev == 0xC3 && name[0] == 'u' && u >= 0xA0 && u <= 0xBE && u != 0xB7) STR(r)->s[i] = (char)(u - 0x20);
            if (prev == 0xC3 && name[0] == 'l' && u >= 0x80 && u <= 0x9E && u != 0x97) STR(r)->s[i] = (char)(u + 0x20);
        }
        return r;
    }
    if (IS("strip") || IS("trim") || IS("lstrip") || IS("rstrip")) {
        size_t a = 0, b = n;
        if (name[0] != 'r') while (a < b && is_space(p[a])) a++;
        if (name[0] != 'l') while (b > a && is_space(p[b - 1])) b--;
        return str_n(p + a, b - a);
    }
    if (IS("split")) {
        List *l = list_new(0);
        push(mk_obj(&l->h));
        if (argc) {
            const char *sep = ARG_S(0);
            size_t sl = strlen(sep);
            if (!sl) {
                /* like Rust: "abc".split("") is ["", "a", "b", "c", ""] */
                list_push(l, str_c(""));
                for (size_t i = 0; i < n;) {
                    size_t j = i + 1;
                    while (j < n && ((unsigned char)p[j] & 0xC0) == 0x80) j++;
                    list_push(l, str_n(p + i, j - i));
                    i = j;
                }
                list_push(l, str_c(""));
            } else {
                const char *start = p, *hit;
                while ((hit = strstr(start, sep))) { list_push(l, str_n(start, (size_t)(hit - start))); start = hit + sl; }
                list_push(l, str_n(start, (size_t)(p + n - start)));
            }
        } else {
            size_t i = 0;
            while (i < n) {
                while (i < n && is_space(p[i])) i++;
                size_t j = i;
                while (j < n && !is_space(p[j])) j++;
                if (j > i) list_push(l, str_n(p + i, j - i));
                i = j;
            }
        }
        R.sp--;
        return mk_obj(&l->h);
    }
    if (IS("lines")) {
        List *l = list_new(0);
        push(mk_obj(&l->h));
        size_t i = 0;
        while (i < n) {
            size_t j = i;
            while (j < n && p[j] != '\n') j++;
            size_t end = j;
            if (end > i && p[end - 1] == '\r') end--;
            list_push(l, str_n(p + i, end - i));
            i = j + 1;
        }
        R.sp--;
        return mk_obj(&l->h);
    }
    if (IS("chars")) return iterate(sv, 1);
    if (IS("replace")) {
        const char *from = ARG_S(0), *to = ARG_S(1);
        size_t fl = strlen(from);
        SB b = {0};
        if (!fl) { sb_put(&b, p, n); return sb_done(&b); }
        const char *start = p, *hit;
        while ((hit = strstr(start, from))) { sb_put(&b, start, (size_t)(hit - start)); sb_puts(&b, to); start = hit + fl; }
        sb_puts(&b, start);
        return sb_done(&b);
    }
    if (IS("contains")) return mk_bool(strstr(p, ARG_S(0)) != NULL);
    if (IS("starts_with") || IS("startswith")) { const char *x = ARG_S(0); return mk_bool(strncmp(p, x, strlen(x)) == 0); }
    if (IS("ends_with") || IS("endswith")) {
        const char *x = ARG_S(0);
        size_t xl = strlen(x);
        return mk_bool(xl <= n && memcmp(p + n - xl, x, xl) == 0);
    }
    if (IS("find")) {
        const char *hit = strstr(p, ARG_S(0));
        return mk_int(hit ? (int64_t)u8_count(p, (size_t)(hit - p)) : -1);
    }
    if (IS("count")) {
        const char *x = ARG_S(0), *start = p, *hit;
        size_t xl = strlen(x);
        int64_t c = 0;
        if (!xl) return mk_int((int64_t)u8_count(p, n) + 1);
        while ((hit = strstr(start, x))) { c++; start = hit + xl; }
        return mk_int(c);
    }
    if (IS("join")) {
        if (!argc) fail("join() needs a list");
        List *l = ITEMS(argv[0]);
        SB b = {0};
        for (uint32_t i = 0; i < l->n; i++) { if (i) sb_put(&b, p, n); to_sb(l->v[i], &b, false); }
        R.sp--;
        return sb_done(&b);
    }
    if (IS("repeat")) {
        if (!argc) fail("repeat() needs a count");
        int64_t k = intarg("repeat", argv[0]);
        SB b = {0};
        for (int64_t i = 0; i < k; i++) sb_put(&b, p, n);
        return sb_done(&b);
    }
    if (IS("format")) return rust_format(p, argc, argv);
    if (IS("bytes") || IS("encode")) return from_bytes((const uint8_t *)p, n);
    if (IS("is_digit") || IS("isdigit")) {
        bool ok = n > 0;
        for (size_t i = 0; i < n; i++) ok &= p[i] >= '0' && p[i] <= '9';
        return mk_bool(ok);
    }
    if (IS("is_alpha") || IS("isalpha")) {
        bool ok = n > 0;
        for (size_t i = 0; i < n; i++) ok &= (p[i] >= 'a' && p[i] <= 'z') || (p[i] >= 'A' && p[i] <= 'Z') || ((unsigned char)p[i] & 0x80);
        return mk_bool(ok);
    }
    if (IS("to_int")) return b_int(1, &sv);
    if (IS("to_float")) return b_float(1, &sv);
    if (IS("pad_left") || IS("pad_right")) {
        if (!argc) fail("pad needs a width");
        int64_t w = intarg(name, argv[0]);
        size_t chars = u8_count(p, n);
        SB f = {0}, b = {0};
        if (argc > 1) to_sb(argv[1], &f, false); else sb_putc(&f, ' ');
        if (name[4] == 'r') sb_put(&b, p, n);
        for (int64_t i = (int64_t)chars; i < w; i++) sb_put(&b, f.p, f.n);
        if (name[4] == 'l') sb_put(&b, p, n);
        free(f.p);
        return sb_done(&b);
    }
    fail("str has no method '%s'", name);
#undef ARG_S
}

static __attribute__((noinline)) void not_in_list(TV x) {
    char shown[80];
    repr_buf(x, shown, sizeof shown);
    fail("remove(): %s not in list", shown);
}
static TV list_method(TV lv, const char *name, int argc, TV *argv) {
    List *l = LIST(lv);
    if (IS("len")) return mk_int(l->n);
    if (IS("push") || IS("append")) { list_push(l, FIRST()); return NIL; }
    if (IS("extend")) {
        List *more = ITEMS(FIRST());
        for (uint32_t i = 0; i < more->n; i++) list_push(l, more->v[i]);
        R.sp--;
        return NIL;
    }
    if (IS("pop")) {
        if (!argc) {
            if (!l->n) fail("pop() from empty list");
            return l->v[--l->n];
        }
        int64_t k = intarg("pop", argv[0]), n = l->n;
        if (k < 0) k += n;
        if (k < 0 || k >= n) fail("pop() index out of range");
        TV v = l->v[k];
        memmove(l->v + k, l->v + k + 1, (size_t)(n - k - 1) * sizeof(TV));
        l->n--;
        return v;
    }
    if (IS("insert")) {
        int64_t k = intarg("insert", FIRST()), n = l->n;
        if (argc < 2) fail("insert() needs (index, value)");
        if (k < 0) { k += n; if (k < 0) k = 0; } else if (k > n) k = n;
        list_push(l, NIL);
        memmove(l->v + k + 1, l->v + k, (size_t)(n - k) * sizeof(TV));
        l->v[k] = argv[1];
        return NIL;
    }
    if (IS("remove")) {
        TV x = FIRST();
        for (uint32_t i = 0; i < l->n; i++)
            if (equals(l->v[i], x)) {
                TV v = l->v[i];
                memmove(l->v + i, l->v + i + 1, (l->n - i - 1) * sizeof(TV));
                l->n--;
                return v;
            }
        not_in_list(x);
    }
    if (IS("clear")) { l->n = 0; return NIL; }
    if (IS("contains")) return mk_bool(contains(lv, argc ? argv[0] : NIL));
    if (IS("index")) {
        TV x = FIRST();
        for (uint32_t i = 0; i < l->n; i++) if (equals(l->v[i], x)) return mk_int(i);
        return mk_int(-1);
    }
    if (IS("count")) {
        TV x = FIRST();
        int64_t c = 0;
        for (uint32_t i = 0; i < l->n; i++) c += equals(l->v[i], x);
        return mk_int(c);
    }
    if (IS("first")) return l->n ? l->v[0] : NIL;
    if (IS("last")) return l->n ? l->v[l->n - 1] : NIL;
    if (IS("reverse")) {
        for (uint32_t i = 0, n = l->n; i < n / 2; i++) { TV t = l->v[i]; l->v[i] = l->v[n - 1 - i]; l->v[n - 1 - i] = t; }
        return NIL;
    }
    if (IS("sort") || IS("sorted")) {
        TV copy = list_from(l->v, l->n);
        push(copy);
        TV sorted = sort_values(copy, argc ? &argv[0] : NULL);
        R.sp--;
        if (name[4]) return sorted;
        l->n = 0;
        for (uint32_t i = 0; i < LIST(sorted)->n; i++) list_push(l, LIST(sorted)->v[i]);
        return NIL;
    }
    if (IS("copy")) return list_from(l->v, l->n);
    if (IS("join")) {
        SB sep = {0}, b = {0};
        if (argc) to_sb(argv[0], &sep, false);
        for (uint32_t i = 0; i < l->n; i++) { if (i && sep.n) sb_put(&b, sep.p, sep.n); to_sb(l->v[i], &b, false); }
        free(sep.p);
        return sb_done(&b);
    }
    if (IS("slice")) {
        Range r = {.a = argc ? intarg("slice", argv[0]) : 0, .b = argc > 1 ? intarg("slice", argv[1]) : (int64_t)l->n};
        uint32_t s, e;
        slice_bounds(&r, l->n, &s, &e);
        return list_from(l->v + s, e - s);
    }
    if (IS("map") || IS("filter")) {
        TV args[2] = {FIRST(), lv};
        return name[0] == 'm' ? b_map(2, args) : b_filter(2, args);
    }
    if (IS("reduce")) {
        TV args[3] = {FIRST(), lv, argc > 1 ? argv[1] : NIL};
        return b_reduce(argc > 1 ? 3 : 2, args);
    }
    if (IS("each") || IS("for_each") || IS("any") || IS("all")) {
        TV f = FIRST(), copy = list_from(l->v, l->n);
        push(copy);
        TV result = name[0] == 'a' ? mk_bool(name[1] == 'l') : NIL;
        for (uint32_t i = 0; i < LIST(copy)->n; i++) {
            bool t = truthy(call1(f, LIST(copy)->v[i]));
            if (IS("any") && t) { result = mk_bool(true); break; }
            if (IS("all") && !t) { result = mk_bool(false); break; }
        }
        R.sp--;
        return result;
    }
    if (IS("sum")) return b_sum(1, &lv);
    if (IS("min")) return b_min(1, &lv);
    if (IS("max")) return b_max(1, &lv);
    if (IS("enumerate")) return b_enumerate(1, &lv);
    if (IS("hex")) {
        SB b = {0};
        for (uint32_t i = 0; i < l->n; i++) {
            int64_t k;
            if (i) sb_putc(&b, ' ');
            if (as_i64(l->v[i], &k)) { if (k >= 0 && k < 16) sb_putc(&b, '0'); radix_str(k, 16, false, "", &b); }
            else sb_puts(&b, "??");
        }
        sb_puts(&b, "");
        return sb_done(&b);
    }
    fail("list has no method '%s'", name);
}

static TV dict_method(TV dv, const char *name, int argc, TV *argv) {
    Dict *d = DICT(dv);
    if (IS("len")) return mk_int(d->n);
    if (IS("get")) {
        TV k = FIRST();
        check_key(k);
        int i = dict_find(d, k);
        return i >= 0 ? d->v[i] : argc > 1 ? argv[1] : NIL;
    }
    if (IS("set") || IS("insert")) { dict_set(d, FIRST(), argc > 1 ? argv[1] : NIL); return NIL; }
    if (IS("has") || IS("contains") || IS("contains_key")) { TV k = FIRST(); check_key(k); return mk_bool(dict_find(d, k) >= 0); }
    if (IS("remove") || IS("pop")) {
        TV out, k = FIRST();
        check_key(k);
        if (dict_remove(d, k, &out)) return out;
        return argc > 1 ? argv[1] : NIL;
    }
    if (IS("keys")) return list_from(d->k, d->n);
    if (IS("values")) return list_from(d->v, d->n);
    if (IS("items")) return iterate(dv, 2);
    if (IS("copy")) {
        Dict *c = dict_new();
        for (uint32_t i = 0; i < d->n; i++) dict_set(c, d->k[i], d->v[i]);
        return mk_obj(&c->h);
    }
    if (IS("clear")) { d->n = 0; return NIL; }
    if (IS("update")) {
        TV o = FIRST();
        if (o.t == T_DICT) for (uint32_t i = 0; i < DICT(o)->n; i++) dict_set(d, DICT(o)->k[i], DICT(o)->v[i]);
        return NIL;
    }
    fail("dict has no method '%s'", name);
}

static TV builtin_method(TV o, const char *name, int argc, TV *argv) {
    switch (o.t) {
    case T_STR: return str_method(o, name, argc, argv);
    case T_LIST: return list_method(o, name, argc, argv);
    case T_DICT: return dict_method(o, name, argc, argv);
    case T_RANGE:
        if (IS("list") || IS("to_list")) return iterate(o, 1);
        if (IS("contains")) { if (!argc) fail("contains() needs an argument"); return mk_bool(contains(o, argv[0])); }
        if (IS("len")) return b_len(1, &o);
        {
            TV l = iterate(o, 1);
            push(l);
            TV r = list_method(l, name, argc, argv);
            R.sp--;
            return r;
        }
    case T_INT: case T_FLOAT: {
        TV args[4] = {o, argc > 0 ? argv[0] : NIL, argc > 1 ? argv[1] : NIL, NIL};
        if (IS("abs")) return b_abs(1, args);
        if (IS("round")) return b_round(argc + 1 > 2 ? 2 : argc + 1, args);
        if (IS("format")) return b_format(argc + 1 > 2 ? 2 : argc + 1, args);
        if (IS("clamp")) return b_clamp(argc + 1, args);
        if (IS("to_hex") || IS("hex")) { SB b = {0}; radix_str(intarg("hex", o), 16, false, "0x", &b); return sb_done(&b); }
        if (IS("bit")) {
            if (!argc) fail("bit() needs an index");
            return mk_int((intarg("bit", o) >> intarg("bit", argv[0])) & 1);
        }
        break;
    }
    case T_TASK:
        if (IS("done")) return mk_bool(((Task *)o.u.o)->state >= 2);
        if (IS("result") || IS("await")) return await_value(o);
        fail("task has no method '%s'", name);
    case T_FN: case T_BUILTIN:
        if (IS("call")) return call(o, argc, argv, 0, NULL, NULL);
        fail("fn has no method '%s'", name);
    default: break;
    }
    fail("%s has no method '%s'", type_name(o), name);
}
/* ---------------------------------------------------------------- devices */

enum { N_GPIO, N_I2C, N_SPI, N_UART, N_PWM, N_SERVO, N_PID, N_LINK };

/* Simulation hooks exist only in the sim HAL; elsewhere these weak references are null. */
__attribute__((weak)) void tulpa_sim_i2c_set(int64_t bus, int64_t addr, int64_t reg, const int64_t *data, int64_t n);
__attribute__((weak)) void tulpa_sim_i2c_get(int64_t bus, int64_t addr, int64_t reg, int64_t *out, int64_t n);
__attribute__((weak)) void tulpa_sim_gpio_input(int64_t pin, int64_t level);
__attribute__((weak)) int64_t tulpa_sim_gpio_level(int64_t pin);
__attribute__((weak)) void tulpa_sim_spi_respond(int64_t bus, int64_t cs, const int64_t *data, int64_t n);
__attribute__((weak)) void tulpa_sim_uart_feed(const uint8_t *data, size_t n);

#define XFER 256
static int64_t TX[XFER + 2], RX[XFER + 2];

static Native *native_new(int kind) {
    Native *n = (Native *)alloc(T_NATIVE, sizeof(Native));
    n->kind = (uint8_t)kind;
    n->extra = NIL;
    return n;
}
static int64_t fill_tx(TV v, int64_t at) {
    size_t n;
    uint8_t *b = to_bytes(v, &n);
    if (n + (size_t)at > XFER) { free(b); fail("transfer of %u bytes exceeds %d", (unsigned)n, XFER); }
    for (size_t i = 0; i < n; i++) TX[at + (int64_t)i] = b[i];
    free(b);
    return (int64_t)n + at;
}
static int64_t count_arg(const char *name, TV v) {
    int64_t n = intarg(name, v);
    if (n < 0) n = 0;
    if (n > XFER) fail("transfer of %lld bytes exceeds %d", (long long)n, XFER);
    return n;
}
static TV rx_list(int64_t n) {
    List *l = list_new((uint32_t)n);
    for (int64_t i = 0; i < n; i++) l->v[i] = mk_int(RX[i]);
    l->n = (uint32_t)n;
    return mk_obj(&l->h);
}
static bool parse_direction(TV v) {
    char d[24];
    show_buf(v, d, sizeof d);
    for (char *c = d; *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c + 32);
    if (!strcmp(d, "out") || !strcmp(d, "output")) return true;
    if (!strcmp(d, "in") || !strcmp(d, "input")) return false;
    fail("invalid GPIO direction '%s' (use \"in\" or \"out\")", d);
}
#define ARG(k, what) (argc > (k) ? argv[k] : (fail("missing argument '%s'", what), NIL))

B(gpio_new) {
    arity("GPIO::new", argc, 1, 2);
    int64_t pin = intarg("GPIO::new", argv[0]);
    if (pin < 0) fail("invalid GPIO pin %lld", (long long)pin);
    bool out = argc > 1 ? parse_direction(argv[1]) : true;
    Native *n = native_new(N_GPIO);
    tulpa_gpio_open(&n->d.gpio, (int32_t)pin, out);
    return mk_obj(&n->h);
}
B(i2c_new) {
    arity("I2C::new", argc, 1, 2);
    int64_t bus = argc == 1 ? 1 : intarg("I2C::new", argv[0]), addr = intarg("I2C::new", argv[argc - 1]);
    if (addr < 0 || addr > 0x7f) fail("I2C address 0x%llx out of 7-bit range", (long long)addr);
    Native *n = native_new(N_I2C);
    tulpa_i2c_open(&n->d.i2c, (int32_t)bus, (int32_t)addr);
    return mk_obj(&n->h);
}
B(i2c_scan) {
    arity("I2C::scan", argc, 0, 1);
    int64_t bus = argc ? intarg("I2C::scan", argv[0]) : 1;
    List *l = list_new(0);
    if (tulpa_sim_gpio_level) return mk_obj(&l->h); /* the simulated bus answers at every address */
    for (int addr = 0x08; addr < 0x78; addr++) {
        tulpa_i2c_t d = {.bus = (int32_t)bus, .addr = addr};
        uint8_t byte;
        if (tulpa_hal_i2c_init(&d) >= 0 && tulpa_hal_i2c_write_read(&d, NULL, 0, &byte, 1) >= 0) list_push(l, mk_int(addr));
    }
    return mk_obj(&l->h);
}
B(spi_new) {
    arity("SPI::new", argc, 0, 2);
    Native *n = native_new(N_SPI);
    tulpa_spi_open(&n->d.spi, argc ? (int32_t)intarg("SPI::new", argv[0]) : 0, argc > 1 ? (int32_t)intarg("SPI::new", argv[1]) : 0);
    return mk_obj(&n->h);
}
B(uart_new) {
    arity("UART::new", argc, 1, 2);
    Native *n = native_new(N_UART);
    TV nv = mk_obj(&n->h);
    push(nv);
    n->extra = to_str(argv[0]);
    R.sp--;
    tulpa_uart_open(&n->d.uart, STR(n->extra)->s, argc > 1 ? (int32_t)intarg("UART::new", argv[1]) : 9600);
    return nv;
}
B(pwm_new) {
    arity("PWM::new", argc, 0, 2);
    Native *n = native_new(N_PWM);
    tulpa_pwm_open(&n->d.pwm, argc ? (int32_t)intarg("PWM::new", argv[0]) : 0, argc > 1 ? (int32_t)intarg("PWM::new", argv[1]) : 0);
    return mk_obj(&n->h);
}
B(servo_new) {
    arity("Servo::new", argc, 0, 5);
    double g[5] = {0, 0, 500, 2500, 180};
    for (int i = 0; i < argc; i++) g[i] = num("Servo::new", argv[i]);
    Native *n = native_new(N_SERVO);
    tulpa_servo_open(&n->d.servo, (int32_t)g[0], (int32_t)g[1], g[2], g[3], g[4]);
    return mk_obj(&n->h);
}
B(pid_new) {
    arity("PID::new", argc, 3, 3);
    Native *n = native_new(N_PID);
    for (int i = 0; i < 3; i++) n->d.pid[i] = num("PID::new", argv[i]);
    return mk_obj(&n->h);
}

static double pwm_seconds(TV v, double unit_if_plain, const char *what) {
    double s;
    if (v.t == T_QTY) {
        if (!seconds_of(v, &s)) {
            char shown[48];
            show_buf(v, shown, sizeof shown);
            fail("%s expects a time, got %s", what, shown);
        }
    } else s = num(what, v) * unit_if_plain;
    if (s < 0) fail("%s must be non-negative", what);
    return s;
}

static TV link_method(TV o, const char *name, int argc, TV *argv);

static TV native_method(TV o, const char *name, int argc, TV *argv) {
    Native *n = (Native *)o.u.o;
    switch (n->kind) {
    case N_GPIO: {
        tulpa_gpio_t *g = &n->d.gpio;
        if (IS("set_high") || IS("on")) { tulpa_gpio_write(g, 1); return NIL; }
        if (IS("set_low") || IS("off")) { tulpa_gpio_write(g, 0); return NIL; }
        if (IS("write") || IS("set")) { tulpa_gpio_write(g, truthy(ARG(0, "level"))); return NIL; }
        if (IS("read") || IS("value")) return mk_int(tulpa_gpio_read(g));
        if (IS("is_high")) return mk_bool(tulpa_gpio_read(g) != 0);
        if (IS("is_low")) return mk_bool(tulpa_gpio_read(g) == 0);
        if (IS("toggle")) { tulpa_gpio_toggle(g); return mk_int(tulpa_gpio_read(g)); }
        if (IS("blink")) {
            int64_t times = intarg("blink", ARG(0, "times"));
            double ms = argc > 1 ? num("blink", argv[1]) : 250.0;
            if (ms < 0) ms = 0;
            for (int64_t i = 0; i < times; i++) {
                tulpa_gpio_write(g, 1);
                tulpa_sleep(ms / 1000.0);
                tulpa_gpio_write(g, 0);
                tulpa_sleep(ms / 1000.0);
            }
            return NIL;
        }
        if (IS("set_direction")) { tulpa_gpio_set_direction(g, parse_direction(ARG(0, "direction"))); return NIL; }
        if (IS("pin")) return mk_int(g->pin);
        if (IS("direction")) return str_c(g->output ? "out" : "in");
        fail("GPIO has no method '%s'", name);
    }
    case N_I2C: {
        tulpa_i2c_t *d = &n->d.i2c;
        int64_t reg = 0;
        bool has_reg = strstr(name, "reg") || IS("read_u16") || IS("read_i16");
        if (has_reg) {
            reg = intarg(name, ARG(0, "register"));
            if (reg < 0 || reg > 255) fail("byte value %lld out of range 0..255", (long long)reg);
        }
        if (IS("write")) { tulpa_i2c_write(d, TX, fill_tx(ARG(0, "bytes"), 0)); return NIL; }
        if (IS("read")) { int64_t k = count_arg("read", ARG(0, "count")); tulpa_i2c_read(d, RX, k); return rx_list(k); }
        if (IS("write_read")) {
            int64_t w = fill_tx(ARG(0, "bytes"), 0), k = count_arg("write_read", ARG(1, "count"));
            tulpa_i2c_write_read(d, TX, w, RX, k);
            return rx_list(k);
        }
        if (IS("write_reg")) {
            TX[0] = reg;
            tulpa_i2c_write(d, TX, fill_tx(ARG(1, "value"), 1));
            return NIL;
        }
        if (IS("read_reg")) return mk_int(tulpa_i2c_read_reg(d, reg));
        if (IS("read_regs")) { int64_t k = count_arg("read_regs", ARG(1, "count")); tulpa_i2c_read_regs(d, reg, RX, k); return rx_list(k); }
        if (IS("read_u16") || IS("read_i16")) {
            bool little = argc > 1 && argv[1].t == T_STR && !strcmp(STR(argv[1])->s, "little");
            return mk_int(tulpa_i2c_read_u16(d, reg, little, name[5] == 'i'));
        }
        if (IS("update_reg")) {
            int64_t mask = intarg(name, ARG(1, "mask")) & 0xff, val = intarg(name, ARG(2, "value")) & 0xff;
            int64_t cur = tulpa_i2c_read_reg(d, reg), nv = (cur & ~mask) | (val & mask);
            tulpa_i2c_write_reg(d, reg, nv);
            return mk_int(nv & 0xff);
        }
        if (IS("address")) return mk_int(d->addr);
        if (IS("bus")) return mk_int(d->bus);
        fail("I2C has no method '%s'", name);
    }
    case N_SPI: {
        tulpa_spi_t *d = &n->d.spi;
        if (IS("transfer") || IS("xfer")) { int64_t k = fill_tx(ARG(0, "bytes"), 0); tulpa_spi_transfer(d, TX, RX, k); return rx_list(k); }
        if (IS("write")) { int64_t k = fill_tx(ARG(0, "bytes"), 0); tulpa_spi_transfer(d, TX, RX, k); return NIL; }
        if (IS("read")) {
            int64_t k = count_arg("read", ARG(0, "count"));
            memset(TX, 0, sizeof TX);
            tulpa_spi_transfer(d, TX, RX, k);
            return rx_list(k);
        }
        if (IS("set_speed") || IS("set_bus_speed")) { tulpa_spi_set_speed(d, intarg("set_speed", ARG(0, "hz"))); return NIL; }
        if (IS("set_mode")) {
            int64_t mode = intarg("set_mode", ARG(0, "mode"));
            if (mode < 0 || mode > 3) fail("SPI mode must be 0..3");
            tulpa_spi_set_mode(d, mode);
            return NIL;
        }
        fail("SPI has no method '%s'", name);
    }
    case N_UART: {
        tulpa_uart_t *u = &n->d.uart;
        if (IS("send") || IS("write") || IS("send_line") || IS("println")) {
            int64_t k = fill_tx(ARG(0, "data"), 0);
            if (name[0] == 'p' || name[4] == '_') { if (k + 2 > XFER) fail("transfer exceeds %d bytes", XFER); TX[k++] = '\r'; TX[k++] = '\n'; }
            tulpa_uart_write(u, TX, k);
            return mk_int(k);
        }
        if (IS("receive") || IS("read") || IS("read_text") || IS("read_line") || IS("readline")) {
            bool line = name[4] == '_' && name[5] == 'l' ? true : IS("readline");
            bool text = IS("read_text");
            int64_t want = line ? XFER : text ? (argc ? count_arg(name, argv[0]) : XFER) : count_arg(name, ARG(0, "count"));
            int ti = line ? 0 : 1;
            int64_t timeout = argc > ti ? intarg(name, argv[ti]) : line ? 1000 : 100;
            uint64_t deadline = tulpa_hal_micros() + (uint64_t)(timeout < 0 ? 0 : timeout) * 1000u;
            uint8_t buf[XFER];
            int64_t got = 0;
            bool ended = false;
            while (got < want && !ended) {
                if (tulpa_uart_available(u) > 0) {
                    int64_t one;
                    tulpa_uart_read(u, &one, 1);
                    if (line && one == '\n') { ended = true; break; }
                    buf[got++] = (uint8_t)one;
                } else {
                    if (tulpa_hal_micros() >= deadline) break;
                    tulpa_hal_delay_us(200);
                }
            }
            if (line) {
                if (!ended && !got) return NIL;
                if (got && buf[got - 1] == '\r') got--;
            }
            if (line || text) return str_n((const char *)buf, (size_t)got);
            return from_bytes(buf, (size_t)got);
        }
        if (IS("available")) return mk_int(tulpa_uart_available(u));
        if (IS("port")) return n->extra;
        if (IS("baud")) return mk_int(u->baud);
        fail("UART has no method '%s'", name);
    }
    case N_PWM: {
        tulpa_pwm_t *p = &n->d.pwm;
        if (IS("frequency") || IS("set_frequency")) {
            static const int8_t HZ[8] = {0, 0, -1};
            TV v = ARG(0, "frequency");
            double hz;
            if (v.t == T_QTY) {
                if (!dim_eq(QTY(v)->dim, HZ)) {
                    char shown[48];
                    show_buf(v, shown, sizeof shown);
                    fail("frequency() expects Hz, got %s", shown);
                }
                hz = QTY(v)->si;
            } else hz = num("frequency", v);
            if (hz <= 0) fail("frequency must be > 0");
            tulpa_pwm_frequency(p, hz);
            return NIL;
        }
        if (IS("period")) { tulpa_pwm_period(p, pwm_seconds(ARG(0, "period"), 1e-9, "period")); return NIL; }
        if (IS("duty") || IS("set_duty")) {
            double f = num("duty", ARG(0, "fraction"));
            if (!(f >= 0 && f <= 1)) {
                SB b = {0};
                fmt_shortest(f, &b);
                char shown[40];
                snprintf(shown, sizeof shown, "%s", b.p);
                free(b.p);
                fail("duty fraction %s outside 0..1", shown);
            }
            tulpa_pwm_duty(p, f);
            return NIL;
        }
        if (IS("pulse") || IS("pulse_width")) { tulpa_pwm_pulse(p, pwm_seconds(ARG(0, "pulse"), 1e-6, "pulse")); return NIL; }
        if (IS("enable") || IS("on")) { tulpa_pwm_enable(p, 1); return NIL; }
        if (IS("disable") || IS("off")) { tulpa_pwm_enable(p, 0); return NIL; }
        if (IS("state")) {
            Dict *d = dict_new();
            push(mk_obj(&d->h));
            dict_set_c(d, "period_ns", mk_int(p->period_ns));
            dict_set_c(d, "duty_ns", mk_int(p->duty_ns));
            dict_set_c(d, "enabled", mk_bool(p->enabled));
            R.sp--;
            return mk_obj(&d->h);
        }
        fail("PWM has no method '%s'", name);
    }
    case N_SERVO: {
        tulpa_servo_t *s = &n->d.servo;
        if (IS("angle") || IS("write") || IS("move_to")) {
            if (!argc) {
                if (!s->attached) return NIL;
                int u = unit_find("deg", 3);
                return u >= 0 ? mk_qty(s->angle_deg * R.units[u].scale, R.units[u].dim, u) : mk_float(s->angle_deg);
            }
            double rad;
            if (argv[0].t == T_QTY) {
                if (!radians_of(argv[0], &rad)) {
                    char shown[48];
                    show_buf(argv[0], shown, sizeof shown);
                    fail("Servo.angle expects an angle, got %s", shown);
                }
            } else rad = RAD(num("angle", argv[0]));
            tulpa_servo_angle(s, rad);
            return NIL;
        }
        if (IS("center")) { tulpa_servo_center(s); return NIL; }
        if (IS("detach")) { tulpa_servo_detach(s); return NIL; }
        if (IS("pulse_us")) return mk_float(tulpa_servo_pulse_us(s));
        fail("Servo has no method '%s'", name);
    }
    case N_PID: {
        double *p = n->d.pid; /* kp ki kd integral prev_err has_prev lo hi has_limits */
        if (IS("update") || IS("step")) {
            arity("PID.update", argc, 3, 3);
            double sp = num("update", argv[0]), pv = num("update", argv[1]), dt = num("update", argv[2]);
            if (dt <= 0) fail("PID.update: dt must be > 0");
            double err = sp - pv, deriv = p[5] ? (err - p[4]) / dt : 0, cand = p[3] + err * dt;
            p[4] = err;
            p[5] = 1;
            double out = p[0] * err + p[1] * cand + p[2] * deriv;
            if (p[8] && (out > p[7] || out < p[6])) out = out > p[7] ? p[7] : p[6]; /* saturated: don't integrate */
            else p[3] = cand;
            return mk_float(out);
        }
        if (IS("set_limits")) {
            arity("PID.set_limits", argc, 2, 2);
            double lo = num("set_limits", argv[0]), hi = num("set_limits", argv[1]);
            if (lo > hi) fail("PID.set_limits: low > high");
            p[6] = lo; p[7] = hi; p[8] = 1;
            return NIL;
        }
        if (IS("set_gains")) {
            arity("PID.set_gains", argc, 3, 3);
            for (int i = 0; i < 3; i++) p[i] = num("set_gains", argv[i]);
            return NIL;
        }
        if (IS("reset")) { p[3] = 0; p[5] = 0; return NIL; }
        if (IS("integral")) return mk_float(p[3]);
        fail("PID has no method '%s'", name);
    }
    default: return link_method(o, name, argc, argv);
    }
}

/* ---------------------------------------------------------------- sim:: */

static void sim_only(const char *name, bool hook) {
    if (!hook) fail("sim::%s is only available when the program is built for the simulator (--target sim)", name);
}
B(sim_virtual_time) { (void)argc; (void)argv; return NIL; } /* the sim HAL clock is always virtual */
B(sim_advance) {
    arity("sim::advance", argc, 1, 1);
    double s;
    if (!seconds_of(argv[0], &s)) fail("sim::advance expects a duration, e.g. 250[ms]");
    sleep_secs(s);
    return NIL;
}
B(sim_backend) { (void)argc; (void)argv; return str_c(tulpa_sim_gpio_level ? "sim" : "hardware"); }
B(sim_gpio_input) {
    arity("sim::gpio_input", argc, 2, 2);
    sim_only("gpio_input", tulpa_sim_gpio_input != NULL);
    tulpa_sim_gpio_input(intarg("gpio_input", argv[0]), truthy(argv[1]));
    react();
    return NIL;
}
B(sim_gpio_level) {
    arity("sim::gpio_level", argc, 1, 1);
    sim_only("gpio_level", tulpa_sim_gpio_level != NULL);
    return mk_int(tulpa_sim_gpio_level(intarg("gpio_level", argv[0])));
}
B(sim_i2c_set) {
    arity("sim::i2c_set", argc, 3, 4);
    sim_only("i2c_set", tulpa_sim_i2c_set != NULL);
    int64_t n = fill_tx(argv[2], 0);
    tulpa_sim_i2c_set(argc > 3 ? intarg("i2c_set", argv[3]) : 1, intarg("i2c_set", argv[0]), intarg("i2c_set", argv[1]), TX, n);
    react();
    return NIL;
}
B(sim_i2c_get) {
    arity("sim::i2c_get", argc, 2, 4);
    sim_only("i2c_get", tulpa_sim_i2c_get != NULL);
    int64_t n = argc > 2 ? count_arg("i2c_get", argv[2]) : 1;
    tulpa_sim_i2c_get(argc > 3 ? intarg("i2c_get", argv[3]) : 1, intarg("i2c_get", argv[0]), intarg("i2c_get", argv[1]), RX, n);
    return rx_list(n);
}
B(sim_spi_respond) {
    arity("sim::spi_respond", argc, 3, 3);
    sim_only("spi_respond", tulpa_sim_spi_respond != NULL);
    int64_t n = fill_tx(argv[2], 0);
    tulpa_sim_spi_respond(intarg("spi_respond", argv[0]), intarg("spi_respond", argv[1]), TX, n);
    return NIL;
}
B(sim_uart_feed) {
    arity("sim::uart_feed", argc, 2, 2);
    sim_only("uart_feed", tulpa_sim_uart_feed != NULL);
    size_t n;
    uint8_t *b = to_bytes(argv[1], &n);
    tulpa_sim_uart_feed(b, n);
    free(b);
    react();
    return NIL;
}
/* ---------------------------------------------------------------- vendored cryptography
 *
 * Primitives for Tulpa Link encryption in firmware (Noise_XX_25519_ChaChaPoly_BLAKE2s), used
 * unmodified apart from joining the files into this one:
 *
 *  - Monocypher 4.0.2 (https://monocypher.org, commit 0d85f98c9d9b0227e42cf795cb527dff372b40a4):
 *    X25519 and RFC 8439 ChaCha20-Poly1305 (crypto_aead_init_ietf), crypto_wipe.
 *    Dual-licensed BSD-2-Clause or CC0-1.0; see the notice in the code below.
 *  - The BLAKE2 reference implementation (https://github.com/BLAKE2/BLAKE2, ref/, commit
 *    ed1974ea83433eba7b2d95c5dcd9ac33cb847913): BLAKE2s. CC0-1.0, OpenSSL or Apache-2.0.
 *
 * No primitive is implemented by Tulpa. Regenerate with `runtime/dyn/vendor-crypto.sh`. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* ======== monocypher.h ======== */
// Monocypher version __git__
//
// This file is dual-licensed.  Choose whichever licence you want from
// the two licences listed below.
//
// The first licence is a regular 2-clause BSD licence.  The second licence
// is the CC-0 from Creative Commons. It is intended to release Monocypher
// to the public domain.  The BSD licence serves as a fallback option.
//
// SPDX-License-Identifier: BSD-2-Clause OR CC0-1.0
//
// ------------------------------------------------------------------------
//
// Copyright (c) 2017-2019, Loup Vaillant
// All rights reserved.
//
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
// 1. Redistributions of source code must retain the above copyright
//    notice, this list of conditions and the following disclaimer.
//
// 2. Redistributions in binary form must reproduce the above copyright
//    notice, this list of conditions and the following disclaimer in the
//    documentation and/or other materials provided with the
//    distribution.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
//
// ------------------------------------------------------------------------
//
// Written in 2017-2019 by Loup Vaillant
//
// To the extent possible under law, the author(s) have dedicated all copyright
// and related neighboring rights to this software to the public domain
// worldwide.  This software is distributed without any warranty.
//
// You should have received a copy of the CC0 Public Domain Dedication along
// with this software.  If not, see
// <https://creativecommons.org/publicdomain/zero/1.0/>

#ifndef MONOCYPHER_H
#define MONOCYPHER_H

#include <stddef.h>
#include <stdint.h>

#ifdef MONOCYPHER_CPP_NAMESPACE
namespace MONOCYPHER_CPP_NAMESPACE {
#elif defined(__cplusplus)
extern "C" {
#endif

// Constant time comparisons
// -------------------------

// Return 0 if a and b are equal, -1 otherwise
int crypto_verify16(const uint8_t a[16], const uint8_t b[16]);
int crypto_verify32(const uint8_t a[32], const uint8_t b[32]);
int crypto_verify64(const uint8_t a[64], const uint8_t b[64]);


// Erase sensitive data
// --------------------
void crypto_wipe(void *secret, size_t size);


// Authenticated encryption
// ------------------------
void crypto_aead_lock(uint8_t       *cipher_text,
                      uint8_t        mac  [16],
                      const uint8_t  key  [32],
                      const uint8_t  nonce[24],
                      const uint8_t *ad,         size_t ad_size,
                      const uint8_t *plain_text, size_t text_size);
int crypto_aead_unlock(uint8_t       *plain_text,
                       const uint8_t  mac  [16],
                       const uint8_t  key  [32],
                       const uint8_t  nonce[24],
                       const uint8_t *ad,          size_t ad_size,
                       const uint8_t *cipher_text, size_t text_size);

// Authenticated stream
// --------------------
typedef struct {
	uint64_t counter;
	uint8_t  key[32];
	uint8_t  nonce[8];
} crypto_aead_ctx;

void crypto_aead_init_x(crypto_aead_ctx *ctx,
                        const uint8_t key[32], const uint8_t nonce[24]);
void crypto_aead_init_djb(crypto_aead_ctx *ctx,
                          const uint8_t key[32], const uint8_t nonce[8]);
void crypto_aead_init_ietf(crypto_aead_ctx *ctx,
                           const uint8_t key[32], const uint8_t nonce[12]);

void crypto_aead_write(crypto_aead_ctx *ctx,
                       uint8_t         *cipher_text,
                       uint8_t          mac[16],
                       const uint8_t   *ad        , size_t ad_size,
                       const uint8_t   *plain_text, size_t text_size);
int crypto_aead_read(crypto_aead_ctx *ctx,
                     uint8_t         *plain_text,
                     const uint8_t    mac[16],
                     const uint8_t   *ad        , size_t ad_size,
                     const uint8_t   *cipher_text, size_t text_size);


// General purpose hash (BLAKE2b)
// ------------------------------

// Direct interface
void crypto_blake2b(uint8_t *hash,          size_t hash_size,
                    const uint8_t *message, size_t message_size);

void crypto_blake2b_keyed(uint8_t *hash,          size_t hash_size,
                          const uint8_t *key,     size_t key_size,
                          const uint8_t *message, size_t message_size);

// Incremental interface
typedef struct {
	// Do not rely on the size or contents of this type,
	// for they may change without notice.
	uint64_t hash[8];
	uint64_t input_offset[2];
	uint64_t input[16];
	size_t   input_idx;
	size_t   hash_size;
} crypto_blake2b_ctx;

void crypto_blake2b_init(crypto_blake2b_ctx *ctx, size_t hash_size);
void crypto_blake2b_keyed_init(crypto_blake2b_ctx *ctx, size_t hash_size,
                               const uint8_t *key, size_t key_size);
void crypto_blake2b_update(crypto_blake2b_ctx *ctx,
                           const uint8_t *message, size_t message_size);
void crypto_blake2b_final(crypto_blake2b_ctx *ctx, uint8_t *hash);


// Password key derivation (Argon2)
// --------------------------------
#define CRYPTO_ARGON2_D  0
#define CRYPTO_ARGON2_I  1
#define CRYPTO_ARGON2_ID 2

typedef struct {
	uint32_t algorithm;  // Argon2d, Argon2i, Argon2id
	uint32_t nb_blocks;  // memory hardness, >= 8 * nb_lanes
	uint32_t nb_passes;  // CPU hardness, >= 1 (>= 3 recommended for Argon2i)
	uint32_t nb_lanes;   // parallelism level (single threaded anyway)
} crypto_argon2_config;

typedef struct {
	const uint8_t *pass;
	const uint8_t *salt;
	uint32_t pass_size;
	uint32_t salt_size;  // 16 bytes recommended
} crypto_argon2_inputs;

typedef struct {
	const uint8_t *key; // may be NULL if no key
	const uint8_t *ad;  // may be NULL if no additional data
	uint32_t key_size;  // 0 if no key (32 bytes recommended otherwise)
	uint32_t ad_size;   // 0 if no additional data
} crypto_argon2_extras;

extern const crypto_argon2_extras crypto_argon2_no_extras;

void crypto_argon2(uint8_t *hash, uint32_t hash_size, void *work_area,
                   crypto_argon2_config config,
                   crypto_argon2_inputs inputs,
                   crypto_argon2_extras extras);


// Key exchange (X-25519)
// ----------------------

// Shared secrets are not quite random.
// Hash them to derive an actual shared key.
void crypto_x25519_public_key(uint8_t       public_key[32],
                              const uint8_t secret_key[32]);
void crypto_x25519(uint8_t       raw_shared_secret[32],
                   const uint8_t your_secret_key  [32],
                   const uint8_t their_public_key [32]);

// Conversion to EdDSA
void crypto_x25519_to_eddsa(uint8_t eddsa[32], const uint8_t x25519[32]);

// scalar "division"
// Used for OPRF.  Be aware that exponential blinding is less secure
// than Diffie-Hellman key exchange.
void crypto_x25519_inverse(uint8_t       blind_salt [32],
                           const uint8_t private_key[32],
                           const uint8_t curve_point[32]);

// "Dirty" versions of x25519_public_key().
// Use with crypto_elligator_rev().
// Leaks 3 bits of the private key.
void crypto_x25519_dirty_small(uint8_t pk[32], const uint8_t sk[32]);
void crypto_x25519_dirty_fast (uint8_t pk[32], const uint8_t sk[32]);


// Signatures
// ----------

// EdDSA with curve25519 + BLAKE2b
void crypto_eddsa_key_pair(uint8_t secret_key[64],
                           uint8_t public_key[32],
                           uint8_t seed[32]);
void crypto_eddsa_sign(uint8_t        signature [64],
                       const uint8_t  secret_key[64],
                       const uint8_t *message, size_t message_size);
int crypto_eddsa_check(const uint8_t  signature [64],
                       const uint8_t  public_key[32],
                       const uint8_t *message, size_t message_size);

// Conversion to X25519
void crypto_eddsa_to_x25519(uint8_t x25519[32], const uint8_t eddsa[32]);

// EdDSA building blocks
void crypto_eddsa_trim_scalar(uint8_t out[32], const uint8_t in[32]);
void crypto_eddsa_reduce(uint8_t reduced[32], const uint8_t expanded[64]);
void crypto_eddsa_mul_add(uint8_t r[32],
                          const uint8_t a[32],
                          const uint8_t b[32],
                          const uint8_t c[32]);
void crypto_eddsa_scalarbase(uint8_t point[32], const uint8_t scalar[32]);
int crypto_eddsa_check_equation(const uint8_t signature[64],
                                const uint8_t public_key[32],
                                const uint8_t h_ram[32]);


// Chacha20
// --------

// Specialised hash.
// Used to hash X25519 shared secrets.
void crypto_chacha20_h(uint8_t       out[32],
                       const uint8_t key[32],
                       const uint8_t in [16]);

// Unauthenticated stream cipher.
// Don't forget to add authentication.
uint64_t crypto_chacha20_djb(uint8_t       *cipher_text,
                             const uint8_t *plain_text,
                             size_t         text_size,
                             const uint8_t  key[32],
                             const uint8_t  nonce[8],
                             uint64_t       ctr);
uint32_t crypto_chacha20_ietf(uint8_t       *cipher_text,
                              const uint8_t *plain_text,
                              size_t         text_size,
                              const uint8_t  key[32],
                              const uint8_t  nonce[12],
                              uint32_t       ctr);
uint64_t crypto_chacha20_x(uint8_t       *cipher_text,
                           const uint8_t *plain_text,
                           size_t         text_size,
                           const uint8_t  key[32],
                           const uint8_t  nonce[24],
                           uint64_t       ctr);


// Poly 1305
// ---------

// This is a *one time* authenticator.
// Disclosing the mac reveals the key.
// See crypto_lock() on how to use it properly.

// Direct interface
void crypto_poly1305(uint8_t        mac[16],
                     const uint8_t *message, size_t message_size,
                     const uint8_t  key[32]);

// Incremental interface
typedef struct {
	// Do not rely on the size or contents of this type,
	// for they may change without notice.
	uint8_t  c[16];  // chunk of the message
	size_t   c_idx;  // How many bytes are there in the chunk.
	uint32_t r  [4]; // constant multiplier (from the secret key)
	uint32_t pad[4]; // random number added at the end (from the secret key)
	uint32_t h  [5]; // accumulated hash
} crypto_poly1305_ctx;

void crypto_poly1305_init  (crypto_poly1305_ctx *ctx, const uint8_t key[32]);
void crypto_poly1305_update(crypto_poly1305_ctx *ctx,
                            const uint8_t *message, size_t message_size);
void crypto_poly1305_final (crypto_poly1305_ctx *ctx, uint8_t mac[16]);


// Elligator 2
// -----------

// Elligator mappings proper
void crypto_elligator_map(uint8_t curve [32], const uint8_t hidden[32]);
int  crypto_elligator_rev(uint8_t hidden[32], const uint8_t curve [32],
                          uint8_t tweak);

// Easy to use key pair generation
void crypto_elligator_key_pair(uint8_t hidden[32], uint8_t secret_key[32],
                               uint8_t seed[32]);

#ifdef __cplusplus
}
#endif

#endif // MONOCYPHER_H

/* ======== monocypher.c ======== */
// Monocypher version __git__
//
// This file is dual-licensed.  Choose whichever licence you want from
// the two licences listed below.
//
// The first licence is a regular 2-clause BSD licence.  The second licence
// is the CC-0 from Creative Commons. It is intended to release Monocypher
// to the public domain.  The BSD licence serves as a fallback option.
//
// SPDX-License-Identifier: BSD-2-Clause OR CC0-1.0
//
// ------------------------------------------------------------------------
//
// Copyright (c) 2017-2020, Loup Vaillant
// All rights reserved.
//
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
// 1. Redistributions of source code must retain the above copyright
//    notice, this list of conditions and the following disclaimer.
//
// 2. Redistributions in binary form must reproduce the above copyright
//    notice, this list of conditions and the following disclaimer in the
//    documentation and/or other materials provided with the
//    distribution.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
//
// ------------------------------------------------------------------------
//
// Written in 2017-2020 by Loup Vaillant
//
// To the extent possible under law, the author(s) have dedicated all copyright
// and related neighboring rights to this software to the public domain
// worldwide.  This software is distributed without any warranty.
//
// You should have received a copy of the CC0 Public Domain Dedication along
// with this software.  If not, see
// <https://creativecommons.org/publicdomain/zero/1.0/>

/* monocypher.h is above */

#ifdef MONOCYPHER_CPP_NAMESPACE
namespace MONOCYPHER_CPP_NAMESPACE {
#endif

/////////////////
/// Utilities ///
/////////////////
#define FOR_T(type, i, start, end) for (type i = (start); i < (end); i++)
#define FOR(i, start, end)         FOR_T(size_t, i, start, end)
#define COPY(dst, src, size)       FOR(_i_, 0, size) (dst)[_i_] = (src)[_i_]
#define ZERO(buf, size)            FOR(_i_, 0, size) (buf)[_i_] = 0
#define WIPE_CTX(ctx)              crypto_wipe(ctx   , sizeof(*(ctx)))
#define WIPE_BUFFER(buffer)        crypto_wipe(buffer, sizeof(buffer))
#define MIN(a, b)                  ((a) <= (b) ? (a) : (b))
#define MAX(a, b)                  ((a) >= (b) ? (a) : (b))

typedef int8_t   i8;
typedef uint8_t  u8;
typedef int16_t  i16;
typedef uint32_t u32;
typedef int32_t  i32;
typedef int64_t  i64;
typedef uint64_t u64;

static const u8 zero[128] = {0};

// returns the smallest positive integer y such that
// (x + y) % pow_2  == 0
// Basically, y is the "gap" missing to align x.
// Only works when pow_2 is a power of 2.
// Note: we use ~x+1 instead of -x to avoid compiler warnings
static size_t gap(size_t x, size_t pow_2)
{
	return (~x + 1) & (pow_2 - 1);
}

static u32 load24_le(const u8 s[3])
{
	return
		((u32)s[0] <<  0) |
		((u32)s[1] <<  8) |
		((u32)s[2] << 16);
}

static u32 load32_le(const u8 s[4])
{
	return
		((u32)s[0] <<  0) |
		((u32)s[1] <<  8) |
		((u32)s[2] << 16) |
		((u32)s[3] << 24);
}

static u64 load64_le(const u8 s[8])
{
	return load32_le(s) | ((u64)load32_le(s+4) << 32);
}

static void store32_le(u8 out[4], u32 in)
{
	out[0] =  in        & 0xff;
	out[1] = (in >>  8) & 0xff;
	out[2] = (in >> 16) & 0xff;
	out[3] = (in >> 24) & 0xff;
}

static void store64_le(u8 out[8], u64 in)
{
	store32_le(out    , (u32)in );
	store32_le(out + 4, in >> 32);
}

static void load32_le_buf (u32 *dst, const u8 *src, size_t size) {
	FOR(i, 0, size) { dst[i] = load32_le(src + i*4); }
}
static void load64_le_buf (u64 *dst, const u8 *src, size_t size) {
	FOR(i, 0, size) { dst[i] = load64_le(src + i*8); }
}
static void store32_le_buf(u8 *dst, const u32 *src, size_t size) {
	FOR(i, 0, size) { store32_le(dst + i*4, src[i]); }
}
static void store64_le_buf(u8 *dst, const u64 *src, size_t size) {
	FOR(i, 0, size) { store64_le(dst + i*8, src[i]); }
}

static u64 rotr64(u64 x, u64 n) { return (x >> n) ^ (x << (64 - n)); }
static u32 rotl32(u32 x, u32 n) { return (x << n) ^ (x >> (32 - n)); }

static int neq0(u64 diff)
{
	// constant time comparison to zero
	// return diff != 0 ? -1 : 0
	u64 half = (diff >> 32) | ((u32)diff);
	return (1 & ((half - 1) >> 32)) - 1;
}

static u64 x16(const u8 a[16], const u8 b[16])
{
	return (load64_le(a + 0) ^ load64_le(b + 0))
		|  (load64_le(a + 8) ^ load64_le(b + 8));
}
static u64 x32(const u8 a[32],const u8 b[32]){return x16(a,b)| x16(a+16, b+16);}
static u64 x64(const u8 a[64],const u8 b[64]){return x32(a,b)| x32(a+32, b+32);}
int crypto_verify16(const u8 a[16], const u8 b[16]){ return neq0(x16(a, b)); }
int crypto_verify32(const u8 a[32], const u8 b[32]){ return neq0(x32(a, b)); }
int crypto_verify64(const u8 a[64], const u8 b[64]){ return neq0(x64(a, b)); }

void crypto_wipe(void *secret, size_t size)
{
	volatile u8 *v_secret = (u8*)secret;
	ZERO(v_secret, size);
}

/////////////////
/// Chacha 20 ///
/////////////////
#define QUARTERROUND(a, b, c, d)	\
	a += b;  d = rotl32(d ^ a, 16); \
	c += d;  b = rotl32(b ^ c, 12); \
	a += b;  d = rotl32(d ^ a,  8); \
	c += d;  b = rotl32(b ^ c,  7)

static void chacha20_rounds(u32 out[16], const u32 in[16])
{
	// The temporary variables make Chacha20 10% faster.
	u32 t0  = in[ 0];  u32 t1  = in[ 1];  u32 t2  = in[ 2];  u32 t3  = in[ 3];
	u32 t4  = in[ 4];  u32 t5  = in[ 5];  u32 t6  = in[ 6];  u32 t7  = in[ 7];
	u32 t8  = in[ 8];  u32 t9  = in[ 9];  u32 t10 = in[10];  u32 t11 = in[11];
	u32 t12 = in[12];  u32 t13 = in[13];  u32 t14 = in[14];  u32 t15 = in[15];

	FOR (i, 0, 10) { // 20 rounds, 2 rounds per loop.
		QUARTERROUND(t0, t4, t8 , t12); // column 0
		QUARTERROUND(t1, t5, t9 , t13); // column 1
		QUARTERROUND(t2, t6, t10, t14); // column 2
		QUARTERROUND(t3, t7, t11, t15); // column 3
		QUARTERROUND(t0, t5, t10, t15); // diagonal 0
		QUARTERROUND(t1, t6, t11, t12); // diagonal 1
		QUARTERROUND(t2, t7, t8 , t13); // diagonal 2
		QUARTERROUND(t3, t4, t9 , t14); // diagonal 3
	}
	out[ 0] = t0;   out[ 1] = t1;   out[ 2] = t2;   out[ 3] = t3;
	out[ 4] = t4;   out[ 5] = t5;   out[ 6] = t6;   out[ 7] = t7;
	out[ 8] = t8;   out[ 9] = t9;   out[10] = t10;  out[11] = t11;
	out[12] = t12;  out[13] = t13;  out[14] = t14;  out[15] = t15;
}

static const u8 *chacha20_constant = (const u8*)"expand 32-byte k"; // 16 bytes

void crypto_chacha20_h(u8 out[32], const u8 key[32], const u8 in [16])
{
	u32 block[16];
	load32_le_buf(block     , chacha20_constant, 4);
	load32_le_buf(block +  4, key              , 8);
	load32_le_buf(block + 12, in               , 4);

	chacha20_rounds(block, block);

	// prevent reversal of the rounds by revealing only half of the buffer.
	store32_le_buf(out   , block   , 4); // constant
	store32_le_buf(out+16, block+12, 4); // counter and nonce
	WIPE_BUFFER(block);
}

u64 crypto_chacha20_djb(u8 *cipher_text, const u8 *plain_text,
                        size_t text_size, const u8 key[32], const u8 nonce[8],
                        u64 ctr)
{
	u32 input[16];
	load32_le_buf(input     , chacha20_constant, 4);
	load32_le_buf(input +  4, key              , 8);
	load32_le_buf(input + 14, nonce            , 2);
	input[12] = (u32) ctr;
	input[13] = (u32)(ctr >> 32);

	// Whole blocks
	u32    pool[16];
	size_t nb_blocks = text_size >> 6;
	FOR (i, 0, nb_blocks) {
		chacha20_rounds(pool, input);
		if (plain_text != 0) {
			FOR (j, 0, 16) {
				u32 p = pool[j] + input[j];
				store32_le(cipher_text, p ^ load32_le(plain_text));
				cipher_text += 4;
				plain_text  += 4;
			}
		} else {
			FOR (j, 0, 16) {
				u32 p = pool[j] + input[j];
				store32_le(cipher_text, p);
				cipher_text += 4;
			}
		}
		input[12]++;
		if (input[12] == 0) {
			input[13]++;
		}
	}
	text_size &= 63;

	// Last (incomplete) block
	if (text_size > 0) {
		if (plain_text == 0) {
			plain_text = zero;
		}
		chacha20_rounds(pool, input);
		u8 tmp[64];
		FOR (i, 0, 16) {
			store32_le(tmp + i*4, pool[i] + input[i]);
		}
		FOR (i, 0, text_size) {
			cipher_text[i] = tmp[i] ^ plain_text[i];
		}
		WIPE_BUFFER(tmp);
	}
	ctr = input[12] + ((u64)input[13] << 32) + (text_size > 0);

	WIPE_BUFFER(pool);
	WIPE_BUFFER(input);
	return ctr;
}

u32 crypto_chacha20_ietf(u8 *cipher_text, const u8 *plain_text,
                         size_t text_size,
                         const u8 key[32], const u8 nonce[12], u32 ctr)
{
	u64 big_ctr = ctr + ((u64)load32_le(nonce) << 32);
	return (u32)crypto_chacha20_djb(cipher_text, plain_text, text_size,
	                                key, nonce + 4, big_ctr);
}

u64 crypto_chacha20_x(u8 *cipher_text, const u8 *plain_text,
                      size_t text_size,
                      const u8 key[32], const u8 nonce[24], u64 ctr)
{
	u8 sub_key[32];
	crypto_chacha20_h(sub_key, key, nonce);
	ctr = crypto_chacha20_djb(cipher_text, plain_text, text_size,
	                          sub_key, nonce + 16, ctr);
	WIPE_BUFFER(sub_key);
	return ctr;
}

/////////////////
/// Poly 1305 ///
/////////////////

// h = (h + c) * r
// preconditions:
//   ctx->h <= 4_ffffffff_ffffffff_ffffffff_ffffffff
//   ctx->r <=   0ffffffc_0ffffffc_0ffffffc_0fffffff
//   end    <= 1
// Postcondition:
//   ctx->h <= 4_ffffffff_ffffffff_ffffffff_ffffffff
static void poly_blocks(crypto_poly1305_ctx *ctx, const u8 *in,
                        size_t nb_blocks, unsigned end)
{
	// Local all the things!
	const u32 r0 = ctx->r[0];
	const u32 r1 = ctx->r[1];
	const u32 r2 = ctx->r[2];
	const u32 r3 = ctx->r[3];
	const u32 rr0 = (r0 >> 2) * 5;  // lose 2 bits...
	const u32 rr1 = (r1 >> 2) + r1; // rr1 == (r1 >> 2) * 5
	const u32 rr2 = (r2 >> 2) + r2; // rr1 == (r2 >> 2) * 5
	const u32 rr3 = (r3 >> 2) + r3; // rr1 == (r3 >> 2) * 5
	const u32 rr4 = r0 & 3;         // ...recover 2 bits
	u32 h0 = ctx->h[0];
	u32 h1 = ctx->h[1];
	u32 h2 = ctx->h[2];
	u32 h3 = ctx->h[3];
	u32 h4 = ctx->h[4];

	FOR (i, 0, nb_blocks) {
		// h + c, without carry propagation
		const u64 s0 = (u64)h0 + load32_le(in);  in += 4;
		const u64 s1 = (u64)h1 + load32_le(in);  in += 4;
		const u64 s2 = (u64)h2 + load32_le(in);  in += 4;
		const u64 s3 = (u64)h3 + load32_le(in);  in += 4;
		const u32 s4 =      h4 + end;

		// (h + c) * r, without carry propagation
		const u64 x0 = s0*r0+ s1*rr3+ s2*rr2+ s3*rr1+ s4*rr0;
		const u64 x1 = s0*r1+ s1*r0 + s2*rr3+ s3*rr2+ s4*rr1;
		const u64 x2 = s0*r2+ s1*r1 + s2*r0 + s3*rr3+ s4*rr2;
		const u64 x3 = s0*r3+ s1*r2 + s2*r1 + s3*r0 + s4*rr3;
		const u32 x4 =                                s4*rr4;

		// partial reduction modulo 2^130 - 5
		const u32 u5 = x4 + (x3 >> 32); // u5 <= 7ffffff5
		const u64 u0 = (u5 >>  2) * 5 + (x0 & 0xffffffff);
		const u64 u1 = (u0 >> 32)     + (x1 & 0xffffffff) + (x0 >> 32);
		const u64 u2 = (u1 >> 32)     + (x2 & 0xffffffff) + (x1 >> 32);
		const u64 u3 = (u2 >> 32)     + (x3 & 0xffffffff) + (x2 >> 32);
		const u32 u4 = (u3 >> 32)     + (u5 & 3); // u4 <= 4

		// Update the hash
		h0 = u0 & 0xffffffff;
		h1 = u1 & 0xffffffff;
		h2 = u2 & 0xffffffff;
		h3 = u3 & 0xffffffff;
		h4 = u4;
	}
	ctx->h[0] = h0;
	ctx->h[1] = h1;
	ctx->h[2] = h2;
	ctx->h[3] = h3;
	ctx->h[4] = h4;
}

void crypto_poly1305_init(crypto_poly1305_ctx *ctx, const u8 key[32])
{
	ZERO(ctx->h, 5); // Initial hash is zero
	ctx->c_idx = 0;
	// load r and pad (r has some of its bits cleared)
	load32_le_buf(ctx->r  , key   , 4);
	load32_le_buf(ctx->pad, key+16, 4);
	FOR (i, 0, 1) { ctx->r[i] &= 0x0fffffff; }
	FOR (i, 1, 4) { ctx->r[i] &= 0x0ffffffc; }
}

void crypto_poly1305_update(crypto_poly1305_ctx *ctx,
                            const u8 *message, size_t message_size)
{
	// Avoid undefined NULL pointer increments with empty messages
	if (message_size == 0) {
		return;
	}

	// Align ourselves with block boundaries
	size_t aligned = MIN(gap(ctx->c_idx, 16), message_size);
	FOR (i, 0, aligned) {
		ctx->c[ctx->c_idx] = *message;
		ctx->c_idx++;
		message++;
		message_size--;
	}

	// If block is complete, process it
	if (ctx->c_idx == 16) {
		poly_blocks(ctx, ctx->c, 1, 1);
		ctx->c_idx = 0;
	}

	// Process the message block by block
	size_t nb_blocks = message_size >> 4;
	poly_blocks(ctx, message, nb_blocks, 1);
	message      += nb_blocks << 4;
	message_size &= 15;

	// remaining bytes (we never complete a block here)
	FOR (i, 0, message_size) {
		ctx->c[ctx->c_idx] = message[i];
		ctx->c_idx++;
	}
}

void crypto_poly1305_final(crypto_poly1305_ctx *ctx, u8 mac[16])
{
	// Process the last block (if any)
	// We move the final 1 according to remaining input length
	// (this will add less than 2^130 to the last input block)
	if (ctx->c_idx != 0) {
		ZERO(ctx->c + ctx->c_idx, 16 - ctx->c_idx);
		ctx->c[ctx->c_idx] = 1;
		poly_blocks(ctx, ctx->c, 1, 0);
	}

	// check if we should subtract 2^130-5 by performing the
	// corresponding carry propagation.
	u64 c = 5;
	FOR (i, 0, 4) {
		c  += ctx->h[i];
		c >>= 32;
	}
	c += ctx->h[4];
	c  = (c >> 2) * 5; // shift the carry back to the beginning
	// c now indicates how many times we should subtract 2^130-5 (0 or 1)
	FOR (i, 0, 4) {
		c += (u64)ctx->h[i] + ctx->pad[i];
		store32_le(mac + i*4, (u32)c);
		c = c >> 32;
	}
	WIPE_CTX(ctx);
}

void crypto_poly1305(u8     mac[16],  const u8 *message,
                     size_t message_size, const u8  key[32])
{
	crypto_poly1305_ctx ctx;
	crypto_poly1305_init  (&ctx, key);
	crypto_poly1305_update(&ctx, message, message_size);
	crypto_poly1305_final (&ctx, mac);
}

////////////////
/// BLAKE2 b ///
////////////////
static const u64 iv[8] = {
	0x6a09e667f3bcc908, 0xbb67ae8584caa73b,
	0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
	0x510e527fade682d1, 0x9b05688c2b3e6c1f,
	0x1f83d9abfb41bd6b, 0x5be0cd19137e2179,
};

static void blake2b_compress(crypto_blake2b_ctx *ctx, int is_last_block)
{
	static const u8 sigma[12][16] = {
		{  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 },
		{ 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 },
		{ 11,  8, 12,  0,  5,  2, 15, 13, 10, 14,  3,  6,  7,  1,  9,  4 },
		{  7,  9,  3,  1, 13, 12, 11, 14,  2,  6,  5, 10,  4,  0, 15,  8 },
		{  9,  0,  5,  7,  2,  4, 10, 15, 14,  1, 11, 12,  6,  8,  3, 13 },
		{  2, 12,  6, 10,  0, 11,  8,  3,  4, 13,  7,  5, 15, 14,  1,  9 },
		{ 12,  5,  1, 15, 14, 13,  4, 10,  0,  7,  6,  3,  9,  2,  8, 11 },
		{ 13, 11,  7, 14, 12,  1,  3,  9,  5,  0, 15,  4,  8,  6,  2, 10 },
		{  6, 15, 14,  9, 11,  3,  0,  8, 12,  2, 13,  7,  1,  4, 10,  5 },
		{ 10,  2,  8,  4,  7,  6,  1,  5, 15, 11,  9, 14,  3, 12, 13,  0 },
		{  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 },
		{ 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 },
	};

	// increment input offset
	u64   *x = ctx->input_offset;
	size_t y = ctx->input_idx;
	x[0] += y;
	if (x[0] < y) {
		x[1]++;
	}

	// init work vector
	u64 v0 = ctx->hash[0];  u64 v8  = iv[0];
	u64 v1 = ctx->hash[1];  u64 v9  = iv[1];
	u64 v2 = ctx->hash[2];  u64 v10 = iv[2];
	u64 v3 = ctx->hash[3];  u64 v11 = iv[3];
	u64 v4 = ctx->hash[4];  u64 v12 = iv[4] ^ ctx->input_offset[0];
	u64 v5 = ctx->hash[5];  u64 v13 = iv[5] ^ ctx->input_offset[1];
	u64 v6 = ctx->hash[6];  u64 v14 = iv[6] ^ (u64)~(is_last_block - 1);
	u64 v7 = ctx->hash[7];  u64 v15 = iv[7];

	// mangle work vector
	u64 *input = ctx->input;
#define BLAKE2_G(a, b, c, d, x, y)	\
	a += b + x;  d = rotr64(d ^ a, 32); \
	c += d;      b = rotr64(b ^ c, 24); \
	a += b + y;  d = rotr64(d ^ a, 16); \
	c += d;      b = rotr64(b ^ c, 63)
#define BLAKE2_ROUND(i)	\
	BLAKE2_G(v0, v4, v8 , v12, input[sigma[i][ 0]], input[sigma[i][ 1]]); \
	BLAKE2_G(v1, v5, v9 , v13, input[sigma[i][ 2]], input[sigma[i][ 3]]); \
	BLAKE2_G(v2, v6, v10, v14, input[sigma[i][ 4]], input[sigma[i][ 5]]); \
	BLAKE2_G(v3, v7, v11, v15, input[sigma[i][ 6]], input[sigma[i][ 7]]); \
	BLAKE2_G(v0, v5, v10, v15, input[sigma[i][ 8]], input[sigma[i][ 9]]); \
	BLAKE2_G(v1, v6, v11, v12, input[sigma[i][10]], input[sigma[i][11]]); \
	BLAKE2_G(v2, v7, v8 , v13, input[sigma[i][12]], input[sigma[i][13]]); \
	BLAKE2_G(v3, v4, v9 , v14, input[sigma[i][14]], input[sigma[i][15]])

#ifdef BLAKE2_NO_UNROLLING
	FOR (i, 0, 12) {
		BLAKE2_ROUND(i);
	}
#else
	BLAKE2_ROUND(0);  BLAKE2_ROUND(1);  BLAKE2_ROUND(2);  BLAKE2_ROUND(3);
	BLAKE2_ROUND(4);  BLAKE2_ROUND(5);  BLAKE2_ROUND(6);  BLAKE2_ROUND(7);
	BLAKE2_ROUND(8);  BLAKE2_ROUND(9);  BLAKE2_ROUND(10); BLAKE2_ROUND(11);
#endif

	// update hash
	ctx->hash[0] ^= v0 ^ v8;   ctx->hash[1] ^= v1 ^ v9;
	ctx->hash[2] ^= v2 ^ v10;  ctx->hash[3] ^= v3 ^ v11;
	ctx->hash[4] ^= v4 ^ v12;  ctx->hash[5] ^= v5 ^ v13;
	ctx->hash[6] ^= v6 ^ v14;  ctx->hash[7] ^= v7 ^ v15;
}

void crypto_blake2b_keyed_init(crypto_blake2b_ctx *ctx, size_t hash_size,
                               const u8 *key, size_t key_size)
{
	// initial hash
	COPY(ctx->hash, iv, 8);
	ctx->hash[0] ^= 0x01010000 ^ (key_size << 8) ^ hash_size;

	ctx->input_offset[0] = 0;  // beginning of the input, no offset
	ctx->input_offset[1] = 0;  // beginning of the input, no offset
	ctx->hash_size       = hash_size;
	ctx->input_idx       = 0;
	ZERO(ctx->input, 16);

	// if there is a key, the first block is that key (padded with zeroes)
	if (key_size > 0) {
		u8 key_block[128] = {0};
		COPY(key_block, key, key_size);
		// same as calling crypto_blake2b_update(ctx, key_block , 128)
		load64_le_buf(ctx->input, key_block, 16);
		ctx->input_idx = 128;
	}
}

void crypto_blake2b_init(crypto_blake2b_ctx *ctx, size_t hash_size)
{
	crypto_blake2b_keyed_init(ctx, hash_size, 0, 0);
}

void crypto_blake2b_update(crypto_blake2b_ctx *ctx,
                           const u8 *message, size_t message_size)
{
	// Avoid undefined NULL pointer increments with empty messages
	if (message_size == 0) {
		return;
	}

	// Align with word boundaries
	if ((ctx->input_idx & 7) != 0) {
		size_t nb_bytes = MIN(gap(ctx->input_idx, 8), message_size);
		size_t word     = ctx->input_idx >> 3;
		size_t byte     = ctx->input_idx & 7;
		FOR (i, 0, nb_bytes) {
			ctx->input[word] |= (u64)message[i] << ((byte + i) << 3);
		}
		ctx->input_idx += nb_bytes;
		message        += nb_bytes;
		message_size   -= nb_bytes;
	}

	// Align with block boundaries (faster than byte by byte)
	if ((ctx->input_idx & 127) != 0) {
		size_t nb_words = MIN(gap(ctx->input_idx, 128), message_size) >> 3;
		load64_le_buf(ctx->input + (ctx->input_idx >> 3), message, nb_words);
		ctx->input_idx += nb_words << 3;
		message        += nb_words << 3;
		message_size   -= nb_words << 3;
	}

	// Process block by block
	size_t nb_blocks = message_size >> 7;
	FOR (i, 0, nb_blocks) {
		if (ctx->input_idx == 128) {
			blake2b_compress(ctx, 0);
		}
		load64_le_buf(ctx->input, message, 16);
		message += 128;
		ctx->input_idx = 128;
	}
	message_size &= 127;

	if (message_size != 0) {
		// Compress block & flush input buffer as needed
		if (ctx->input_idx == 128) {
			blake2b_compress(ctx, 0);
			ctx->input_idx = 0;
		}
		if (ctx->input_idx == 0) {
			ZERO(ctx->input, 16);
		}
		// Fill remaining words (faster than byte by byte)
		size_t nb_words = message_size >> 3;
		load64_le_buf(ctx->input, message, nb_words);
		ctx->input_idx += nb_words << 3;
		message        += nb_words << 3;
		message_size   -= nb_words << 3;

		// Fill remaining bytes
		FOR (i, 0, message_size) {
			size_t word = ctx->input_idx >> 3;
			size_t byte = ctx->input_idx & 7;
			ctx->input[word] |= (u64)message[i] << (byte << 3);
			ctx->input_idx++;
		}
	}
}

void crypto_blake2b_final(crypto_blake2b_ctx *ctx, u8 *hash)
{
	blake2b_compress(ctx, 1); // compress the last block
	size_t hash_size = MIN(ctx->hash_size, 64);
	size_t nb_words  = hash_size >> 3;
	store64_le_buf(hash, ctx->hash, nb_words);
	FOR (i, nb_words << 3, hash_size) {
		hash[i] = (ctx->hash[i >> 3] >> (8 * (i & 7))) & 0xff;
	}
	WIPE_CTX(ctx);
}

void crypto_blake2b_keyed(u8 *hash,          size_t hash_size,
                          const u8 *key,     size_t key_size,
                          const u8 *message, size_t message_size)
{
	crypto_blake2b_ctx ctx;
	crypto_blake2b_keyed_init(&ctx, hash_size, key, key_size);
	crypto_blake2b_update    (&ctx, message, message_size);
	crypto_blake2b_final     (&ctx, hash);
}

void crypto_blake2b(u8 *hash, size_t hash_size, const u8 *msg, size_t msg_size)
{
	crypto_blake2b_keyed(hash, hash_size, 0, 0, msg, msg_size);
}

//////////////
/// Argon2 ///
//////////////
// references to R, Z, Q etc. come from the spec

// Argon2 operates on 1024 byte blocks.
typedef struct { u64 a[128]; } blk;

// updates a BLAKE2 hash with a 32 bit word, little endian.
static void blake_update_32(crypto_blake2b_ctx *ctx, u32 input)
{
	u8 buf[4];
	store32_le(buf, input);
	crypto_blake2b_update(ctx, buf, 4);
	WIPE_BUFFER(buf);
}

static void blake_update_32_buf(crypto_blake2b_ctx *ctx,
                                const u8 *buf, u32 size)
{
	blake_update_32(ctx, size);
	crypto_blake2b_update(ctx, buf, size);
}


static void copy_block(blk *o,const blk*in){FOR(i, 0, 128) o->a[i]  = in->a[i];}
static void  xor_block(blk *o,const blk*in){FOR(i, 0, 128) o->a[i] ^= in->a[i];}

// Hash with a virtually unlimited digest size.
// Doesn't extract more entropy than the base hash function.
// Mainly used for filling a whole kilobyte block with pseudo-random bytes.
// (One could use a stream cipher with a seed hash as the key, but
//  this would introduce another dependency —and point of failure.)
static void extended_hash(u8       *digest, u32 digest_size,
                          const u8 *input , u32 input_size)
{
	crypto_blake2b_ctx ctx;
	crypto_blake2b_init  (&ctx, MIN(digest_size, 64));
	blake_update_32      (&ctx, digest_size);
	crypto_blake2b_update(&ctx, input, input_size);
	crypto_blake2b_final (&ctx, digest);

	if (digest_size > 64) {
		// the conversion to u64 avoids integer overflow on
		// ludicrously big hash sizes.
		u32 r   = (u32)(((u64)digest_size + 31) >> 5) - 2;
		u32 i   =  1;
		u32 in  =  0;
		u32 out = 32;
		while (i < r) {
			// Input and output overlap. This is intentional
			crypto_blake2b(digest + out, 64, digest + in, 64);
			i   +=  1;
			in  += 32;
			out += 32;
		}
		crypto_blake2b(digest + out, digest_size - (32 * r), digest + in , 64);
	}
}

#define LSB(x) ((u64)(u32)x)
#define G(a, b, c, d)	\
	a += b + ((LSB(a) * LSB(b)) << 1);  d ^= a;  d = rotr64(d, 32); \
	c += d + ((LSB(c) * LSB(d)) << 1);  b ^= c;  b = rotr64(b, 24); \
	a += b + ((LSB(a) * LSB(b)) << 1);  d ^= a;  d = rotr64(d, 16); \
	c += d + ((LSB(c) * LSB(d)) << 1);  b ^= c;  b = rotr64(b, 63)
#define ROUND(v0,  v1,  v2,  v3,  v4,  v5,  v6,  v7,	\
              v8,  v9, v10, v11, v12, v13, v14, v15)	\
	G(v0, v4,  v8, v12);  G(v1, v5,  v9, v13); \
	G(v2, v6, v10, v14);  G(v3, v7, v11, v15); \
	G(v0, v5, v10, v15);  G(v1, v6, v11, v12); \
	G(v2, v7,  v8, v13);  G(v3, v4,  v9, v14)

// Core of the compression function G.  Computes Z from R in place.
static void g_rounds(blk *b)
{
	// column rounds (work_block = Q)
	for (int i = 0; i < 128; i += 16) {
		ROUND(b->a[i   ], b->a[i+ 1], b->a[i+ 2], b->a[i+ 3],
		      b->a[i+ 4], b->a[i+ 5], b->a[i+ 6], b->a[i+ 7],
		      b->a[i+ 8], b->a[i+ 9], b->a[i+10], b->a[i+11],
		      b->a[i+12], b->a[i+13], b->a[i+14], b->a[i+15]);
	}
	// row rounds (b = Z)
	for (int i = 0; i < 16; i += 2) {
		ROUND(b->a[i   ], b->a[i+ 1], b->a[i+ 16], b->a[i+ 17],
		      b->a[i+32], b->a[i+33], b->a[i+ 48], b->a[i+ 49],
		      b->a[i+64], b->a[i+65], b->a[i+ 80], b->a[i+ 81],
		      b->a[i+96], b->a[i+97], b->a[i+112], b->a[i+113]);
	}
}

const crypto_argon2_extras crypto_argon2_no_extras = { 0, 0, 0, 0 };

void crypto_argon2(u8 *hash, u32 hash_size, void *work_area,
                   crypto_argon2_config config,
                   crypto_argon2_inputs inputs,
                   crypto_argon2_extras extras)
{
	const u32 segment_size = config.nb_blocks / config.nb_lanes / 4;
	const u32 lane_size    = segment_size * 4;
	const u32 nb_blocks    = lane_size * config.nb_lanes; // rounding down

	// work area seen as blocks (must be suitably aligned)
	blk *blocks = (blk*)work_area;
	{
		u8 initial_hash[72]; // 64 bytes plus 2 words for future hashes
		crypto_blake2b_ctx ctx;
		crypto_blake2b_init (&ctx, 64);
		blake_update_32     (&ctx, config.nb_lanes ); // p: number of "threads"
		blake_update_32     (&ctx, hash_size);
		blake_update_32     (&ctx, config.nb_blocks);
		blake_update_32     (&ctx, config.nb_passes);
		blake_update_32     (&ctx, 0x13);             // v: version number
		blake_update_32     (&ctx, config.algorithm); // y: Argon2i, Argon2d...
		blake_update_32_buf (&ctx, inputs.pass, inputs.pass_size);
		blake_update_32_buf (&ctx, inputs.salt, inputs.salt_size);
		blake_update_32_buf (&ctx, extras.key,  extras.key_size);
		blake_update_32_buf (&ctx, extras.ad,   extras.ad_size);
		crypto_blake2b_final(&ctx, initial_hash); // fill 64 first bytes only

		// fill first 2 blocks of each lane
		u8 hash_area[1024];
		FOR_T(u32, l, 0, config.nb_lanes) {
			FOR_T(u32, i, 0, 2) {
				store32_le(initial_hash + 64, i); // first  additional word
				store32_le(initial_hash + 68, l); // second additional word
				extended_hash(hash_area, 1024, initial_hash, 72);
				load64_le_buf(blocks[l * lane_size + i].a, hash_area, 128);
			}
		}

		WIPE_BUFFER(initial_hash);
		WIPE_BUFFER(hash_area);
	}

	// Argon2i and Argon2id start with constant time indexing
	int constant_time = config.algorithm != CRYPTO_ARGON2_D;

	// Fill (and re-fill) the rest of the blocks
	//
	// Note: even though each segment within the same slice can be
	// computed in parallel, (one thread per lane), we are computing
	// them sequentially, because Monocypher doesn't support threads.
	//
	// Yet optimal performance (and therefore security) requires one
	// thread per lane. The only reason Monocypher supports multiple
	// lanes is compatibility.
	blk tmp;
	FOR_T(u32, pass, 0, config.nb_passes) {
		FOR_T(u32, slice, 0, 4) {
			// On the first slice of the first pass,
			// blocks 0 and 1 are already filled, hence pass_offset.
			u32 pass_offset  = pass == 0 && slice == 0 ? 2 : 0;
			u32 slice_offset = slice * segment_size;

			// Argon2id switches back to non-constant time indexing
			// after the first two slices of the first pass
			if (slice == 2 && config.algorithm == CRYPTO_ARGON2_ID) {
				constant_time = 0;
			}

			// Each iteration of the following loop may be performed in
			// a separate thread.  All segments must be fully completed
			// before we start filling the next slice.
			FOR_T(u32, segment, 0, config.nb_lanes) {
				blk index_block;
				u32 index_ctr = 1;
				FOR_T (u32, block, pass_offset, segment_size) {
					// Current and previous blocks
					u32  lane_offset   = segment * lane_size;
					blk *segment_start = blocks + lane_offset + slice_offset;
					blk *current       = segment_start + block;
					blk *previous      =
						block == 0 && slice_offset == 0
						? segment_start + lane_size - 1
						: segment_start + block - 1;

					u64 index_seed;
					if (constant_time) {
						if (block == pass_offset || (block % 128) == 0) {
							// Fill or refresh deterministic indices block

							// seed the beginning of the block...
							ZERO(index_block.a, 128);
							index_block.a[0] = pass;
							index_block.a[1] = segment;
							index_block.a[2] = slice;
							index_block.a[3] = nb_blocks;
							index_block.a[4] = config.nb_passes;
							index_block.a[5] = config.algorithm;
							index_block.a[6] = index_ctr;
							index_ctr++;

							// ... then shuffle it
							copy_block(&tmp, &index_block);
							g_rounds  (&index_block);
							xor_block (&index_block, &tmp);
							copy_block(&tmp, &index_block);
							g_rounds  (&index_block);
							xor_block (&index_block, &tmp);
						}
						index_seed = index_block.a[block % 128];
					} else {
						index_seed = previous->a[0];
					}

					// Establish the reference set.  *Approximately* comprises:
					// - The last 3 slices (if they exist yet)
					// - The already constructed blocks in the current segment
					u32 next_slice   = ((slice + 1) % 4) * segment_size;
					u32 window_start = pass == 0 ? 0     : next_slice;
					u32 nb_segments  = pass == 0 ? slice : 3;
					u64 lane         =
						pass == 0 && slice == 0
						? segment
						: (index_seed >> 32) % config.nb_lanes;
					u32 window_size  =
						nb_segments * segment_size +
						(lane  == segment ? block-1 :
						 block == 0       ? (u32)-1 : 0);

					// Find reference block
					u64  j1        = index_seed & 0xffffffff; // block selector
					u64  x         = (j1 * j1)         >> 32;
					u64  y         = (window_size * x) >> 32;
					u64  z         = (window_size - 1) - y;
					u64  ref       = (window_start + z) % lane_size;
					u32  index     = lane * lane_size + (u32)ref;
					blk *reference = blocks + index;

					// Shuffle the previous & reference block
					// into the current block
					copy_block(&tmp, previous);
					xor_block (&tmp, reference);
					if (pass == 0) { copy_block(current, &tmp); }
					else           { xor_block (current, &tmp); }
					g_rounds  (&tmp);
					xor_block (current, &tmp);
				}
			}
		}
	}

	// Wipe temporary block
	volatile u64* p = tmp.a;
	ZERO(p, 128);

	// XOR last blocks of each lane
	blk *last_block = blocks + lane_size - 1;
	FOR_T (u32, lane, 1, config.nb_lanes) {
		blk *next_block = last_block + lane_size;
		xor_block(next_block, last_block);
		last_block = next_block;
	}

	// Serialize last block
	u8 final_block[1024];
	store64_le_buf(final_block, last_block->a, 128);

	// Wipe work area
	p = (u64*)work_area;
	ZERO(p, 128 * nb_blocks);

	// Hash the very last block with H' into the output hash
	extended_hash(hash, hash_size, final_block, 1024);
	WIPE_BUFFER(final_block);
}

////////////////////////////////////
/// Arithmetic modulo 2^255 - 19 ///
////////////////////////////////////
//  Originally taken from SUPERCOP's ref10 implementation.
//  A bit bigger than TweetNaCl, over 4 times faster.

// field element
typedef i32 fe[10];

// field constants
//
// fe_one      : 1
// sqrtm1      : sqrt(-1)
// d           :     -121665 / 121666
// D2          : 2 * -121665 / 121666
// lop_x, lop_y: low order point in Edwards coordinates
// ufactor     : -sqrt(-1) * 2
// A2          : 486662^2  (A squared)
static const fe fe_one  = {1};
static const fe sqrtm1  = {
	-32595792, -7943725, 9377950, 3500415, 12389472,
	-272473, -25146209, -2005654, 326686, 11406482,
};
static const fe d       = {
	-10913610, 13857413, -15372611, 6949391, 114729,
	-8787816, -6275908, -3247719, -18696448, -12055116,
};
static const fe D2      = {
	-21827239, -5839606, -30745221, 13898782, 229458,
	15978800, -12551817, -6495438, 29715968, 9444199,
};
static const fe lop_x   = {
	21352778, 5345713, 4660180, -8347857, 24143090,
	14568123, 30185756, -12247770, -33528939, 8345319,
};
static const fe lop_y   = {
	-6952922, -1265500, 6862341, -7057498, -4037696,
	-5447722, 31680899, -15325402, -19365852, 1569102,
};
static const fe ufactor = {
	-1917299, 15887451, -18755900, -7000830, -24778944,
	544946, -16816446, 4011309, -653372, 10741468,
};
static const fe A2      = {
	12721188, 3529, 0, 0, 0, 0, 0, 0, 0, 0,
};

static void fe_0(fe h) {           ZERO(h  , 10); }
static void fe_1(fe h) { h[0] = 1; ZERO(h+1,  9); }

static void fe_copy(fe h,const fe f           ){FOR(i,0,10) h[i] =  f[i];      }
static void fe_neg (fe h,const fe f           ){FOR(i,0,10) h[i] = -f[i];      }
static void fe_add (fe h,const fe f,const fe g){FOR(i,0,10) h[i] = f[i] + g[i];}
static void fe_sub (fe h,const fe f,const fe g){FOR(i,0,10) h[i] = f[i] - g[i];}

static void fe_cswap(fe f, fe g, int b)
{
	i32 mask = -b; // -1 = 0xffffffff
	FOR (i, 0, 10) {
		i32 x = (f[i] ^ g[i]) & mask;
		f[i] = f[i] ^ x;
		g[i] = g[i] ^ x;
	}
}

static void fe_ccopy(fe f, const fe g, int b)
{
	i32 mask = -b; // -1 = 0xffffffff
	FOR (i, 0, 10) {
		i32 x = (f[i] ^ g[i]) & mask;
		f[i] = f[i] ^ x;
	}
}


// Signed carry propagation
// ------------------------
//
// Let t be a number.  It can be uniquely decomposed thus:
//
//    t = h*2^26 + l
//    such that -2^25 <= l < 2^25
//
// Let c = (t + 2^25) / 2^26            (rounded down)
//     c = (h*2^26 + l + 2^25) / 2^26   (rounded down)
//     c =  h   +   (l + 2^25) / 2^26   (rounded down)
//     c =  h                           (exactly)
// Because 0 <= l + 2^25 < 2^26
//
// Let u = t          - c*2^26
//     u = h*2^26 + l - h*2^26
//     u = l
// Therefore, -2^25 <= u < 2^25
//
// Additionally, if |t| < x, then |h| < x/2^26 (rounded down)
//
// Notations:
// - In C, 1<<25 means 2^25.
// - In C, x>>25 means floor(x / (2^25)).
// - All of the above applies with 25 & 24 as well as 26 & 25.
//
//
// Note on negative right shifts
// -----------------------------
//
// In C, x >> n, where x is a negative integer, is implementation
// defined.  In practice, all platforms do arithmetic shift, which is
// equivalent to division by 2^26, rounded down.  Some compilers, like
// GCC, even guarantee it.
//
// If we ever stumble upon a platform that does not propagate the sign
// bit (we won't), visible failures will show at the slightest test, and
// the signed shifts can be replaced by the following:
//
//     typedef struct { i64 x:39; } s25;
//     typedef struct { i64 x:38; } s26;
//     i64 shift25(i64 x) { s25 s; s.x = ((u64)x)>>25; return s.x; }
//     i64 shift26(i64 x) { s26 s; s.x = ((u64)x)>>26; return s.x; }
//
// Current compilers cannot optimise this, causing a 30% drop in
// performance.  Fairly expensive for something that never happens.
//
//
// Precondition
// ------------
//
// |t0|       < 2^63
// |t1|..|t9| < 2^62
//
// Algorithm
// ---------
// c   = t0 + 2^25 / 2^26   -- |c|  <= 2^36
// t0 -= c * 2^26           -- |t0| <= 2^25
// t1 += c                  -- |t1| <= 2^63
//
// c   = t4 + 2^25 / 2^26   -- |c|  <= 2^36
// t4 -= c * 2^26           -- |t4| <= 2^25
// t5 += c                  -- |t5| <= 2^63
//
// c   = t1 + 2^24 / 2^25   -- |c|  <= 2^38
// t1 -= c * 2^25           -- |t1| <= 2^24
// t2 += c                  -- |t2| <= 2^63
//
// c   = t5 + 2^24 / 2^25   -- |c|  <= 2^38
// t5 -= c * 2^25           -- |t5| <= 2^24
// t6 += c                  -- |t6| <= 2^63
//
// c   = t2 + 2^25 / 2^26   -- |c|  <= 2^37
// t2 -= c * 2^26           -- |t2| <= 2^25        < 1.1 * 2^25  (final t2)
// t3 += c                  -- |t3| <= 2^63
//
// c   = t6 + 2^25 / 2^26   -- |c|  <= 2^37
// t6 -= c * 2^26           -- |t6| <= 2^25        < 1.1 * 2^25  (final t6)
// t7 += c                  -- |t7| <= 2^63
//
// c   = t3 + 2^24 / 2^25   -- |c|  <= 2^38
// t3 -= c * 2^25           -- |t3| <= 2^24        < 1.1 * 2^24  (final t3)
// t4 += c                  -- |t4| <= 2^25 + 2^38 < 2^39
//
// c   = t7 + 2^24 / 2^25   -- |c|  <= 2^38
// t7 -= c * 2^25           -- |t7| <= 2^24        < 1.1 * 2^24  (final t7)
// t8 += c                  -- |t8| <= 2^63
//
// c   = t4 + 2^25 / 2^26   -- |c|  <= 2^13
// t4 -= c * 2^26           -- |t4| <= 2^25        < 1.1 * 2^25  (final t4)
// t5 += c                  -- |t5| <= 2^24 + 2^13 < 1.1 * 2^24  (final t5)
//
// c   = t8 + 2^25 / 2^26   -- |c|  <= 2^37
// t8 -= c * 2^26           -- |t8| <= 2^25        < 1.1 * 2^25  (final t8)
// t9 += c                  -- |t9| <= 2^63
//
// c   = t9 + 2^24 / 2^25   -- |c|  <= 2^38
// t9 -= c * 2^25           -- |t9| <= 2^24        < 1.1 * 2^24  (final t9)
// t0 += c * 19             -- |t0| <= 2^25 + 2^38*19 < 2^44
//
// c   = t0 + 2^25 / 2^26   -- |c|  <= 2^18
// t0 -= c * 2^26           -- |t0| <= 2^25        < 1.1 * 2^25  (final t0)
// t1 += c                  -- |t1| <= 2^24 + 2^18 < 1.1 * 2^24  (final t1)
//
// Postcondition
// -------------
//   |t0|, |t2|, |t4|, |t6|, |t8|  <  1.1 * 2^25
//   |t1|, |t3|, |t5|, |t7|, |t9|  <  1.1 * 2^24
#define FE_CARRY	\
	i64 c; \
	c = (t0 + ((i64)1<<25)) >> 26;  t0 -= c * ((i64)1 << 26);  t1 += c; \
	c = (t4 + ((i64)1<<25)) >> 26;  t4 -= c * ((i64)1 << 26);  t5 += c; \
	c = (t1 + ((i64)1<<24)) >> 25;  t1 -= c * ((i64)1 << 25);  t2 += c; \
	c = (t5 + ((i64)1<<24)) >> 25;  t5 -= c * ((i64)1 << 25);  t6 += c; \
	c = (t2 + ((i64)1<<25)) >> 26;  t2 -= c * ((i64)1 << 26);  t3 += c; \
	c = (t6 + ((i64)1<<25)) >> 26;  t6 -= c * ((i64)1 << 26);  t7 += c; \
	c = (t3 + ((i64)1<<24)) >> 25;  t3 -= c * ((i64)1 << 25);  t4 += c; \
	c = (t7 + ((i64)1<<24)) >> 25;  t7 -= c * ((i64)1 << 25);  t8 += c; \
	c = (t4 + ((i64)1<<25)) >> 26;  t4 -= c * ((i64)1 << 26);  t5 += c; \
	c = (t8 + ((i64)1<<25)) >> 26;  t8 -= c * ((i64)1 << 26);  t9 += c; \
	c = (t9 + ((i64)1<<24)) >> 25;  t9 -= c * ((i64)1 << 25);  t0 += c * 19; \
	c = (t0 + ((i64)1<<25)) >> 26;  t0 -= c * ((i64)1 << 26);  t1 += c; \
	h[0]=(i32)t0;  h[1]=(i32)t1;  h[2]=(i32)t2;  h[3]=(i32)t3;  h[4]=(i32)t4; \
	h[5]=(i32)t5;  h[6]=(i32)t6;  h[7]=(i32)t7;  h[8]=(i32)t8;  h[9]=(i32)t9

// Decodes a field element from a byte buffer.
// mask specifies how many bits we ignore.
// Traditionally we ignore 1. It's useful for EdDSA,
// which uses that bit to denote the sign of x.
// Elligator however uses positive representatives,
// which means ignoring 2 bits instead.
static void fe_frombytes_mask(fe h, const u8 s[32], unsigned nb_mask)
{
	u32 mask = 0xffffff >> nb_mask;
	i64 t0 =  load32_le(s);                    // t0 < 2^32
	i64 t1 =  load24_le(s +  4) << 6;          // t1 < 2^30
	i64 t2 =  load24_le(s +  7) << 5;          // t2 < 2^29
	i64 t3 =  load24_le(s + 10) << 3;          // t3 < 2^27
	i64 t4 =  load24_le(s + 13) << 2;          // t4 < 2^26
	i64 t5 =  load32_le(s + 16);               // t5 < 2^32
	i64 t6 =  load24_le(s + 20) << 7;          // t6 < 2^31
	i64 t7 =  load24_le(s + 23) << 5;          // t7 < 2^29
	i64 t8 =  load24_le(s + 26) << 4;          // t8 < 2^28
	i64 t9 = (load24_le(s + 29) & mask) << 2;  // t9 < 2^25
	FE_CARRY;                                  // Carry precondition OK
}

static void fe_frombytes(fe h, const u8 s[32])
{
	fe_frombytes_mask(h, s, 1);
}


// Precondition
//   |h[0]|, |h[2]|, |h[4]|, |h[6]|, |h[8]|  <  1.1 * 2^25
//   |h[1]|, |h[3]|, |h[5]|, |h[7]|, |h[9]|  <  1.1 * 2^24
//
// Therefore, |h| < 2^255-19
// There are two possibilities:
//
// - If h is positive, all we need to do is reduce its individual
//   limbs down to their tight positive range.
// - If h is negative, we also need to add 2^255-19 to it.
//   Or just remove 19 and chop off any excess bit.
static void fe_tobytes(u8 s[32], const fe h)
{
	i32 t[10];
	COPY(t, h, 10);
	i32 q = (19 * t[9] + (((i32) 1) << 24)) >> 25;
	//                 |t9|                    < 1.1 * 2^24
	//  -1.1 * 2^24  <  t9                     < 1.1 * 2^24
	//  -21  * 2^24  <  19 * t9                < 21  * 2^24
	//  -2^29        <  19 * t9 + 2^24         < 2^29
	//  -2^29 / 2^25 < (19 * t9 + 2^24) / 2^25 < 2^29 / 2^25
	//  -16          < (19 * t9 + 2^24) / 2^25 < 16
	FOR (i, 0, 5) {
		q += t[2*i  ]; q >>= 26; // q = 0 or -1
		q += t[2*i+1]; q >>= 25; // q = 0 or -1
	}
	// q =  0 iff h >= 0
	// q = -1 iff h <  0
	// Adding q * 19 to h reduces h to its proper range.
	q *= 19;  // Shift carry back to the beginning
	FOR (i, 0, 5) {
		t[i*2  ] += q;  q = t[i*2  ] >> 26;  t[i*2  ] -= q * ((i32)1 << 26);
		t[i*2+1] += q;  q = t[i*2+1] >> 25;  t[i*2+1] -= q * ((i32)1 << 25);
	}
	// h is now fully reduced, and q represents the excess bit.

	store32_le(s +  0, ((u32)t[0] >>  0) | ((u32)t[1] << 26));
	store32_le(s +  4, ((u32)t[1] >>  6) | ((u32)t[2] << 19));
	store32_le(s +  8, ((u32)t[2] >> 13) | ((u32)t[3] << 13));
	store32_le(s + 12, ((u32)t[3] >> 19) | ((u32)t[4] <<  6));
	store32_le(s + 16, ((u32)t[5] >>  0) | ((u32)t[6] << 25));
	store32_le(s + 20, ((u32)t[6] >>  7) | ((u32)t[7] << 19));
	store32_le(s + 24, ((u32)t[7] >> 13) | ((u32)t[8] << 12));
	store32_le(s + 28, ((u32)t[8] >> 20) | ((u32)t[9] <<  6));

	WIPE_BUFFER(t);
}

// Precondition
// -------------
//   |f0|, |f2|, |f4|, |f6|, |f8|  <  1.65 * 2^26
//   |f1|, |f3|, |f5|, |f7|, |f9|  <  1.65 * 2^25
//
//   |g0|, |g2|, |g4|, |g6|, |g8|  <  1.65 * 2^26
//   |g1|, |g3|, |g5|, |g7|, |g9|  <  1.65 * 2^25
static void fe_mul_small(fe h, const fe f, i32 g)
{
	i64 t0 = f[0] * (i64) g;  i64 t1 = f[1] * (i64) g;
	i64 t2 = f[2] * (i64) g;  i64 t3 = f[3] * (i64) g;
	i64 t4 = f[4] * (i64) g;  i64 t5 = f[5] * (i64) g;
	i64 t6 = f[6] * (i64) g;  i64 t7 = f[7] * (i64) g;
	i64 t8 = f[8] * (i64) g;  i64 t9 = f[9] * (i64) g;
	// |t0|, |t2|, |t4|, |t6|, |t8|  <  1.65 * 2^26 * 2^31  < 2^58
	// |t1|, |t3|, |t5|, |t7|, |t9|  <  1.65 * 2^25 * 2^31  < 2^57

	FE_CARRY; // Carry precondition OK
}

// Precondition
// -------------
//   |f0|, |f2|, |f4|, |f6|, |f8|  <  1.65 * 2^26
//   |f1|, |f3|, |f5|, |f7|, |f9|  <  1.65 * 2^25
//
//   |g0|, |g2|, |g4|, |g6|, |g8|  <  1.65 * 2^26
//   |g1|, |g3|, |g5|, |g7|, |g9|  <  1.65 * 2^25
static void fe_mul(fe h, const fe f, const fe g)
{
	// Everything is unrolled and put in temporary variables.
	// We could roll the loop, but that would make curve25519 twice as slow.
	i32 f0 = f[0]; i32 f1 = f[1]; i32 f2 = f[2]; i32 f3 = f[3]; i32 f4 = f[4];
	i32 f5 = f[5]; i32 f6 = f[6]; i32 f7 = f[7]; i32 f8 = f[8]; i32 f9 = f[9];
	i32 g0 = g[0]; i32 g1 = g[1]; i32 g2 = g[2]; i32 g3 = g[3]; i32 g4 = g[4];
	i32 g5 = g[5]; i32 g6 = g[6]; i32 g7 = g[7]; i32 g8 = g[8]; i32 g9 = g[9];
	i32 F1 = f1*2; i32 F3 = f3*2; i32 F5 = f5*2; i32 F7 = f7*2; i32 F9 = f9*2;
	i32 G1 = g1*19;  i32 G2 = g2*19;  i32 G3 = g3*19;
	i32 G4 = g4*19;  i32 G5 = g5*19;  i32 G6 = g6*19;
	i32 G7 = g7*19;  i32 G8 = g8*19;  i32 G9 = g9*19;
	// |F1|, |F3|, |F5|, |F7|, |F9|  <  1.65 * 2^26
	// |G0|, |G2|, |G4|, |G6|, |G8|  <  2^31
	// |G1|, |G3|, |G5|, |G7|, |G9|  <  2^30

	i64 t0 = f0*(i64)g0 + F1*(i64)G9 + f2*(i64)G8 + F3*(i64)G7 + f4*(i64)G6
	       + F5*(i64)G5 + f6*(i64)G4 + F7*(i64)G3 + f8*(i64)G2 + F9*(i64)G1;
	i64 t1 = f0*(i64)g1 + f1*(i64)g0 + f2*(i64)G9 + f3*(i64)G8 + f4*(i64)G7
	       + f5*(i64)G6 + f6*(i64)G5 + f7*(i64)G4 + f8*(i64)G3 + f9*(i64)G2;
	i64 t2 = f0*(i64)g2 + F1*(i64)g1 + f2*(i64)g0 + F3*(i64)G9 + f4*(i64)G8
	       + F5*(i64)G7 + f6*(i64)G6 + F7*(i64)G5 + f8*(i64)G4 + F9*(i64)G3;
	i64 t3 = f0*(i64)g3 + f1*(i64)g2 + f2*(i64)g1 + f3*(i64)g0 + f4*(i64)G9
	       + f5*(i64)G8 + f6*(i64)G7 + f7*(i64)G6 + f8*(i64)G5 + f9*(i64)G4;
	i64 t4 = f0*(i64)g4 + F1*(i64)g3 + f2*(i64)g2 + F3*(i64)g1 + f4*(i64)g0
	       + F5*(i64)G9 + f6*(i64)G8 + F7*(i64)G7 + f8*(i64)G6 + F9*(i64)G5;
	i64 t5 = f0*(i64)g5 + f1*(i64)g4 + f2*(i64)g3 + f3*(i64)g2 + f4*(i64)g1
	       + f5*(i64)g0 + f6*(i64)G9 + f7*(i64)G8 + f8*(i64)G7 + f9*(i64)G6;
	i64 t6 = f0*(i64)g6 + F1*(i64)g5 + f2*(i64)g4 + F3*(i64)g3 + f4*(i64)g2
	       + F5*(i64)g1 + f6*(i64)g0 + F7*(i64)G9 + f8*(i64)G8 + F9*(i64)G7;
	i64 t7 = f0*(i64)g7 + f1*(i64)g6 + f2*(i64)g5 + f3*(i64)g4 + f4*(i64)g3
	       + f5*(i64)g2 + f6*(i64)g1 + f7*(i64)g0 + f8*(i64)G9 + f9*(i64)G8;
	i64 t8 = f0*(i64)g8 + F1*(i64)g7 + f2*(i64)g6 + F3*(i64)g5 + f4*(i64)g4
	       + F5*(i64)g3 + f6*(i64)g2 + F7*(i64)g1 + f8*(i64)g0 + F9*(i64)G9;
	i64 t9 = f0*(i64)g9 + f1*(i64)g8 + f2*(i64)g7 + f3*(i64)g6 + f4*(i64)g5
	       + f5*(i64)g4 + f6*(i64)g3 + f7*(i64)g2 + f8*(i64)g1 + f9*(i64)g0;
	// t0 < 0.67 * 2^61
	// t1 < 0.41 * 2^61
	// t2 < 0.52 * 2^61
	// t3 < 0.32 * 2^61
	// t4 < 0.38 * 2^61
	// t5 < 0.22 * 2^61
	// t6 < 0.23 * 2^61
	// t7 < 0.13 * 2^61
	// t8 < 0.09 * 2^61
	// t9 < 0.03 * 2^61

	FE_CARRY; // Everything below 2^62, Carry precondition OK
}

// Precondition
// -------------
//   |f0|, |f2|, |f4|, |f6|, |f8|  <  1.65 * 2^26
//   |f1|, |f3|, |f5|, |f7|, |f9|  <  1.65 * 2^25
//
// Note: we could use fe_mul() for this, but this is significantly faster
static void fe_sq(fe h, const fe f)
{
	i32 f0 = f[0]; i32 f1 = f[1]; i32 f2 = f[2]; i32 f3 = f[3]; i32 f4 = f[4];
	i32 f5 = f[5]; i32 f6 = f[6]; i32 f7 = f[7]; i32 f8 = f[8]; i32 f9 = f[9];
	i32 f0_2  = f0*2;   i32 f1_2  = f1*2;   i32 f2_2  = f2*2;   i32 f3_2 = f3*2;
	i32 f4_2  = f4*2;   i32 f5_2  = f5*2;   i32 f6_2  = f6*2;   i32 f7_2 = f7*2;
	i32 f5_38 = f5*38;  i32 f6_19 = f6*19;  i32 f7_38 = f7*38;
	i32 f8_19 = f8*19;  i32 f9_38 = f9*38;
	// |f0_2| , |f2_2| , |f4_2| , |f6_2| , |f8_2|  <  1.65 * 2^27
	// |f1_2| , |f3_2| , |f5_2| , |f7_2| , |f9_2|  <  1.65 * 2^26
	// |f5_38|, |f6_19|, |f7_38|, |f8_19|, |f9_38| <  2^31

	i64 t0 = f0  *(i64)f0    + f1_2*(i64)f9_38 + f2_2*(i64)f8_19
	       + f3_2*(i64)f7_38 + f4_2*(i64)f6_19 + f5  *(i64)f5_38;
	i64 t1 = f0_2*(i64)f1    + f2  *(i64)f9_38 + f3_2*(i64)f8_19
	       + f4  *(i64)f7_38 + f5_2*(i64)f6_19;
	i64 t2 = f0_2*(i64)f2    + f1_2*(i64)f1    + f3_2*(i64)f9_38
	       + f4_2*(i64)f8_19 + f5_2*(i64)f7_38 + f6  *(i64)f6_19;
	i64 t3 = f0_2*(i64)f3    + f1_2*(i64)f2    + f4  *(i64)f9_38
	       + f5_2*(i64)f8_19 + f6  *(i64)f7_38;
	i64 t4 = f0_2*(i64)f4    + f1_2*(i64)f3_2  + f2  *(i64)f2
	       + f5_2*(i64)f9_38 + f6_2*(i64)f8_19 + f7  *(i64)f7_38;
	i64 t5 = f0_2*(i64)f5    + f1_2*(i64)f4    + f2_2*(i64)f3
	       + f6  *(i64)f9_38 + f7_2*(i64)f8_19;
	i64 t6 = f0_2*(i64)f6    + f1_2*(i64)f5_2  + f2_2*(i64)f4
	       + f3_2*(i64)f3    + f7_2*(i64)f9_38 + f8  *(i64)f8_19;
	i64 t7 = f0_2*(i64)f7    + f1_2*(i64)f6    + f2_2*(i64)f5
	       + f3_2*(i64)f4    + f8  *(i64)f9_38;
	i64 t8 = f0_2*(i64)f8    + f1_2*(i64)f7_2  + f2_2*(i64)f6
	       + f3_2*(i64)f5_2  + f4  *(i64)f4    + f9  *(i64)f9_38;
	i64 t9 = f0_2*(i64)f9    + f1_2*(i64)f8    + f2_2*(i64)f7
	       + f3_2*(i64)f6    + f4  *(i64)f5_2;
	// t0 < 0.67 * 2^61
	// t1 < 0.41 * 2^61
	// t2 < 0.52 * 2^61
	// t3 < 0.32 * 2^61
	// t4 < 0.38 * 2^61
	// t5 < 0.22 * 2^61
	// t6 < 0.23 * 2^61
	// t7 < 0.13 * 2^61
	// t8 < 0.09 * 2^61
	// t9 < 0.03 * 2^61

	FE_CARRY;
}

//  Parity check.  Returns 0 if even, 1 if odd
static int fe_isodd(const fe f)
{
	u8 s[32];
	fe_tobytes(s, f);
	u8 isodd = s[0] & 1;
	WIPE_BUFFER(s);
	return isodd;
}

// Returns 1 if equal, 0 if not equal
static int fe_isequal(const fe f, const fe g)
{
	u8 fs[32];
	u8 gs[32];
	fe_tobytes(fs, f);
	fe_tobytes(gs, g);
	int isdifferent = crypto_verify32(fs, gs);
	WIPE_BUFFER(fs);
	WIPE_BUFFER(gs);
	return 1 + isdifferent;
}

// Inverse square root.
// Returns true if x is a square, false otherwise.
// After the call:
//   isr = sqrt(1/x)        if x is a non-zero square.
//   isr = sqrt(sqrt(-1)/x) if x is not a square.
//   isr = 0                if x is zero.
// We do not guarantee the sign of the square root.
//
// Notes:
// Let quartic = x^((p-1)/4)
//
// x^((p-1)/2) = chi(x)
// quartic^2   = chi(x)
// quartic     = sqrt(chi(x))
// quartic     = 1 or -1 or sqrt(-1) or -sqrt(-1)
//
// Note that x is a square if quartic is 1 or -1
// There are 4 cases to consider:
//
// if   quartic         = 1  (x is a square)
// then x^((p-1)/4)     = 1
//      x^((p-5)/4) * x = 1
//      x^((p-5)/4)     = 1/x
//      x^((p-5)/8)     = sqrt(1/x) or -sqrt(1/x)
//
// if   quartic                = -1  (x is a square)
// then x^((p-1)/4)            = -1
//      x^((p-5)/4) * x        = -1
//      x^((p-5)/4)            = -1/x
//      x^((p-5)/8)            = sqrt(-1)   / sqrt(x)
//      x^((p-5)/8) * sqrt(-1) = sqrt(-1)^2 / sqrt(x)
//      x^((p-5)/8) * sqrt(-1) = -1/sqrt(x)
//      x^((p-5)/8) * sqrt(-1) = -sqrt(1/x) or sqrt(1/x)
//
// if   quartic         = sqrt(-1)  (x is not a square)
// then x^((p-1)/4)     = sqrt(-1)
//      x^((p-5)/4) * x = sqrt(-1)
//      x^((p-5)/4)     = sqrt(-1)/x
//      x^((p-5)/8)     = sqrt(sqrt(-1)/x) or -sqrt(sqrt(-1)/x)
//
// Note that the product of two non-squares is always a square:
//   For any non-squares a and b, chi(a) = -1 and chi(b) = -1.
//   Since chi(x) = x^((p-1)/2), chi(a)*chi(b) = chi(a*b) = 1.
//   Therefore a*b is a square.
//
//   Since sqrt(-1) and x are both non-squares, their product is a
//   square, and we can compute their square root.
//
// if   quartic                = -sqrt(-1)  (x is not a square)
// then x^((p-1)/4)            = -sqrt(-1)
//      x^((p-5)/4) * x        = -sqrt(-1)
//      x^((p-5)/4)            = -sqrt(-1)/x
//      x^((p-5)/8)            = sqrt(-sqrt(-1)/x)
//      x^((p-5)/8)            = sqrt( sqrt(-1)/x) * sqrt(-1)
//      x^((p-5)/8) * sqrt(-1) = sqrt( sqrt(-1)/x) * sqrt(-1)^2
//      x^((p-5)/8) * sqrt(-1) = sqrt( sqrt(-1)/x) * -1
//      x^((p-5)/8) * sqrt(-1) = -sqrt(sqrt(-1)/x) or sqrt(sqrt(-1)/x)
static int invsqrt(fe isr, const fe x)
{
	fe t0, t1, t2;

	// t0 = x^((p-5)/8)
	// Can be achieved with a simple double & add ladder,
	// but it would be slower.
	fe_sq(t0, x);
	fe_sq(t1,t0);                     fe_sq(t1, t1);    fe_mul(t1, x, t1);
	fe_mul(t0, t0, t1);
	fe_sq(t0, t0);                                      fe_mul(t0, t1, t0);
	fe_sq(t1, t0);  FOR (i, 1,   5) { fe_sq(t1, t1); }  fe_mul(t0, t1, t0);
	fe_sq(t1, t0);  FOR (i, 1,  10) { fe_sq(t1, t1); }  fe_mul(t1, t1, t0);
	fe_sq(t2, t1);  FOR (i, 1,  20) { fe_sq(t2, t2); }  fe_mul(t1, t2, t1);
	fe_sq(t1, t1);  FOR (i, 1,  10) { fe_sq(t1, t1); }  fe_mul(t0, t1, t0);
	fe_sq(t1, t0);  FOR (i, 1,  50) { fe_sq(t1, t1); }  fe_mul(t1, t1, t0);
	fe_sq(t2, t1);  FOR (i, 1, 100) { fe_sq(t2, t2); }  fe_mul(t1, t2, t1);
	fe_sq(t1, t1);  FOR (i, 1,  50) { fe_sq(t1, t1); }  fe_mul(t0, t1, t0);
	fe_sq(t0, t0);  FOR (i, 1,   2) { fe_sq(t0, t0); }  fe_mul(t0, t0, x);

	// quartic = x^((p-1)/4)
	i32 *quartic = t1;
	fe_sq (quartic, t0);
	fe_mul(quartic, quartic, x);

	i32 *check = t2;
	fe_0  (check);          int z0 = fe_isequal(x      , check);
	fe_1  (check);          int p1 = fe_isequal(quartic, check);
	fe_neg(check, check );  int m1 = fe_isequal(quartic, check);
	fe_neg(check, sqrtm1);  int ms = fe_isequal(quartic, check);

	// if quartic == -1 or sqrt(-1)
	// then  isr = x^((p-1)/4) * sqrt(-1)
	// else  isr = x^((p-1)/4)
	fe_mul(isr, t0, sqrtm1);
	fe_ccopy(isr, t0, 1 - (m1 | ms));

	WIPE_BUFFER(t0);
	WIPE_BUFFER(t1);
	WIPE_BUFFER(t2);
	return p1 | m1 | z0;
}

// Inverse in terms of inverse square root.
// Requires two additional squarings to get rid of the sign.
//
//   1/x = x * (+invsqrt(x^2))^2
//       = x * (-invsqrt(x^2))^2
//
// A fully optimised exponentiation by p-1 would save 6 field
// multiplications, but it would require more code.
static void fe_invert(fe out, const fe x)
{
	fe tmp;
	fe_sq(tmp, x);
	invsqrt(tmp, tmp);
	fe_sq(tmp, tmp);
	fe_mul(out, tmp, x);
	WIPE_BUFFER(tmp);
}

// trim a scalar for scalar multiplication
void crypto_eddsa_trim_scalar(u8 out[32], const u8 in[32])
{
	COPY(out, in, 32);
	out[ 0] &= 248;
	out[31] &= 127;
	out[31] |= 64;
}

// get bit from scalar at position i
static int scalar_bit(const u8 s[32], int i)
{
	if (i < 0) { return 0; } // handle -1 for sliding windows
	return (s[i>>3] >> (i&7)) & 1;
}

///////////////
/// X-25519 /// Taken from SUPERCOP's ref10 implementation.
///////////////
static void scalarmult(u8 q[32], const u8 scalar[32], const u8 p[32],
                       int nb_bits)
{
	// computes the scalar product
	fe x1;
	fe_frombytes(x1, p);

	// computes the actual scalar product (the result is in x2 and z2)
	fe x2, z2, x3, z3, t0, t1;
	// Montgomery ladder
	// In projective coordinates, to avoid divisions: x = X / Z
	// We don't care about the y coordinate, it's only 1 bit of information
	fe_1(x2);        fe_0(z2); // "zero" point
	fe_copy(x3, x1); fe_1(z3); // "one"  point
	int swap = 0;
	for (int pos = nb_bits-1; pos >= 0; --pos) {
		// constant time conditional swap before ladder step
		int b = scalar_bit(scalar, pos);
		swap ^= b; // xor trick avoids swapping at the end of the loop
		fe_cswap(x2, x3, swap);
		fe_cswap(z2, z3, swap);
		swap = b;  // anticipates one last swap after the loop

		// Montgomery ladder step: replaces (P2, P3) by (P2*2, P2+P3)
		// with differential addition
		fe_sub(t0, x3, z3);
		fe_sub(t1, x2, z2);
		fe_add(x2, x2, z2);
		fe_add(z2, x3, z3);
		fe_mul(z3, t0, x2);
		fe_mul(z2, z2, t1);
		fe_sq (t0, t1    );
		fe_sq (t1, x2    );
		fe_add(x3, z3, z2);
		fe_sub(z2, z3, z2);
		fe_mul(x2, t1, t0);
		fe_sub(t1, t1, t0);
		fe_sq (z2, z2    );
		fe_mul_small(z3, t1, 121666);
		fe_sq (x3, x3    );
		fe_add(t0, t0, z3);
		fe_mul(z3, x1, z2);
		fe_mul(z2, t1, t0);
	}
	// last swap is necessary to compensate for the xor trick
	// Note: after this swap, P3 == P2 + P1.
	fe_cswap(x2, x3, swap);
	fe_cswap(z2, z3, swap);

	// normalises the coordinates: x == X / Z
	fe_invert(z2, z2);
	fe_mul(x2, x2, z2);
	fe_tobytes(q, x2);

	WIPE_BUFFER(x1);
	WIPE_BUFFER(x2);  WIPE_BUFFER(z2);  WIPE_BUFFER(t0);
	WIPE_BUFFER(x3);  WIPE_BUFFER(z3);  WIPE_BUFFER(t1);
}

void crypto_x25519(u8       raw_shared_secret[32],
                   const u8 your_secret_key  [32],
                   const u8 their_public_key [32])
{
	// restrict the possible scalar values
	u8 e[32];
	crypto_eddsa_trim_scalar(e, your_secret_key);
	scalarmult(raw_shared_secret, e, their_public_key, 255);
	WIPE_BUFFER(e);
}

void crypto_x25519_public_key(u8       public_key[32],
                              const u8 secret_key[32])
{
	static const u8 base_point[32] = {9};
	crypto_x25519(public_key, secret_key, base_point);
}

///////////////////////////
/// Arithmetic modulo L ///
///////////////////////////
static const u32 L[8] = {
	0x5cf5d3ed, 0x5812631a, 0xa2f79cd6, 0x14def9de,
	0x00000000, 0x00000000, 0x00000000, 0x10000000,
};

//  p = a*b + p
static void multiply(u32 p[16], const u32 a[8], const u32 b[8])
{
	FOR (i, 0, 8) {
		u64 carry = 0;
		FOR (j, 0, 8) {
			carry  += p[i+j] + (u64)a[i] * b[j];
			p[i+j]  = (u32)carry;
			carry >>= 32;
		}
		p[i+8] = (u32)carry;
	}
}

static int is_above_l(const u32 x[8])
{
	// We work with L directly, in a 2's complement encoding
	// (-L == ~L + 1)
	u64 carry = 1;
	FOR (i, 0, 8) {
		carry  += (u64)x[i] + (~L[i] & 0xffffffff);
		carry >>= 32;
	}
	return (int)carry; // carry is either 0 or 1
}

// Final reduction modulo L, by conditionally removing L.
// if x < l     , then r = x
// if l <= x 2*l, then r = x-l
// otherwise the result will be wrong
static void remove_l(u32 r[8], const u32 x[8])
{
	u64 carry = (u64)is_above_l(x);
	u32 mask  = ~(u32)carry + 1; // carry == 0 or 1
	FOR (i, 0, 8) {
		carry += (u64)x[i] + (~L[i] & mask);
		r[i]   = (u32)carry;
		carry >>= 32;
	}
}

// Full reduction modulo L (Barrett reduction)
static void mod_l(u8 reduced[32], const u32 x[16])
{
	static const u32 r[9] = {
		0x0a2c131b,0xed9ce5a3,0x086329a7,0x2106215d,
		0xffffffeb,0xffffffff,0xffffffff,0xffffffff,0xf,
	};
	// xr = x * r
	u32 xr[25] = {0};
	FOR (i, 0, 9) {
		u64 carry = 0;
		FOR (j, 0, 16) {
			carry  += xr[i+j] + (u64)r[i] * x[j];
			xr[i+j] = (u32)carry;
			carry >>= 32;
		}
		xr[i+16] = (u32)carry;
	}
	// xr = floor(xr / 2^512) * L
	// Since the result is guaranteed to be below 2*L,
	// it is enough to only compute the first 256 bits.
	// The division is performed by saying xr[i+16]. (16 * 32 = 512)
	ZERO(xr, 8);
	FOR (i, 0, 8) {
		u64 carry = 0;
		FOR (j, 0, 8-i) {
			carry   += xr[i+j] + (u64)xr[i+16] * L[j];
			xr[i+j] = (u32)carry;
			carry >>= 32;
		}
	}
	// xr = x - xr
	u64 carry = 1;
	FOR (i, 0, 8) {
		carry  += (u64)x[i] + (~xr[i] & 0xffffffff);
		xr[i]   = (u32)carry;
		carry >>= 32;
	}
	// Final reduction modulo L (conditional subtraction)
	remove_l(xr, xr);
	store32_le_buf(reduced, xr, 8);

	WIPE_BUFFER(xr);
}

void crypto_eddsa_reduce(u8 reduced[32], const u8 expanded[64])
{
	u32 x[16];
	load32_le_buf(x, expanded, 16);
	mod_l(reduced, x);
	WIPE_BUFFER(x);
}

// r = (a * b) + c
void crypto_eddsa_mul_add(u8 r[32],
                          const u8 a[32], const u8 b[32], const u8 c[32])
{
	u32 A[8];  load32_le_buf(A, a, 8);
	u32 B[8];  load32_le_buf(B, b, 8);
	u32 p[16]; load32_le_buf(p, c, 8);  ZERO(p + 8, 8);
	multiply(p, A, B);
	mod_l(r, p);
	WIPE_BUFFER(p);
	WIPE_BUFFER(A);
	WIPE_BUFFER(B);
}

///////////////
/// Ed25519 ///
///////////////

// Point (group element, ge) in a twisted Edwards curve,
// in extended projective coordinates.
// ge        : x  = X/Z, y  = Y/Z, T  = XY/Z
// ge_cached : Yp = X+Y, Ym = X-Y, T2 = T*D2
// ge_precomp: Z  = 1
typedef struct { fe X;  fe Y;  fe Z; fe T;  } ge;
typedef struct { fe Yp; fe Ym; fe Z; fe T2; } ge_cached;
typedef struct { fe Yp; fe Ym;       fe T2; } ge_precomp;

static void ge_zero(ge *p)
{
	fe_0(p->X);
	fe_1(p->Y);
	fe_1(p->Z);
	fe_0(p->T);
}

static void ge_tobytes(u8 s[32], const ge *h)
{
	fe recip, x, y;
	fe_invert(recip, h->Z);
	fe_mul(x, h->X, recip);
	fe_mul(y, h->Y, recip);
	fe_tobytes(s, y);
	s[31] ^= fe_isodd(x) << 7;

	WIPE_BUFFER(recip);
	WIPE_BUFFER(x);
	WIPE_BUFFER(y);
}

// h = -s, where s is a point encoded in 32 bytes
//
// Variable time!  Inputs must not be secret!
// => Use only to *check* signatures.
//
// From the specifications:
//   The encoding of s contains y and the sign of x
//   x = sqrt((y^2 - 1) / (d*y^2 + 1))
// In extended coordinates:
//   X = x, Y = y, Z = 1, T = x*y
//
//    Note that num * den is a square iff num / den is a square
//    If num * den is not a square, the point was not on the curve.
// From the above:
//   Let num =   y^2 - 1
//   Let den = d*y^2 + 1
//   x = sqrt((y^2 - 1) / (d*y^2 + 1))
//   x = sqrt(num / den)
//   x = sqrt(num^2 / (num * den))
//   x = num * sqrt(1 / (num * den))
//
// Therefore, we can just compute:
//   num =   y^2 - 1
//   den = d*y^2 + 1
//   isr = invsqrt(num * den)  // abort if not square
//   x   = num * isr
// Finally, negate x if its sign is not as specified.
static int ge_frombytes_neg_vartime(ge *h, const u8 s[32])
{
	fe_frombytes(h->Y, s);
	fe_1(h->Z);
	fe_sq (h->T, h->Y);        // t =   y^2
	fe_mul(h->X, h->T, d   );  // x = d*y^2
	fe_sub(h->T, h->T, h->Z);  // t =   y^2 - 1
	fe_add(h->X, h->X, h->Z);  // x = d*y^2 + 1
	fe_mul(h->X, h->T, h->X);  // x = (y^2 - 1) * (d*y^2 + 1)
	int is_square = invsqrt(h->X, h->X);
	if (!is_square) {
		return -1;             // Not on the curve, abort
	}
	fe_mul(h->X, h->T, h->X);  // x = sqrt((y^2 - 1) / (d*y^2 + 1))
	if (fe_isodd(h->X) == (s[31] >> 7)) {
		fe_neg(h->X, h->X);
	}
	fe_mul(h->T, h->X, h->Y);
	return 0;
}

static void ge_cache(ge_cached *c, const ge *p)
{
	fe_add (c->Yp, p->Y, p->X);
	fe_sub (c->Ym, p->Y, p->X);
	fe_copy(c->Z , p->Z      );
	fe_mul (c->T2, p->T, D2  );
}

// Internal buffers are not wiped! Inputs must not be secret!
// => Use only to *check* signatures.
static void ge_add(ge *s, const ge *p, const ge_cached *q)
{
	fe a, b;
	fe_add(a   , p->Y, p->X );
	fe_sub(b   , p->Y, p->X );
	fe_mul(a   , a   , q->Yp);
	fe_mul(b   , b   , q->Ym);
	fe_add(s->Y, a   , b    );
	fe_sub(s->X, a   , b    );

	fe_add(s->Z, p->Z, p->Z );
	fe_mul(s->Z, s->Z, q->Z );
	fe_mul(s->T, p->T, q->T2);
	fe_add(a   , s->Z, s->T );
	fe_sub(b   , s->Z, s->T );

	fe_mul(s->T, s->X, s->Y);
	fe_mul(s->X, s->X, b   );
	fe_mul(s->Y, s->Y, a   );
	fe_mul(s->Z, a   , b   );
}

// Internal buffers are not wiped! Inputs must not be secret!
// => Use only to *check* signatures.
static void ge_sub(ge *s, const ge *p, const ge_cached *q)
{
	ge_cached neg;
	fe_copy(neg.Ym, q->Yp);
	fe_copy(neg.Yp, q->Ym);
	fe_copy(neg.Z , q->Z );
	fe_neg (neg.T2, q->T2);
	ge_add(s, p, &neg);
}

static void ge_madd(ge *s, const ge *p, const ge_precomp *q, fe a, fe b)
{
	fe_add(a   , p->Y, p->X );
	fe_sub(b   , p->Y, p->X );
	fe_mul(a   , a   , q->Yp);
	fe_mul(b   , b   , q->Ym);
	fe_add(s->Y, a   , b    );
	fe_sub(s->X, a   , b    );

	fe_add(s->Z, p->Z, p->Z );
	fe_mul(s->T, p->T, q->T2);
	fe_add(a   , s->Z, s->T );
	fe_sub(b   , s->Z, s->T );

	fe_mul(s->T, s->X, s->Y);
	fe_mul(s->X, s->X, b   );
	fe_mul(s->Y, s->Y, a   );
	fe_mul(s->Z, a   , b   );
}

// Internal buffers are not wiped! Inputs must not be secret!
// => Use only to *check* signatures.
static void ge_msub(ge *s, const ge *p, const ge_precomp *q, fe a, fe b)
{
	ge_precomp neg;
	fe_copy(neg.Ym, q->Yp);
	fe_copy(neg.Yp, q->Ym);
	fe_neg (neg.T2, q->T2);
	ge_madd(s, p, &neg, a, b);
}

static void ge_double(ge *s, const ge *p, ge *q)
{
	fe_sq (q->X, p->X);
	fe_sq (q->Y, p->Y);
	fe_sq (q->Z, p->Z);          // qZ = pZ^2
	fe_mul_small(q->Z, q->Z, 2); // qZ = pZ^2 * 2
	fe_add(q->T, p->X, p->Y);
	fe_sq (s->T, q->T);
	fe_add(q->T, q->Y, q->X);
	fe_sub(q->Y, q->Y, q->X);
	fe_sub(q->X, s->T, q->T);
	fe_sub(q->Z, q->Z, q->Y);

	fe_mul(s->X, q->X , q->Z);
	fe_mul(s->Y, q->T , q->Y);
	fe_mul(s->Z, q->Y , q->Z);
	fe_mul(s->T, q->X , q->T);
}

// 5-bit signed window in cached format (Niels coordinates, Z=1)
static const ge_precomp b_window[8] = {
	{{25967493,-14356035,29566456,3660896,-12694345,
	  4014787,27544626,-11754271,-6079156,2047605,},
	 {-12545711,934262,-2722910,3049990,-727428,
	  9406986,12720692,5043384,19500929,-15469378,},
	 {-8738181,4489570,9688441,-14785194,10184609,
	  -12363380,29287919,11864899,-24514362,-4438546,},},
	{{15636291,-9688557,24204773,-7912398,616977,
	  -16685262,27787600,-14772189,28944400,-1550024,},
	 {16568933,4717097,-11556148,-1102322,15682896,
	  -11807043,16354577,-11775962,7689662,11199574,},
	 {30464156,-5976125,-11779434,-15670865,23220365,
	  15915852,7512774,10017326,-17749093,-9920357,},},
	{{10861363,11473154,27284546,1981175,-30064349,
	  12577861,32867885,14515107,-15438304,10819380,},
	 {4708026,6336745,20377586,9066809,-11272109,
	  6594696,-25653668,12483688,-12668491,5581306,},
	 {19563160,16186464,-29386857,4097519,10237984,
	  -4348115,28542350,13850243,-23678021,-15815942,},},
	{{5153746,9909285,1723747,-2777874,30523605,
	  5516873,19480852,5230134,-23952439,-15175766,},
	 {-30269007,-3463509,7665486,10083793,28475525,
	  1649722,20654025,16520125,30598449,7715701,},
	 {28881845,14381568,9657904,3680757,-20181635,
	  7843316,-31400660,1370708,29794553,-1409300,},},
	{{-22518993,-6692182,14201702,-8745502,-23510406,
	  8844726,18474211,-1361450,-13062696,13821877,},
	 {-6455177,-7839871,3374702,-4740862,-27098617,
	  -10571707,31655028,-7212327,18853322,-14220951,},
	 {4566830,-12963868,-28974889,-12240689,-7602672,
	  -2830569,-8514358,-10431137,2207753,-3209784,},},
	{{-25154831,-4185821,29681144,7868801,-6854661,
	  -9423865,-12437364,-663000,-31111463,-16132436,},
	 {25576264,-2703214,7349804,-11814844,16472782,
	  9300885,3844789,15725684,171356,6466918,},
	 {23103977,13316479,9739013,-16149481,817875,
	  -15038942,8965339,-14088058,-30714912,16193877,},},
	{{-33521811,3180713,-2394130,14003687,-16903474,
	  -16270840,17238398,4729455,-18074513,9256800,},
	 {-25182317,-4174131,32336398,5036987,-21236817,
	  11360617,22616405,9761698,-19827198,630305,},
	 {-13720693,2639453,-24237460,-7406481,9494427,
	  -5774029,-6554551,-15960994,-2449256,-14291300,},},
	{{-3151181,-5046075,9282714,6866145,-31907062,
	  -863023,-18940575,15033784,25105118,-7894876,},
	 {-24326370,15950226,-31801215,-14592823,-11662737,
	  -5090925,1573892,-2625887,2198790,-15804619,},
	 {-3099351,10324967,-2241613,7453183,-5446979,
	  -2735503,-13812022,-16236442,-32461234,-12290683,},},
};

// Incremental sliding windows (left to right)
// Based on Roberto Maria Avanzi[2005]
typedef struct {
	i16 next_index; // position of the next signed digit
	i8  next_digit; // next signed digit (odd number below 2^window_width)
	u8  next_check; // point at which we must check for a new window
} slide_ctx;

static void slide_init(slide_ctx *ctx, const u8 scalar[32])
{
	// scalar is guaranteed to be below L, either because we checked (s),
	// or because we reduced it modulo L (h_ram). L is under 2^253, so
	// so bits 253 to 255 are guaranteed to be zero. No need to test them.
	//
	// Note however that L is very close to 2^252, so bit 252 is almost
	// always zero.  If we were to start at bit 251, the tests wouldn't
	// catch the off-by-one error (constructing one that does would be
	// prohibitively expensive).
	//
	// We should still check bit 252, though.
	int i = 252;
	while (i > 0 && scalar_bit(scalar, i) == 0) {
		i--;
	}
	ctx->next_check = (u8)(i + 1);
	ctx->next_index = -1;
	ctx->next_digit = -1;
}

static int slide_step(slide_ctx *ctx, int width, int i, const u8 scalar[32])
{
	if (i == ctx->next_check) {
		if (scalar_bit(scalar, i) == scalar_bit(scalar, i - 1)) {
			ctx->next_check--;
		} else {
			// compute digit of next window
			int w = MIN(width, i + 1);
			int v = -(scalar_bit(scalar, i) << (w-1));
			FOR_T (int, j, 0, w-1) {
				v += scalar_bit(scalar, i-(w-1)+j) << j;
			}
			v += scalar_bit(scalar, i-w);
			int lsb = v & (~v + 1); // smallest bit of v
			int s   =               // log2(lsb)
				(((lsb & 0xAA) != 0) << 0) |
				(((lsb & 0xCC) != 0) << 1) |
				(((lsb & 0xF0) != 0) << 2);
			ctx->next_index  = (i16)(i-(w-1)+s);
			ctx->next_digit  = (i8) (v >> s   );
			ctx->next_check -= (u8) w;
		}
	}
	return i == ctx->next_index ? ctx->next_digit: 0;
}

#define P_W_WIDTH 3 // Affects the size of the stack
#define B_W_WIDTH 5 // Affects the size of the binary
#define P_W_SIZE  (1<<(P_W_WIDTH-2))

int crypto_eddsa_check_equation(const u8 signature[64], const u8 public_key[32],
                                const u8 h[32])
{
	ge minus_A; // -public_key
	ge minus_R; // -first_half_of_signature
	const u8 *s = signature + 32;

	// Check that A and R are on the curve
	// Check that 0 <= S < L (prevents malleability)
	// *Allow* non-cannonical encoding for A and R
	{
		u32 s32[8];
		load32_le_buf(s32, s, 8);
		if (ge_frombytes_neg_vartime(&minus_A, public_key) ||
		    ge_frombytes_neg_vartime(&minus_R, signature)  ||
		    is_above_l(s32)) {
			return -1;
		}
	}

	// look-up table for minus_A
	ge_cached lutA[P_W_SIZE];
	{
		ge minus_A2, tmp;
		ge_double(&minus_A2, &minus_A, &tmp);
		ge_cache(&lutA[0], &minus_A);
		FOR (i, 1, P_W_SIZE) {
			ge_add(&tmp, &minus_A2, &lutA[i-1]);
			ge_cache(&lutA[i], &tmp);
		}
	}

	// sum = [s]B - [h]A
	// Merged double and add ladder, fused with sliding
	slide_ctx h_slide;  slide_init(&h_slide, h);
	slide_ctx s_slide;  slide_init(&s_slide, s);
	int i = MAX(h_slide.next_check, s_slide.next_check);
	ge *sum = &minus_A; // reuse minus_A for the sum
	ge_zero(sum);
	while (i >= 0) {
		ge tmp;
		ge_double(sum, sum, &tmp);
		int h_digit = slide_step(&h_slide, P_W_WIDTH, i, h);
		int s_digit = slide_step(&s_slide, B_W_WIDTH, i, s);
		if (h_digit > 0) { ge_add(sum, sum, &lutA[ h_digit / 2]); }
		if (h_digit < 0) { ge_sub(sum, sum, &lutA[-h_digit / 2]); }
		fe t1, t2;
		if (s_digit > 0) { ge_madd(sum, sum, b_window +  s_digit/2, t1, t2); }
		if (s_digit < 0) { ge_msub(sum, sum, b_window + -s_digit/2, t1, t2); }
		i--;
	}

	// Compare [8](sum-R) and the zero point
	// The multiplication by 8 eliminates any low-order component
	// and ensures consistency with batched verification.
	ge_cached cached;
	u8 check[32];
	static const u8 zero_point[32] = {1}; // Point of order 1
	ge_cache(&cached, &minus_R);
	ge_add(sum, sum, &cached);
	ge_double(sum, sum, &minus_R); // reuse minus_R as temporary
	ge_double(sum, sum, &minus_R); // reuse minus_R as temporary
	ge_double(sum, sum, &minus_R); // reuse minus_R as temporary
	ge_tobytes(check, sum);
	return crypto_verify32(check, zero_point);
}

// 5-bit signed comb in cached format (Niels coordinates, Z=1)
static const ge_precomp b_comb_low[8] = {
	{{-6816601,-2324159,-22559413,124364,18015490,
	  8373481,19993724,1979872,-18549925,9085059,},
	 {10306321,403248,14839893,9633706,8463310,
	  -8354981,-14305673,14668847,26301366,2818560,},
	 {-22701500,-3210264,-13831292,-2927732,-16326337,
	  -14016360,12940910,177905,12165515,-2397893,},},
	{{-12282262,-7022066,9920413,-3064358,-32147467,
	  2927790,22392436,-14852487,2719975,16402117,},
	 {-7236961,-4729776,2685954,-6525055,-24242706,
	  -15940211,-6238521,14082855,10047669,12228189,},
	 {-30495588,-12893761,-11161261,3539405,-11502464,
	  16491580,-27286798,-15030530,-7272871,-15934455,},},
	{{17650926,582297,-860412,-187745,-12072900,
	  -10683391,-20352381,15557840,-31072141,-5019061,},
	 {-6283632,-2259834,-4674247,-4598977,-4089240,
	  12435688,-31278303,1060251,6256175,10480726,},
	 {-13871026,2026300,-21928428,-2741605,-2406664,
	  -8034988,7355518,15733500,-23379862,7489131,},},
	{{6883359,695140,23196907,9644202,-33430614,
	  11354760,-20134606,6388313,-8263585,-8491918,},
	 {-7716174,-13605463,-13646110,14757414,-19430591,
	  -14967316,10359532,-11059670,-21935259,12082603,},
	 {-11253345,-15943946,10046784,5414629,24840771,
	  8086951,-6694742,9868723,15842692,-16224787,},},
	{{9639399,11810955,-24007778,-9320054,3912937,
	  -9856959,996125,-8727907,-8919186,-14097242,},
	 {7248867,14468564,25228636,-8795035,14346339,
	  8224790,6388427,-7181107,6468218,-8720783,},
	 {15513115,15439095,7342322,-10157390,18005294,
	  -7265713,2186239,4884640,10826567,7135781,},},
	{{-14204238,5297536,-5862318,-6004934,28095835,
	  4236101,-14203318,1958636,-16816875,3837147,},
	 {-5511166,-13176782,-29588215,12339465,15325758,
	  -15945770,-8813185,11075932,-19608050,-3776283,},
	 {11728032,9603156,-4637821,-5304487,-7827751,
	  2724948,31236191,-16760175,-7268616,14799772,},},
	{{-28842672,4840636,-12047946,-9101456,-1445464,
	  381905,-30977094,-16523389,1290540,12798615,},
	 {27246947,-10320914,14792098,-14518944,5302070,
	  -8746152,-3403974,-4149637,-27061213,10749585,},
	 {25572375,-6270368,-15353037,16037944,1146292,
	  32198,23487090,9585613,24714571,-1418265,},},
	{{19844825,282124,-17583147,11004019,-32004269,
	  -2716035,6105106,-1711007,-21010044,14338445,},
	 {8027505,8191102,-18504907,-12335737,25173494,
	  -5923905,15446145,7483684,-30440441,10009108,},
	 {-14134701,-4174411,10246585,-14677495,33553567,
	  -14012935,23366126,15080531,-7969992,7663473,},},
};

static const ge_precomp b_comb_high[8] = {
	{{33055887,-4431773,-521787,6654165,951411,
	  -6266464,-5158124,6995613,-5397442,-6985227,},
	 {4014062,6967095,-11977872,3960002,8001989,
	  5130302,-2154812,-1899602,-31954493,-16173976,},
	 {16271757,-9212948,23792794,731486,-25808309,
	  -3546396,6964344,-4767590,10976593,10050757,},},
	{{2533007,-4288439,-24467768,-12387405,-13450051,
	  14542280,12876301,13893535,15067764,8594792,},
	 {20073501,-11623621,3165391,-13119866,13188608,
	  -11540496,-10751437,-13482671,29588810,2197295,},
	 {-1084082,11831693,6031797,14062724,14748428,
	  -8159962,-20721760,11742548,31368706,13161200,},},
	{{2050412,-6457589,15321215,5273360,25484180,
	  124590,-18187548,-7097255,-6691621,-14604792,},
	 {9938196,2162889,-6158074,-1711248,4278932,
	  -2598531,-22865792,-7168500,-24323168,11746309,},
	 {-22691768,-14268164,5965485,9383325,20443693,
	  5854192,28250679,-1381811,-10837134,13717818,},},
	{{-8495530,16382250,9548884,-4971523,-4491811,
	  -3902147,6182256,-12832479,26628081,10395408,},
	 {27329048,-15853735,7715764,8717446,-9215518,
	  -14633480,28982250,-5668414,4227628,242148,},
	 {-13279943,-7986904,-7100016,8764468,-27276630,
	  3096719,29678419,-9141299,3906709,11265498,},},
	{{11918285,15686328,-17757323,-11217300,-27548967,
	  4853165,-27168827,6807359,6871949,-1075745,},
	 {-29002610,13984323,-27111812,-2713442,28107359,
	  -13266203,6155126,15104658,3538727,-7513788,},
	 {14103158,11233913,-33165269,9279850,31014152,
	  4335090,-1827936,4590951,13960841,12787712,},},
	{{1469134,-16738009,33411928,13942824,8092558,
	  -8778224,-11165065,1437842,22521552,-2792954,},
	 {31352705,-4807352,-25327300,3962447,12541566,
	  -9399651,-27425693,7964818,-23829869,5541287,},
	 {-25732021,-6864887,23848984,3039395,-9147354,
	  6022816,-27421653,10590137,25309915,-1584678,},},
	{{-22951376,5048948,31139401,-190316,-19542447,
	  -626310,-17486305,-16511925,-18851313,-12985140,},
	 {-9684890,14681754,30487568,7717771,-10829709,
	  9630497,30290549,-10531496,-27798994,-13812825,},
	 {5827835,16097107,-24501327,12094619,7413972,
	  11447087,28057551,-1793987,-14056981,4359312,},},
	{{26323183,2342588,-21887793,-1623758,-6062284,
	  2107090,-28724907,9036464,-19618351,-13055189,},
	 {-29697200,14829398,-4596333,14220089,-30022969,
	  2955645,12094100,-13693652,-5941445,7047569,},
	 {-3201977,14413268,-12058324,-16417589,-9035655,
	  -7224648,9258160,1399236,30397584,-5684634,},},
};

static void lookup_add(ge *p, ge_precomp *tmp_c, fe tmp_a, fe tmp_b,
                       const ge_precomp comb[8], const u8 scalar[32], int i)
{
	u8 teeth = (u8)((scalar_bit(scalar, i)          ) +
	                (scalar_bit(scalar, i + 32) << 1) +
	                (scalar_bit(scalar, i + 64) << 2) +
	                (scalar_bit(scalar, i + 96) << 3));
	u8 high  = teeth >> 3;
	u8 index = (teeth ^ (high - 1)) & 7;
	FOR (j, 0, 8) {
		i32 select = 1 & (((j ^ index) - 1) >> 8);
		fe_ccopy(tmp_c->Yp, comb[j].Yp, select);
		fe_ccopy(tmp_c->Ym, comb[j].Ym, select);
		fe_ccopy(tmp_c->T2, comb[j].T2, select);
	}
	fe_neg(tmp_a, tmp_c->T2);
	fe_cswap(tmp_c->T2, tmp_a    , high ^ 1);
	fe_cswap(tmp_c->Yp, tmp_c->Ym, high ^ 1);
	ge_madd(p, p, tmp_c, tmp_a, tmp_b);
}

// p = [scalar]B, where B is the base point
static void ge_scalarmult_base(ge *p, const u8 scalar[32])
{
	// twin 4-bits signed combs, from Mike Hamburg's
	// Fast and compact elliptic-curve cryptography (2012)
	// 1 / 2 modulo L
	static const u8 half_mod_L[32] = {
		247,233,122,46,141,49,9,44,107,206,123,81,239,124,111,10,
		0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,8,
	};
	// (2^256 - 1) / 2 modulo L
	static const u8 half_ones[32] = {
		142,74,204,70,186,24,118,107,184,231,190,57,250,173,119,99,
		255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,7,
	};

	// All bits set form: 1 means 1, 0 means -1
	u8 s_scalar[32];
	crypto_eddsa_mul_add(s_scalar, scalar, half_mod_L, half_ones);

	// Double and add ladder
	fe tmp_a, tmp_b;  // temporaries for addition
	ge_precomp tmp_c; // temporary for comb lookup
	ge tmp_d;         // temporary for doubling
	fe_1(tmp_c.Yp);
	fe_1(tmp_c.Ym);
	fe_0(tmp_c.T2);

	// Save a double on the first iteration
	ge_zero(p);
	lookup_add(p, &tmp_c, tmp_a, tmp_b, b_comb_low , s_scalar, 31);
	lookup_add(p, &tmp_c, tmp_a, tmp_b, b_comb_high, s_scalar, 31+128);
	// Regular double & add for the rest
	for (int i = 30; i >= 0; i--) {
		ge_double(p, p, &tmp_d);
		lookup_add(p, &tmp_c, tmp_a, tmp_b, b_comb_low , s_scalar, i);
		lookup_add(p, &tmp_c, tmp_a, tmp_b, b_comb_high, s_scalar, i+128);
	}
	// Note: we could save one addition at the end if we assumed the
	// scalar fit in 252 bits.  Which it does in practice if it is
	// selected at random.  However, non-random, non-hashed scalars
	// *can* overflow 252 bits in practice.  Better account for that
	// than leaving that kind of subtle corner case.

	WIPE_BUFFER(tmp_a);  WIPE_CTX(&tmp_d);
	WIPE_BUFFER(tmp_b);  WIPE_CTX(&tmp_c);
	WIPE_BUFFER(s_scalar);
}

void crypto_eddsa_scalarbase(u8 point[32], const u8 scalar[32])
{
	ge P;
	ge_scalarmult_base(&P, scalar);
	ge_tobytes(point, &P);
	WIPE_CTX(&P);
}

void crypto_eddsa_key_pair(u8 secret_key[64], u8 public_key[32], u8 seed[32])
{
	// To allow overlaps, observable writes happen in this order:
	// 1. seed
	// 2. secret_key
	// 3. public_key
	u8 a[64];
	COPY(a, seed, 32);
	crypto_wipe(seed, 32);
	COPY(secret_key, a, 32);
	crypto_blake2b(a, 64, a, 32);
	crypto_eddsa_trim_scalar(a, a);
	crypto_eddsa_scalarbase(secret_key + 32, a);
	COPY(public_key, secret_key + 32, 32);
	WIPE_BUFFER(a);
}

static void hash_reduce(u8 h[32],
                        const u8 *a, size_t a_size,
                        const u8 *b, size_t b_size,
                        const u8 *c, size_t c_size)
{
	u8 hash[64];
	crypto_blake2b_ctx ctx;
	crypto_blake2b_init  (&ctx, 64);
	crypto_blake2b_update(&ctx, a, a_size);
	crypto_blake2b_update(&ctx, b, b_size);
	crypto_blake2b_update(&ctx, c, c_size);
	crypto_blake2b_final (&ctx, hash);
	crypto_eddsa_reduce(h, hash);
}

// Digital signature of a message with from a secret key.
//
// The secret key comprises two parts:
// - The seed that generates the key (secret_key[ 0..31])
// - The public key                  (secret_key[32..63])
//
// The seed and the public key are bundled together to make sure users
// don't use mismatched seeds and public keys, which would instantly
// leak the secret scalar and allow forgeries (allowing this to happen
// has resulted in critical vulnerabilities in the wild).
//
// The seed is hashed to derive the secret scalar and a secret prefix.
// The sole purpose of the prefix is to generate a secret random nonce.
// The properties of that nonce must be as follows:
// - Unique: we need a different one for each message.
// - Secret: third parties must not be able to predict it.
// - Random: any detectable bias would break all security.
//
// There are two ways to achieve these properties.  The obvious one is
// to simply generate a random number.  Here that would be a parameter
// (Monocypher doesn't have an RNG).  It works, but then users may reuse
// the nonce by accident, which _also_ leaks the secret scalar and
// allows forgeries.  This has happened in the wild too.
//
// This is no good, so instead we generate that nonce deterministically
// by reducing modulo L a hash of the secret prefix and the message.
// The secret prefix makes the nonce unpredictable, the message makes it
// unique, and the hash/reduce removes all bias.
//
// The cost of that safety is hashing the message twice.  If that cost
// is unacceptable, there are two alternatives:
//
// - Signing a hash of the message instead of the message itself.  This
//   is fine as long as the hash is collision resistant. It is not
//   compatible with existing "pure" signatures, but at least it's safe.
//
// - Using a random nonce.  Please exercise **EXTREME CAUTION** if you
//   ever do that.  It is absolutely **critical** that the nonce is
//   really an unbiased random number between 0 and L-1, never reused,
//   and wiped immediately.
//
//   To lower the likelihood of complete catastrophe if the RNG is
//   either flawed or misused, you can hash the RNG output together with
//   the secret prefix and the beginning of the message, and use the
//   reduction of that hash instead of the RNG output itself.  It's not
//   foolproof (you'd need to hash the whole message) but it helps.
//
// Signing a message involves the following operations:
//
//   scalar, prefix = HASH(secret_key)
//   r              = HASH(prefix || message) % L
//   R              = [r]B
//   h              = HASH(R || public_key || message) % L
//   S              = ((h * a) + r) % L
//   signature      = R || S
void crypto_eddsa_sign(u8 signature [64], const u8 secret_key[64],
                       const u8 *message, size_t message_size)
{
	u8 a[64];  // secret scalar and prefix
	u8 r[32];  // secret deterministic "random" nonce
	u8 h[32];  // publically verifiable hash of the message (not wiped)
	u8 R[32];  // first half of the signature (allows overlapping inputs)

	crypto_blake2b(a, 64, secret_key, 32);
	crypto_eddsa_trim_scalar(a, a);
	hash_reduce(r, a + 32, 32, message, message_size, 0, 0);
	crypto_eddsa_scalarbase(R, r);
	hash_reduce(h, R, 32, secret_key + 32, 32, message, message_size);
	COPY(signature, R, 32);
	crypto_eddsa_mul_add(signature + 32, h, a, r);

	WIPE_BUFFER(a);
	WIPE_BUFFER(r);
}

// To check the signature R, S of the message M with the public key A,
// there are 3 steps:
//
//   compute h = HASH(R || A || message) % L
//   check that A is on the curve.
//   check that R == [s]B - [h]A
//
// The last two steps are done in crypto_eddsa_check_equation()
int crypto_eddsa_check(const u8  signature[64], const u8 public_key[32],
                       const u8 *message, size_t message_size)
{
	u8 h[32];
	hash_reduce(h, signature, 32, public_key, 32, message, message_size);
	return crypto_eddsa_check_equation(signature, public_key, h);
}

/////////////////////////
/// EdDSA <--> X25519 ///
/////////////////////////
void crypto_eddsa_to_x25519(u8 x25519[32], const u8 eddsa[32])
{
	// (u, v) = ((1+y)/(1-y), sqrt(-486664)*u/x)
	// Only converting y to u, the sign of x is ignored.
	fe t1, t2;
	fe_frombytes(t2, eddsa);
	fe_add(t1, fe_one, t2);
	fe_sub(t2, fe_one, t2);
	fe_invert(t2, t2);
	fe_mul(t1, t1, t2);
	fe_tobytes(x25519, t1);
	WIPE_BUFFER(t1);
	WIPE_BUFFER(t2);
}

void crypto_x25519_to_eddsa(u8 eddsa[32], const u8 x25519[32])
{
	// (x, y) = (sqrt(-486664)*u/v, (u-1)/(u+1))
	// Only converting u to y, x is assumed positive.
	fe t1, t2;
	fe_frombytes(t2, x25519);
	fe_sub(t1, t2, fe_one);
	fe_add(t2, t2, fe_one);
	fe_invert(t2, t2);
	fe_mul(t1, t1, t2);
	fe_tobytes(eddsa, t1);
	WIPE_BUFFER(t1);
	WIPE_BUFFER(t2);
}

/////////////////////////////////////////////
/// Dirty ephemeral public key generation ///
/////////////////////////////////////////////

// Those functions generates a public key, *without* clearing the
// cofactor.  Sending that key over the network leaks 3 bits of the
// private key.  Use only to generate ephemeral keys that will be hidden
// with crypto_curve_to_hidden().
//
// The public key is otherwise compatible with crypto_x25519(), which
// properly clears the cofactor.
//
// Note that the distribution of the resulting public keys is almost
// uniform.  Flipping the sign of the v coordinate (not provided by this
// function), covers the entire key space almost perfectly, where
// "almost" means a 2^-128 bias (undetectable).  This uniformity is
// needed to ensure the proper randomness of the resulting
// representatives (once we apply crypto_curve_to_hidden()).
//
// Recall that Curve25519 has order C = 2^255 + e, with e < 2^128 (not
// to be confused with the prime order of the main subgroup, L, which is
// 8 times less than that).
//
// Generating all points would require us to multiply a point of order C
// (the base point plus any point of order 8) by all scalars from 0 to
// C-1.  Clamping limits us to scalars between 2^254 and 2^255 - 1. But
// by negating the resulting point at random, we also cover scalars from
// -2^255 + 1 to -2^254 (which modulo C is congruent to e+1 to 2^254 + e).
//
// In practice:
// - Scalars from 0         to e + 1     are never generated
// - Scalars from 2^255     to 2^255 + e are never generated
// - Scalars from 2^254 + 1 to 2^254 + e are generated twice
//
// Since e < 2^128, detecting this bias requires observing over 2^100
// representatives from a given source (this will never happen), *and*
// recovering enough of the private key to determine that they do, or do
// not, belong to the biased set (this practically requires solving
// discrete logarithm, which is conjecturally intractable).
//
// In practice, this means the bias is impossible to detect.

// s + (x*L) % 8*L
// Guaranteed to fit in 256 bits iff s fits in 255 bits.
//   L             < 2^253
//   x%8           < 2^3
//   L * (x%8)     < 2^255
//   s             < 2^255
//   s + L * (x%8) < 2^256
static void add_xl(u8 s[32], u8 x)
{
	u64 mod8  = x & 7;
	u64 carry = 0;
	FOR (i , 0, 8) {
		carry = carry + load32_le(s + 4*i) + L[i] * mod8;
		store32_le(s + 4*i, (u32)carry);
		carry >>= 32;
	}
}

// "Small" dirty ephemeral key.
// Use if you need to shrink the size of the binary, and can afford to
// slow down by a factor of two (compared to the fast version)
//
// This version works by decoupling the cofactor from the main factor.
//
// - The trimmed scalar determines the main factor
// - The clamped bits of the scalar determine the cofactor.
//
// Cofactor and main factor are combined into a single scalar, which is
// then multiplied by a point of order 8*L (unlike the base point, which
// has prime order).  That "dirty" base point is the addition of the
// regular base point (9), and a point of order 8.
void crypto_x25519_dirty_small(u8 public_key[32], const u8 secret_key[32])
{
	// Base point of order 8*L
	// Raw scalar multiplication with it does not clear the cofactor,
	// and the resulting public key will reveal 3 bits of the scalar.
	//
	// The low order component of this base point  has been chosen
	// to yield the same results as crypto_x25519_dirty_fast().
	static const u8 dirty_base_point[32] = {
		0xd8, 0x86, 0x1a, 0xa2, 0x78, 0x7a, 0xd9, 0x26,
		0x8b, 0x74, 0x74, 0xb6, 0x82, 0xe3, 0xbe, 0xc3,
		0xce, 0x36, 0x9a, 0x1e, 0x5e, 0x31, 0x47, 0xa2,
		0x6d, 0x37, 0x7c, 0xfd, 0x20, 0xb5, 0xdf, 0x75,
	};
	// separate the main factor & the cofactor of the scalar
	u8 scalar[32];
	crypto_eddsa_trim_scalar(scalar, secret_key);

	// Separate the main factor and the cofactor
	//
	// The scalar is trimmed, so its cofactor is cleared.  The three
	// least significant bits however still have a main factor.  We must
	// remove it for X25519 compatibility.
	//
	//   cofactor = lsb * L            (modulo 8*L)
	//   combined = scalar + cofactor  (modulo 8*L)
	add_xl(scalar, secret_key[0]);
	scalarmult(public_key, scalar, dirty_base_point, 256);
	WIPE_BUFFER(scalar);
}

// Select low order point
// We're computing the [cofactor]lop scalar multiplication, where:
//
//   cofactor = tweak & 7.
//   lop      = (lop_x, lop_y)
//   lop_x    = sqrt((sqrt(d + 1) + 1) / d)
//   lop_y    = -lop_x * sqrtm1
//
// The low order point has order 8. There are 4 such points.  We've
// chosen the one whose both coordinates are positive (below p/2).
// The 8 low order points are as follows:
//
// [0]lop = ( 0       ,  1    )
// [1]lop = ( lop_x   ,  lop_y)
// [2]lop = ( sqrt(-1), -0    )
// [3]lop = ( lop_x   , -lop_y)
// [4]lop = (-0       , -1    )
// [5]lop = (-lop_x   , -lop_y)
// [6]lop = (-sqrt(-1),  0    )
// [7]lop = (-lop_x   ,  lop_y)
//
// The x coordinate is either 0, sqrt(-1), lop_x, or their opposite.
// The y coordinate is either 0,      -1 , lop_y, or their opposite.
// The pattern for both is the same, except for a rotation of 2 (modulo 8)
//
// This helper function captures the pattern, and we can use it thus:
//
//    select_lop(x, lop_x, sqrtm1, cofactor);
//    select_lop(y, lop_y, fe_one, cofactor + 2);
//
// This is faster than an actual scalar multiplication,
// and requires less code than naive constant time look up.
static void select_lop(fe out, const fe x, const fe k, u8 cofactor)
{
	fe tmp;
	fe_0(out);
	fe_ccopy(out, k  , (cofactor >> 1) & 1); // bit 1
	fe_ccopy(out, x  , (cofactor >> 0) & 1); // bit 0
	fe_neg  (tmp, out);
	fe_ccopy(out, tmp, (cofactor >> 2) & 1); // bit 2
	WIPE_BUFFER(tmp);
}

// "Fast" dirty ephemeral key
// We use this one by default.
//
// This version works by performing a regular scalar multiplication,
// then add a low order point.  The scalar multiplication is done in
// Edwards space for more speed (*2 compared to the "small" version).
// The cost is a bigger binary for programs that don't also sign messages.
void crypto_x25519_dirty_fast(u8 public_key[32], const u8 secret_key[32])
{
	// Compute clean scalar multiplication
	u8 scalar[32];
	ge pk;
	crypto_eddsa_trim_scalar(scalar, secret_key);
	ge_scalarmult_base(&pk, scalar);

	// Compute low order point
	fe t1, t2;
	select_lop(t1, lop_x, sqrtm1, secret_key[0]);
	select_lop(t2, lop_y, fe_one, secret_key[0] + 2);
	ge_precomp low_order_point;
	fe_add(low_order_point.Yp, t2, t1);
	fe_sub(low_order_point.Ym, t2, t1);
	fe_mul(low_order_point.T2, t2, t1);
	fe_mul(low_order_point.T2, low_order_point.T2, D2);

	// Add low order point to the public key
	ge_madd(&pk, &pk, &low_order_point, t1, t2);

	// Convert to Montgomery u coordinate (we ignore the sign)
	fe_add(t1, pk.Z, pk.Y);
	fe_sub(t2, pk.Z, pk.Y);
	fe_invert(t2, t2);
	fe_mul(t1, t1, t2);

	fe_tobytes(public_key, t1);

	WIPE_BUFFER(t1);    WIPE_CTX(&pk);
	WIPE_BUFFER(t2);    WIPE_CTX(&low_order_point);
	WIPE_BUFFER(scalar);
}

///////////////////
/// Elligator 2 ///
///////////////////
static const fe A = {486662};

// Elligator direct map
//
// Computes the point corresponding to a representative, encoded in 32
// bytes (little Endian).  Since positive representatives fits in 254
// bits, The two most significant bits are ignored.
//
// From the paper:
// w = -A / (fe(1) + non_square * r^2)
// e = chi(w^3 + A*w^2 + w)
// u = e*w - (fe(1)-e)*(A//2)
// v = -e * sqrt(u^3 + A*u^2 + u)
//
// We ignore v because we don't need it for X25519 (the Montgomery
// ladder only uses u).
//
// Note that e is either 0, 1 or -1
// if e = 0    u = 0  and v = 0
// if e = 1    u = w
// if e = -1   u = -w - A = w * non_square * r^2
//
// Let r1 = non_square * r^2
// Let r2 = 1 + r1
// Note that r2 cannot be zero, -1/non_square is not a square.
// We can (tediously) verify that:
//   w^3 + A*w^2 + w = (A^2*r1 - r2^2) * A / r2^3
// Therefore:
//   chi(w^3 + A*w^2 + w) = chi((A^2*r1 - r2^2) * (A / r2^3))
//   chi(w^3 + A*w^2 + w) = chi((A^2*r1 - r2^2) * (A / r2^3)) * 1
//   chi(w^3 + A*w^2 + w) = chi((A^2*r1 - r2^2) * (A / r2^3)) * chi(r2^6)
//   chi(w^3 + A*w^2 + w) = chi((A^2*r1 - r2^2) * (A / r2^3)  *     r2^6)
//   chi(w^3 + A*w^2 + w) = chi((A^2*r1 - r2^2) *  A * r2^3)
// Corollary:
//   e =  1 if (A^2*r1 - r2^2) *  A * r2^3) is a non-zero square
//   e = -1 if (A^2*r1 - r2^2) *  A * r2^3) is not a square
//   Note that w^3 + A*w^2 + w (and therefore e) can never be zero:
//     w^3 + A*w^2 + w = w * (w^2 + A*w + 1)
//     w^3 + A*w^2 + w = w * (w^2 + A*w + A^2/4 - A^2/4 + 1)
//     w^3 + A*w^2 + w = w * (w + A/2)^2        - A^2/4 + 1)
//     which is zero only if:
//       w = 0                   (impossible)
//       (w + A/2)^2 = A^2/4 - 1 (impossible, because A^2/4-1 is not a square)
//
// Let isr   = invsqrt((A^2*r1 - r2^2) *  A * r2^3)
//     isr   = sqrt(1        / ((A^2*r1 - r2^2) *  A * r2^3)) if e =  1
//     isr   = sqrt(sqrt(-1) / ((A^2*r1 - r2^2) *  A * r2^3)) if e = -1
//
// if e = 1
//   let u1 = -A * (A^2*r1 - r2^2) * A * r2^2 * isr^2
//       u1 = w
//       u1 = u
//
// if e = -1
//   let ufactor = -non_square * sqrt(-1) * r^2
//   let vfactor = sqrt(ufactor)
//   let u2 = -A * (A^2*r1 - r2^2) * A * r2^2 * isr^2 * ufactor
//       u2 = w * -1 * -non_square * r^2
//       u2 = w * non_square * r^2
//       u2 = u
void crypto_elligator_map(u8 curve[32], const u8 hidden[32])
{
	fe r, u, t1, t2, t3;
	fe_frombytes_mask(r, hidden, 2); // r is encoded in 254 bits.
	fe_sq(r, r);
	fe_add(t1, r, r);
	fe_add(u, t1, fe_one);
	fe_sq (t2, u);
	fe_mul(t3, A2, t1);
	fe_sub(t3, t3, t2);
	fe_mul(t3, t3, A);
	fe_mul(t1, t2, u);
	fe_mul(t1, t3, t1);
	int is_square = invsqrt(t1, t1);
	fe_mul(u, r, ufactor);
	fe_ccopy(u, fe_one, is_square);
	fe_sq (t1, t1);
	fe_mul(u, u, A);
	fe_mul(u, u, t3);
	fe_mul(u, u, t2);
	fe_mul(u, u, t1);
	fe_neg(u, u);
	fe_tobytes(curve, u);

	WIPE_BUFFER(t1);  WIPE_BUFFER(r);
	WIPE_BUFFER(t2);  WIPE_BUFFER(u);
	WIPE_BUFFER(t3);
}

// Elligator inverse map
//
// Computes the representative of a point, if possible.  If not, it does
// nothing and returns -1.  Note that the success of the operation
// depends only on the point (more precisely its u coordinate).  The
// tweak parameter is used only upon success
//
// The tweak should be a random byte.  Beyond that, its contents are an
// implementation detail. Currently, the tweak comprises:
// - Bit  1  : sign of the v coordinate (0 if positive, 1 if negative)
// - Bit  2-5: not used
// - Bits 6-7: random padding
//
// From the paper:
// Let sq = -non_square * u * (u+A)
// if sq is not a square, or u = -A, there is no mapping
// Assuming there is a mapping:
//    if v is positive: r = sqrt(-u     / (non_square * (u+A)))
//    if v is negative: r = sqrt(-(u+A) / (non_square * u    ))
//
// We compute isr = invsqrt(-non_square * u * (u+A))
// if it wasn't a square, abort.
// else, isr = sqrt(-1 / (non_square * u * (u+A))
//
// If v is positive, we return isr * u:
//   isr * u = sqrt(-1 / (non_square * u * (u+A)) * u
//   isr * u = sqrt(-u / (non_square * (u+A))
//
// If v is negative, we return isr * (u+A):
//   isr * (u+A) = sqrt(-1     / (non_square * u * (u+A)) * (u+A)
//   isr * (u+A) = sqrt(-(u+A) / (non_square * u)
int crypto_elligator_rev(u8 hidden[32], const u8 public_key[32], u8 tweak)
{
	fe t1, t2, t3;
	fe_frombytes(t1, public_key);    // t1 = u

	fe_add(t2, t1, A);               // t2 = u + A
	fe_mul(t3, t1, t2);
	fe_mul_small(t3, t3, -2);
	int is_square = invsqrt(t3, t3); // t3 = sqrt(-1 / non_square * u * (u+A))
	if (is_square) {
		// The only variable time bit.  This ultimately reveals how many
		// tries it took us to find a representable key.
		// This does not affect security as long as we try keys at random.

		fe_ccopy    (t1, t2, tweak & 1); // multiply by u if v is positive,
		fe_mul      (t3, t1, t3);        // multiply by u+A otherwise
		fe_mul_small(t1, t3, 2);
		fe_neg      (t2, t3);
		fe_ccopy    (t3, t2, fe_isodd(t1));
		fe_tobytes(hidden, t3);

		// Pad with two random bits
		hidden[31] |= tweak & 0xc0;
	}

	WIPE_BUFFER(t1);
	WIPE_BUFFER(t2);
	WIPE_BUFFER(t3);
	return is_square - 1;
}

void crypto_elligator_key_pair(u8 hidden[32], u8 secret_key[32], u8 seed[32])
{
	u8 pk [32]; // public key
	u8 buf[64]; // seed + representative
	COPY(buf + 32, seed, 32);
	do {
		crypto_chacha20_djb(buf, 0, 64, buf+32, zero, 0);
		crypto_x25519_dirty_fast(pk, buf); // or the "small" version
	} while(crypto_elligator_rev(buf+32, pk, buf[32]));
	// Note that the return value of crypto_elligator_rev() is
	// independent from its tweak parameter.
	// Therefore, buf[32] is not actually reused.  Either we loop one
	// more time and buf[32] is used for the new seed, or we succeeded,
	// and buf[32] becomes the tweak parameter.

	crypto_wipe(seed, 32);
	COPY(hidden    , buf + 32, 32);
	COPY(secret_key, buf     , 32);
	WIPE_BUFFER(buf);
	WIPE_BUFFER(pk);
}

///////////////////////
/// Scalar division ///
///////////////////////

// Montgomery reduction.
// Divides x by (2^256), and reduces the result modulo L
//
// Precondition:
//   x < L * 2^256
// Constants:
//   r = 2^256                 (makes division by r trivial)
//   k = (r * (1/r) - 1) // L  (1/r is computed modulo L   )
// Algorithm:
//   s = (x * k) % r
//   t = x + s*L      (t is always a multiple of r)
//   u = (t/r) % L    (u is always below 2*L, conditional subtraction is enough)
static void redc(u32 u[8], u32 x[16])
{
	static const u32 k[8] = {
		0x12547e1b, 0xd2b51da3, 0xfdba84ff, 0xb1a206f2,
		0xffa36bea, 0x14e75438, 0x6fe91836, 0x9db6c6f2,
	};

	// s = x * k (modulo 2^256)
	// This is cheaper than the full multiplication.
	u32 s[8] = {0};
	FOR (i, 0, 8) {
		u64 carry = 0;
		FOR (j, 0, 8-i) {
			carry  += s[i+j] + (u64)x[i] * k[j];
			s[i+j]  = (u32)carry;
			carry >>= 32;
		}
	}
	u32 t[16] = {0};
	multiply(t, s, L);

	// t = t + x
	u64 carry = 0;
	FOR (i, 0, 16) {
		carry  += (u64)t[i] + x[i];
		t[i]    = (u32)carry;
		carry >>= 32;
	}

	// u = (t / 2^256) % L
	// Note that t / 2^256 is always below 2*L,
	// So a constant time conditional subtraction is enough
	remove_l(u, t+8);

	WIPE_BUFFER(s);
	WIPE_BUFFER(t);
}

void crypto_x25519_inverse(u8 blind_salt [32], const u8 private_key[32],
                           const u8 curve_point[32])
{
	static const  u8 Lm2[32] = { // L - 2
		0xeb, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
		0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
	};
	// 1 in Montgomery form
	u32 m_inv [8] = {
		0x8d98951d, 0xd6ec3174, 0x737dcf70, 0xc6ef5bf4,
		0xfffffffe, 0xffffffff, 0xffffffff, 0x0fffffff,
	};

	u8 scalar[32];
	crypto_eddsa_trim_scalar(scalar, private_key);

	// Convert the scalar in Montgomery form
	// m_scl = scalar * 2^256 (modulo L)
	u32 m_scl[8];
	{
		u32 tmp[16];
		ZERO(tmp, 8);
		load32_le_buf(tmp+8, scalar, 8);
		mod_l(scalar, tmp);
		load32_le_buf(m_scl, scalar, 8);
		WIPE_BUFFER(tmp); // Wipe ASAP to save stack space
	}

	// Compute the inverse
	u32 product[16];
	for (int i = 252; i >= 0; i--) {
		ZERO(product, 16);
		multiply(product, m_inv, m_inv);
		redc(m_inv, product);
		if (scalar_bit(Lm2, i)) {
			ZERO(product, 16);
			multiply(product, m_inv, m_scl);
			redc(m_inv, product);
		}
	}
	// Convert the inverse *out* of Montgomery form
	// scalar = m_inv / 2^256 (modulo L)
	COPY(product, m_inv, 8);
	ZERO(product + 8, 8);
	redc(m_inv, product);
	store32_le_buf(scalar, m_inv, 8); // the *inverse* of the scalar

	// Clear the cofactor of scalar:
	//   cleared = scalar * (3*L + 1)      (modulo 8*L)
	//   cleared = scalar + scalar * 3 * L (modulo 8*L)
	// Note that (scalar * 3) is reduced modulo 8, so we only need the
	// first byte.
	add_xl(scalar, scalar[0] * 3);

	// Recall that 8*L < 2^256. However it is also very close to
	// 2^255. If we spanned the ladder over 255 bits, random tests
	// wouldn't catch the off-by-one error.
	scalarmult(blind_salt, scalar, curve_point, 256);

	WIPE_BUFFER(scalar);   WIPE_BUFFER(m_scl);
	WIPE_BUFFER(product);  WIPE_BUFFER(m_inv);
}

////////////////////////////////
/// Authenticated encryption ///
////////////////////////////////
static void lock_auth(u8 mac[16], const u8  auth_key[32],
                      const u8 *ad         , size_t ad_size,
                      const u8 *cipher_text, size_t text_size)
{
	u8 sizes[16]; // Not secret, not wiped
	store64_le(sizes + 0, ad_size);
	store64_le(sizes + 8, text_size);
	crypto_poly1305_ctx poly_ctx;           // auto wiped...
	crypto_poly1305_init  (&poly_ctx, auth_key);
	crypto_poly1305_update(&poly_ctx, ad         , ad_size);
	crypto_poly1305_update(&poly_ctx, zero       , gap(ad_size, 16));
	crypto_poly1305_update(&poly_ctx, cipher_text, text_size);
	crypto_poly1305_update(&poly_ctx, zero       , gap(text_size, 16));
	crypto_poly1305_update(&poly_ctx, sizes      , 16);
	crypto_poly1305_final (&poly_ctx, mac); // ...here
}

void crypto_aead_init_x(crypto_aead_ctx *ctx,
                        u8 const key[32], const u8 nonce[24])
{
	crypto_chacha20_h(ctx->key, key, nonce);
	COPY(ctx->nonce, nonce + 16, 8);
	ctx->counter = 0;
}

void crypto_aead_init_djb(crypto_aead_ctx *ctx,
                          const u8 key[32], const u8 nonce[8])
{
	COPY(ctx->key  , key  , 32);
	COPY(ctx->nonce, nonce,  8);
	ctx->counter = 0;
}

void crypto_aead_init_ietf(crypto_aead_ctx *ctx,
                           const u8 key[32], const u8 nonce[12])
{
	COPY(ctx->key  , key      , 32);
	COPY(ctx->nonce, nonce + 4,  8);
	ctx->counter = (u64)load32_le(nonce) << 32;
}

void crypto_aead_write(crypto_aead_ctx *ctx, u8 *cipher_text, u8 mac[16],
                       const u8 *ad,         size_t ad_size,
                       const u8 *plain_text, size_t text_size)
{
	u8 auth_key[64]; // the last 32 bytes are used for rekeying.
	crypto_chacha20_djb(auth_key, 0, 64, ctx->key, ctx->nonce, ctx->counter);
	crypto_chacha20_djb(cipher_text, plain_text, text_size,
	                    ctx->key, ctx->nonce, ctx->counter + 1);
	lock_auth(mac, auth_key, ad, ad_size, cipher_text, text_size);
	COPY(ctx->key, auth_key + 32, 32);
	WIPE_BUFFER(auth_key);
}

int crypto_aead_read(crypto_aead_ctx *ctx, u8 *plain_text, const u8 mac[16],
                     const u8 *ad,          size_t ad_size,
                     const u8 *cipher_text, size_t text_size)
{
	u8 auth_key[64]; // the last 32 bytes are used for rekeying.
	u8 real_mac[16];
	crypto_chacha20_djb(auth_key, 0, 64, ctx->key, ctx->nonce, ctx->counter);
	lock_auth(real_mac, auth_key, ad, ad_size, cipher_text, text_size);
	int mismatch = crypto_verify16(mac, real_mac);
	if (!mismatch) {
		crypto_chacha20_djb(plain_text, cipher_text, text_size,
		                    ctx->key, ctx->nonce, ctx->counter + 1);
		COPY(ctx->key, auth_key + 32, 32);
	}
	WIPE_BUFFER(auth_key);
	WIPE_BUFFER(real_mac);
	return mismatch;
}

void crypto_aead_lock(u8 *cipher_text, u8 mac[16], const u8 key[32],
                      const u8  nonce[24], const u8 *ad, size_t ad_size,
                      const u8 *plain_text, size_t text_size)
{
	crypto_aead_ctx ctx;
	crypto_aead_init_x(&ctx, key, nonce);
	crypto_aead_write(&ctx, cipher_text, mac, ad, ad_size,
	                  plain_text, text_size);
	crypto_wipe(&ctx, sizeof(ctx));
}

int crypto_aead_unlock(u8 *plain_text, const u8  mac[16], const u8 key[32],
                       const u8 nonce[24], const u8 *ad, size_t ad_size,
                       const u8 *cipher_text, size_t text_size)
{
	crypto_aead_ctx ctx;
	crypto_aead_init_x(&ctx, key, nonce);
	int mismatch = crypto_aead_read(&ctx, plain_text, mac, ad, ad_size,
	                                cipher_text, text_size);
	crypto_wipe(&ctx, sizeof(ctx));
	return mismatch;
}

#ifdef MONOCYPHER_CPP_NAMESPACE
}
#endif

#undef BLAKE2_G
#undef BLAKE2_ROUND
#undef B_W_WIDTH
#undef COPY
#undef FE_CARRY
#undef FOR
#undef FOR_T
#undef G
#undef LSB
#undef MAX
#undef MIN
#undef P_W_SIZE
#undef P_W_WIDTH
#undef QUARTERROUND
#undef ROUND
#undef WIPE_BUFFER
#undef WIPE_CTX
#undef ZERO
/* both libraries have a static rotr64: give BLAKE2's its own name */
#define rotr32 blake2_rotr32
#define rotr64 blake2_rotr64

/* ======== blake2.h ======== */
/*
   BLAKE2 reference source code package - reference C implementations

   Copyright 2012, Samuel Neves <sneves@dei.uc.pt>.  You may use this under the
   terms of the CC0, the OpenSSL Licence, or the Apache Public License 2.0, at
   your option.  The terms of these licenses can be found at:

   - CC0 1.0 Universal : http://creativecommons.org/publicdomain/zero/1.0
   - OpenSSL license   : https://www.openssl.org/source/license.html
   - Apache 2.0        : http://www.apache.org/licenses/LICENSE-2.0

   More information about the BLAKE2 hash function can be found at
   https://blake2.net.
*/
#ifndef BLAKE2_H
#define BLAKE2_H

#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER)
#define BLAKE2_PACKED(x) __pragma(pack(push, 1)) x __pragma(pack(pop))
#else
#define BLAKE2_PACKED(x) x __attribute__((packed))
#endif

#if defined(__cplusplus)
extern "C" {
#endif

  enum blake2s_constant
  {
    BLAKE2S_BLOCKBYTES = 64,
    BLAKE2S_OUTBYTES   = 32,
    BLAKE2S_KEYBYTES   = 32,
    BLAKE2S_SALTBYTES  = 8,
    BLAKE2S_PERSONALBYTES = 8
  };

  enum blake2b_constant
  {
    BLAKE2B_BLOCKBYTES = 128,
    BLAKE2B_OUTBYTES   = 64,
    BLAKE2B_KEYBYTES   = 64,
    BLAKE2B_SALTBYTES  = 16,
    BLAKE2B_PERSONALBYTES = 16
  };

  typedef struct blake2s_state__
  {
    uint32_t h[8];
    uint32_t t[2];
    uint32_t f[2];
    uint8_t  buf[BLAKE2S_BLOCKBYTES];
    size_t   buflen;
    size_t   outlen;
    uint8_t  last_node;
  } blake2s_state;

  typedef struct blake2b_state__
  {
    uint64_t h[8];
    uint64_t t[2];
    uint64_t f[2];
    uint8_t  buf[BLAKE2B_BLOCKBYTES];
    size_t   buflen;
    size_t   outlen;
    uint8_t  last_node;
  } blake2b_state;

  typedef struct blake2sp_state__
  {
    blake2s_state S[8][1];
    blake2s_state R[1];
    uint8_t       buf[8 * BLAKE2S_BLOCKBYTES];
    size_t        buflen;
    size_t        outlen;
  } blake2sp_state;

  typedef struct blake2bp_state__
  {
    blake2b_state S[4][1];
    blake2b_state R[1];
    uint8_t       buf[4 * BLAKE2B_BLOCKBYTES];
    size_t        buflen;
    size_t        outlen;
  } blake2bp_state;


  BLAKE2_PACKED(struct blake2s_param__
  {
    uint8_t  digest_length; /* 1 */
    uint8_t  key_length;    /* 2 */
    uint8_t  fanout;        /* 3 */
    uint8_t  depth;         /* 4 */
    uint32_t leaf_length;   /* 8 */
    uint32_t node_offset;  /* 12 */
    uint16_t xof_length;    /* 14 */
    uint8_t  node_depth;    /* 15 */
    uint8_t  inner_length;  /* 16 */
    /* uint8_t  reserved[0]; */
    uint8_t  salt[BLAKE2S_SALTBYTES]; /* 24 */
    uint8_t  personal[BLAKE2S_PERSONALBYTES];  /* 32 */
  });

  typedef struct blake2s_param__ blake2s_param;

  BLAKE2_PACKED(struct blake2b_param__
  {
    uint8_t  digest_length; /* 1 */
    uint8_t  key_length;    /* 2 */
    uint8_t  fanout;        /* 3 */
    uint8_t  depth;         /* 4 */
    uint32_t leaf_length;   /* 8 */
    uint32_t node_offset;   /* 12 */
    uint32_t xof_length;    /* 16 */
    uint8_t  node_depth;    /* 17 */
    uint8_t  inner_length;  /* 18 */
    uint8_t  reserved[14];  /* 32 */
    uint8_t  salt[BLAKE2B_SALTBYTES]; /* 48 */
    uint8_t  personal[BLAKE2B_PERSONALBYTES];  /* 64 */
  });

  typedef struct blake2b_param__ blake2b_param;

  typedef struct blake2xs_state__
  {
    blake2s_state S[1];
    blake2s_param P[1];
  } blake2xs_state;

  typedef struct blake2xb_state__
  {
    blake2b_state S[1];
    blake2b_param P[1];
  } blake2xb_state;

  /* Padded structs result in a compile-time error */
  enum {
    BLAKE2_DUMMY_1 = 1/(int)(sizeof(blake2s_param) == BLAKE2S_OUTBYTES),
    BLAKE2_DUMMY_2 = 1/(int)(sizeof(blake2b_param) == BLAKE2B_OUTBYTES)
  };

  /* Streaming API */
  int blake2s_init( blake2s_state *S, size_t outlen );
  int blake2s_init_key( blake2s_state *S, size_t outlen, const void *key, size_t keylen );
  int blake2s_init_param( blake2s_state *S, const blake2s_param *P );
  int blake2s_update( blake2s_state *S, const void *in, size_t inlen );
  int blake2s_final( blake2s_state *S, void *out, size_t outlen );

  int blake2b_init( blake2b_state *S, size_t outlen );
  int blake2b_init_key( blake2b_state *S, size_t outlen, const void *key, size_t keylen );
  int blake2b_init_param( blake2b_state *S, const blake2b_param *P );
  int blake2b_update( blake2b_state *S, const void *in, size_t inlen );
  int blake2b_final( blake2b_state *S, void *out, size_t outlen );

  int blake2sp_init( blake2sp_state *S, size_t outlen );
  int blake2sp_init_key( blake2sp_state *S, size_t outlen, const void *key, size_t keylen );
  int blake2sp_update( blake2sp_state *S, const void *in, size_t inlen );
  int blake2sp_final( blake2sp_state *S, void *out, size_t outlen );

  int blake2bp_init( blake2bp_state *S, size_t outlen );
  int blake2bp_init_key( blake2bp_state *S, size_t outlen, const void *key, size_t keylen );
  int blake2bp_update( blake2bp_state *S, const void *in, size_t inlen );
  int blake2bp_final( blake2bp_state *S, void *out, size_t outlen );

  /* Variable output length API */
  int blake2xs_init( blake2xs_state *S, const size_t outlen );
  int blake2xs_init_key( blake2xs_state *S, const size_t outlen, const void *key, size_t keylen );
  int blake2xs_update( blake2xs_state *S, const void *in, size_t inlen );
  int blake2xs_final(blake2xs_state *S, void *out, size_t outlen);

  int blake2xb_init( blake2xb_state *S, const size_t outlen );
  int blake2xb_init_key( blake2xb_state *S, const size_t outlen, const void *key, size_t keylen );
  int blake2xb_update( blake2xb_state *S, const void *in, size_t inlen );
  int blake2xb_final(blake2xb_state *S, void *out, size_t outlen);

  /* Simple API */
  int blake2s( void *out, size_t outlen, const void *in, size_t inlen, const void *key, size_t keylen );
  int blake2b( void *out, size_t outlen, const void *in, size_t inlen, const void *key, size_t keylen );

  int blake2sp( void *out, size_t outlen, const void *in, size_t inlen, const void *key, size_t keylen );
  int blake2bp( void *out, size_t outlen, const void *in, size_t inlen, const void *key, size_t keylen );

  int blake2xs( void *out, size_t outlen, const void *in, size_t inlen, const void *key, size_t keylen );
  int blake2xb( void *out, size_t outlen, const void *in, size_t inlen, const void *key, size_t keylen );

  /* This is simply an alias for blake2b */
  int blake2( void *out, size_t outlen, const void *in, size_t inlen, const void *key, size_t keylen );

#if defined(__cplusplus)
}
#endif

#endif

/* ======== blake2-impl.h ======== */
/*
   BLAKE2 reference source code package - reference C implementations

   Copyright 2012, Samuel Neves <sneves@dei.uc.pt>.  You may use this under the
   terms of the CC0, the OpenSSL Licence, or the Apache Public License 2.0, at
   your option.  The terms of these licenses can be found at:

   - CC0 1.0 Universal : http://creativecommons.org/publicdomain/zero/1.0
   - OpenSSL license   : https://www.openssl.org/source/license.html
   - Apache 2.0        : http://www.apache.org/licenses/LICENSE-2.0

   More information about the BLAKE2 hash function can be found at
   https://blake2.net.
*/
#ifndef BLAKE2_IMPL_H
#define BLAKE2_IMPL_H

#include <stdint.h>
#include <string.h>

#if !defined(__cplusplus) && (!defined(__STDC_VERSION__) || __STDC_VERSION__ < 199901L)
  #if   defined(_MSC_VER)
    #define BLAKE2_INLINE __inline
  #elif defined(__GNUC__)
    #define BLAKE2_INLINE __inline__
  #else
    #define BLAKE2_INLINE
  #endif
#else
  #define BLAKE2_INLINE inline
#endif

static BLAKE2_INLINE uint32_t load32( const void *src )
{
#if defined(NATIVE_LITTLE_ENDIAN)
  uint32_t w;
  memcpy(&w, src, sizeof w);
  return w;
#else
  const uint8_t *p = ( const uint8_t * )src;
  return (( uint32_t )( p[0] ) <<  0) |
         (( uint32_t )( p[1] ) <<  8) |
         (( uint32_t )( p[2] ) << 16) |
         (( uint32_t )( p[3] ) << 24) ;
#endif
}

static BLAKE2_INLINE uint64_t load64( const void *src )
{
#if defined(NATIVE_LITTLE_ENDIAN)
  uint64_t w;
  memcpy(&w, src, sizeof w);
  return w;
#else
  const uint8_t *p = ( const uint8_t * )src;
  return (( uint64_t )( p[0] ) <<  0) |
         (( uint64_t )( p[1] ) <<  8) |
         (( uint64_t )( p[2] ) << 16) |
         (( uint64_t )( p[3] ) << 24) |
         (( uint64_t )( p[4] ) << 32) |
         (( uint64_t )( p[5] ) << 40) |
         (( uint64_t )( p[6] ) << 48) |
         (( uint64_t )( p[7] ) << 56) ;
#endif
}

static BLAKE2_INLINE uint16_t load16( const void *src )
{
#if defined(NATIVE_LITTLE_ENDIAN)
  uint16_t w;
  memcpy(&w, src, sizeof w);
  return w;
#else
  const uint8_t *p = ( const uint8_t * )src;
  return ( uint16_t )((( uint32_t )( p[0] ) <<  0) |
                      (( uint32_t )( p[1] ) <<  8));
#endif
}

static BLAKE2_INLINE void store16( void *dst, uint16_t w )
{
#if defined(NATIVE_LITTLE_ENDIAN)
  memcpy(dst, &w, sizeof w);
#else
  uint8_t *p = ( uint8_t * )dst;
  *p++ = ( uint8_t )w; w >>= 8;
  *p++ = ( uint8_t )w;
#endif
}

static BLAKE2_INLINE void store32( void *dst, uint32_t w )
{
#if defined(NATIVE_LITTLE_ENDIAN)
  memcpy(dst, &w, sizeof w);
#else
  uint8_t *p = ( uint8_t * )dst;
  p[0] = (uint8_t)(w >>  0);
  p[1] = (uint8_t)(w >>  8);
  p[2] = (uint8_t)(w >> 16);
  p[3] = (uint8_t)(w >> 24);
#endif
}

static BLAKE2_INLINE void store64( void *dst, uint64_t w )
{
#if defined(NATIVE_LITTLE_ENDIAN)
  memcpy(dst, &w, sizeof w);
#else
  uint8_t *p = ( uint8_t * )dst;
  p[0] = (uint8_t)(w >>  0);
  p[1] = (uint8_t)(w >>  8);
  p[2] = (uint8_t)(w >> 16);
  p[3] = (uint8_t)(w >> 24);
  p[4] = (uint8_t)(w >> 32);
  p[5] = (uint8_t)(w >> 40);
  p[6] = (uint8_t)(w >> 48);
  p[7] = (uint8_t)(w >> 56);
#endif
}

static BLAKE2_INLINE uint64_t load48( const void *src )
{
  const uint8_t *p = ( const uint8_t * )src;
  return (( uint64_t )( p[0] ) <<  0) |
         (( uint64_t )( p[1] ) <<  8) |
         (( uint64_t )( p[2] ) << 16) |
         (( uint64_t )( p[3] ) << 24) |
         (( uint64_t )( p[4] ) << 32) |
         (( uint64_t )( p[5] ) << 40) ;
}

static BLAKE2_INLINE void store48( void *dst, uint64_t w )
{
  uint8_t *p = ( uint8_t * )dst;
  p[0] = (uint8_t)(w >>  0);
  p[1] = (uint8_t)(w >>  8);
  p[2] = (uint8_t)(w >> 16);
  p[3] = (uint8_t)(w >> 24);
  p[4] = (uint8_t)(w >> 32);
  p[5] = (uint8_t)(w >> 40);
}

static BLAKE2_INLINE uint32_t rotr32( const uint32_t w, const unsigned c )
{
  return ( w >> c ) | ( w << ( 32 - c ) );
}

static BLAKE2_INLINE uint64_t rotr64( const uint64_t w, const unsigned c )
{
  return ( w >> c ) | ( w << ( 64 - c ) );
}

/* prevents compiler optimizing out memset() */
static BLAKE2_INLINE void secure_zero_memory(void *v, size_t n)
{
  static void *(*const volatile memset_v)(void *, int, size_t) = &memset;
  memset_v(v, 0, n);
}

#endif

/* ======== blake2s-ref.c ======== */
/*
   BLAKE2 reference source code package - reference C implementations

   Copyright 2012, Samuel Neves <sneves@dei.uc.pt>.  You may use this under the
   terms of the CC0, the OpenSSL Licence, or the Apache Public License 2.0, at
   your option.  The terms of these licenses can be found at:

   - CC0 1.0 Universal : http://creativecommons.org/publicdomain/zero/1.0
   - OpenSSL license   : https://www.openssl.org/source/license.html
   - Apache 2.0        : http://www.apache.org/licenses/LICENSE-2.0

   More information about the BLAKE2 hash function can be found at
   https://blake2.net.
*/

#include <stdint.h>
#include <string.h>


/* blake2.h is above */
/* blake2-impl.h is above */

static const uint32_t blake2s_IV[8] =
{
  0x6A09E667UL, 0xBB67AE85UL, 0x3C6EF372UL, 0xA54FF53AUL,
  0x510E527FUL, 0x9B05688CUL, 0x1F83D9ABUL, 0x5BE0CD19UL
};

static const uint8_t blake2s_sigma[10][16] =
{
  {  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 } ,
  { 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 } ,
  { 11,  8, 12,  0,  5,  2, 15, 13, 10, 14,  3,  6,  7,  1,  9,  4 } ,
  {  7,  9,  3,  1, 13, 12, 11, 14,  2,  6,  5, 10,  4,  0, 15,  8 } ,
  {  9,  0,  5,  7,  2,  4, 10, 15, 14,  1, 11, 12,  6,  8,  3, 13 } ,
  {  2, 12,  6, 10,  0, 11,  8,  3,  4, 13,  7,  5, 15, 14,  1,  9 } ,
  { 12,  5,  1, 15, 14, 13,  4, 10,  0,  7,  6,  3,  9,  2,  8, 11 } ,
  { 13, 11,  7, 14, 12,  1,  3,  9,  5,  0, 15,  4,  8,  6,  2, 10 } ,
  {  6, 15, 14,  9, 11,  3,  0,  8, 12,  2, 13,  7,  1,  4, 10,  5 } ,
  { 10,  2,  8,  4,  7,  6,  1,  5, 15, 11,  9, 14,  3, 12, 13 , 0 } ,
};

static void blake2s_set_lastnode( blake2s_state *S )
{
  S->f[1] = (uint32_t)-1;
}

/* Some helper functions, not necessarily useful */
static int blake2s_is_lastblock( const blake2s_state *S )
{
  return S->f[0] != 0;
}

static void blake2s_set_lastblock( blake2s_state *S )
{
  if( S->last_node ) blake2s_set_lastnode( S );

  S->f[0] = (uint32_t)-1;
}

static void blake2s_increment_counter( blake2s_state *S, const uint32_t inc )
{
  S->t[0] += inc;
  S->t[1] += ( S->t[0] < inc );
}

static void blake2s_init0( blake2s_state *S )
{
  size_t i;
  memset( S, 0, sizeof( blake2s_state ) );

  for( i = 0; i < 8; ++i ) S->h[i] = blake2s_IV[i];
}

/* init2 xors IV with input parameter block */
int blake2s_init_param( blake2s_state *S, const blake2s_param *P )
{
  const unsigned char *p = ( const unsigned char * )( P );
  size_t i;

  blake2s_init0( S );

  /* IV XOR ParamBlock */
  for( i = 0; i < 8; ++i )
    S->h[i] ^= load32( &p[i * 4] );

  S->outlen = P->digest_length;
  return 0;
}


/* Sequential blake2s initialization */
int blake2s_init( blake2s_state *S, size_t outlen )
{
  blake2s_param P[1];

  /* Move interval verification here? */
  if ( ( !outlen ) || ( outlen > BLAKE2S_OUTBYTES ) ) return -1;

  P->digest_length = (uint8_t)outlen;
  P->key_length    = 0;
  P->fanout        = 1;
  P->depth         = 1;
  store32( &P->leaf_length, 0 );
  store32( &P->node_offset, 0 );
  store16( &P->xof_length, 0 );
  P->node_depth    = 0;
  P->inner_length  = 0;
  /* memset(P->reserved, 0, sizeof(P->reserved) ); */
  memset( P->salt,     0, sizeof( P->salt ) );
  memset( P->personal, 0, sizeof( P->personal ) );
  return blake2s_init_param( S, P );
}

int blake2s_init_key( blake2s_state *S, size_t outlen, const void *key, size_t keylen )
{
  blake2s_param P[1];

  if ( ( !outlen ) || ( outlen > BLAKE2S_OUTBYTES ) ) return -1;

  if ( !key || !keylen || keylen > BLAKE2S_KEYBYTES ) return -1;

  P->digest_length = (uint8_t)outlen;
  P->key_length    = (uint8_t)keylen;
  P->fanout        = 1;
  P->depth         = 1;
  store32( &P->leaf_length, 0 );
  store32( &P->node_offset, 0 );
  store16( &P->xof_length, 0 );
  P->node_depth    = 0;
  P->inner_length  = 0;
  /* memset(P->reserved, 0, sizeof(P->reserved) ); */
  memset( P->salt,     0, sizeof( P->salt ) );
  memset( P->personal, 0, sizeof( P->personal ) );

  if( blake2s_init_param( S, P ) < 0 ) return -1;

  {
    uint8_t block[BLAKE2S_BLOCKBYTES];
    memset( block, 0, BLAKE2S_BLOCKBYTES );
    memcpy( block, key, keylen );
    blake2s_update( S, block, BLAKE2S_BLOCKBYTES );
    secure_zero_memory( block, BLAKE2S_BLOCKBYTES ); /* Burn the key from stack */
  }
  return 0;
}

#define G(r,i,a,b,c,d)                      \
  do {                                      \
    a = a + b + m[blake2s_sigma[r][2*i+0]]; \
    d = rotr32(d ^ a, 16);                  \
    c = c + d;                              \
    b = rotr32(b ^ c, 12);                  \
    a = a + b + m[blake2s_sigma[r][2*i+1]]; \
    d = rotr32(d ^ a, 8);                   \
    c = c + d;                              \
    b = rotr32(b ^ c, 7);                   \
  } while(0)

#define ROUND(r)                    \
  do {                              \
    G(r,0,v[ 0],v[ 4],v[ 8],v[12]); \
    G(r,1,v[ 1],v[ 5],v[ 9],v[13]); \
    G(r,2,v[ 2],v[ 6],v[10],v[14]); \
    G(r,3,v[ 3],v[ 7],v[11],v[15]); \
    G(r,4,v[ 0],v[ 5],v[10],v[15]); \
    G(r,5,v[ 1],v[ 6],v[11],v[12]); \
    G(r,6,v[ 2],v[ 7],v[ 8],v[13]); \
    G(r,7,v[ 3],v[ 4],v[ 9],v[14]); \
  } while(0)

static void blake2s_compress( blake2s_state *S, const uint8_t in[BLAKE2S_BLOCKBYTES] )
{
  uint32_t m[16];
  uint32_t v[16];
  size_t i;

  for( i = 0; i < 16; ++i ) {
    m[i] = load32( in + i * sizeof( m[i] ) );
  }

  for( i = 0; i < 8; ++i ) {
    v[i] = S->h[i];
  }

  v[ 8] = blake2s_IV[0];
  v[ 9] = blake2s_IV[1];
  v[10] = blake2s_IV[2];
  v[11] = blake2s_IV[3];
  v[12] = S->t[0] ^ blake2s_IV[4];
  v[13] = S->t[1] ^ blake2s_IV[5];
  v[14] = S->f[0] ^ blake2s_IV[6];
  v[15] = S->f[1] ^ blake2s_IV[7];

  ROUND( 0 );
  ROUND( 1 );
  ROUND( 2 );
  ROUND( 3 );
  ROUND( 4 );
  ROUND( 5 );
  ROUND( 6 );
  ROUND( 7 );
  ROUND( 8 );
  ROUND( 9 );

  for( i = 0; i < 8; ++i ) {
    S->h[i] = S->h[i] ^ v[i] ^ v[i + 8];
  }
}

#undef G
#undef ROUND

int blake2s_update( blake2s_state *S, const void *pin, size_t inlen )
{
  const unsigned char * in = (const unsigned char *)pin;
  if( inlen > 0 )
  {
    size_t left = S->buflen;
    size_t fill = BLAKE2S_BLOCKBYTES - left;
    if( inlen > fill )
    {
      S->buflen = 0;
      memcpy( S->buf + left, in, fill ); /* Fill buffer */
      blake2s_increment_counter( S, BLAKE2S_BLOCKBYTES );
      blake2s_compress( S, S->buf ); /* Compress */
      in += fill; inlen -= fill;
      while(inlen > BLAKE2S_BLOCKBYTES) {
        blake2s_increment_counter(S, BLAKE2S_BLOCKBYTES);
        blake2s_compress( S, in );
        in += BLAKE2S_BLOCKBYTES;
        inlen -= BLAKE2S_BLOCKBYTES;
      }
    }
    memcpy( S->buf + S->buflen, in, inlen );
    S->buflen += inlen;
  }
  return 0;
}

int blake2s_final( blake2s_state *S, void *out, size_t outlen )
{
  uint8_t buffer[BLAKE2S_OUTBYTES] = {0};
  size_t i;

  if( out == NULL || outlen < S->outlen )
    return -1;

  if( blake2s_is_lastblock( S ) )
    return -1;

  blake2s_increment_counter( S, ( uint32_t )S->buflen );
  blake2s_set_lastblock( S );
  memset( S->buf + S->buflen, 0, BLAKE2S_BLOCKBYTES - S->buflen ); /* Padding */
  blake2s_compress( S, S->buf );

  for( i = 0; i < 8; ++i ) /* Output full hash to temp buffer */
    store32( buffer + sizeof( S->h[i] ) * i, S->h[i] );

  memcpy( out, buffer, outlen );
  secure_zero_memory(buffer, sizeof(buffer));
  return 0;
}

int blake2s( void *out, size_t outlen, const void *in, size_t inlen, const void *key, size_t keylen )
{
  blake2s_state S[1];

  /* Verify parameters */
  if ( NULL == in && inlen > 0 ) return -1;

  if ( NULL == out ) return -1;

  if ( NULL == key && keylen > 0) return -1;

  if( !outlen || outlen > BLAKE2S_OUTBYTES ) return -1;

  if( keylen > BLAKE2S_KEYBYTES ) return -1;

  if( keylen > 0 )
  {
    if( blake2s_init_key( S, outlen, key, keylen ) < 0 ) return -1;
  }
  else
  {
    if( blake2s_init( S, outlen ) < 0 ) return -1;
  }

  blake2s_update( S, ( const uint8_t * )in, inlen );
  blake2s_final( S, out, outlen );
  return 0;
}



#undef BLAKE2_PACKED
#undef rotr32
#undef rotr64
/* ---------------------------------------------------------------- Tulpa Link
 *
 * The Tulpa Link node for firmware: the same wire format ("TL" v1), discovery, typed topics,
 * reliable and latched delivery, and services as the host implementation (src/link.rs), so
 * `import "std/link"` runs unchanged on a microcontroller. Transports: the in-process sim
 * network, UDP (Linux, ESP-IDF/lwIP), and a UART with COBS framing that `tulpa link bridge`
 * joins to the UDP domain. Nodes on UDP and UART are encrypted (wire v2, as on the host) unless
 * `security: "off"`. */

#if defined(__linux__) || defined(__APPLE__) || defined(ESP_PLATFORM)
#define TULPA_LINK_UDP 1
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

enum { TL_ANNOUNCE = 1, TL_DATA, TL_NACK, TL_REQUEST, TL_REPLY, TL_BYE };
enum { TR_SIM, TR_UDP, TR_UART };
#define TL_PORT_BASE 7400
#define TL_PORTS 16
#define TL_MAX_PACKET 4096

typedef struct { uint8_t kind; uint64_t a; uint16_t port; } LAddr;
typedef struct Sch { uint8_t k; int8_t dim[8]; int unit, nf; struct Sch *elem, **fields; char **names; } Sch;
enum { S_ANY, S_INT, S_FLOAT, S_BOOL, S_STR, S_UNIT, S_LIST, S_RECORD };
typedef struct { uint8_t role, flags; char *topic; uint32_t hash; uint64_t last_seq; } Endpoint;
typedef struct { uint64_t id; char *name; LAddr addr; double last_seen; Endpoint *ends; int n; } Peer;
typedef struct { uint64_t seq; double stamp; uint8_t *data; size_t len; } Held;
typedef struct { char *topic; Sch *schema; uint64_t seq, sent; bool reliable, latched; int keep, nh; Held *history; } Pub;
typedef struct { uint64_t from, expected; Held *held; int n; } Stream;
typedef struct { char *topic; Sch *schema; bool reliable, has_deadline, has_rx, missed; double deadline, last_rx;
                 Stream *streams; int ns; uint64_t received, lost; } Sub;
typedef struct { uint64_t req; LAddr addr; uint8_t *pkt; size_t len; double last; int tries; } Pending;
typedef struct { uint64_t id, req; uint8_t *pkt; size_t len; } Answered;
typedef struct LNode {
    char *name;
    uint64_t id, next_req;
    uint16_t domain, base, port;
    uint8_t transport;
    uint32_t sim_addr;
    int sock;
    uint32_t extra[8];
    int nextra;
    tulpa_uart_t uart;
    uint8_t *rx;
    size_t rxn;
    Peer *peers; int npeers;
    Pub *pubs; int npubs;
    Sub *subs; int nsubs;
    char **services; int nservices;
    Pending *pending; int npending;
    struct { uint64_t id, req; } *in_progress; int nprogress;
    Answered answered[64]; int nanswered;
    struct { uint64_t id; char *topic; } *warned; int nwarned;
    double last_announce;
    bool dirty, closed;
    Native *owner; /* owner->extra is the queue of events for poll() */
    struct LSec *sec; /* wire v2 (encrypted) when set */
} LNode;

static struct {
    struct { uint32_t addr; uint16_t domain; } *nodes; int nnodes;
    uint32_t next;
    struct SimPkt { uint32_t to, from; double at; uint64_t order; uint8_t *data; size_t len; } *queue; int nq;
    uint64_t order, rng, sent, dropped;
    double latency, jitter, loss;
    struct { uint32_t a, b; } *cut; int ncut;
} SIM;

static char *dupstr(const char *s) {
    char *c = xmalloc(strlen(s) + 1);
    strcpy(c, s);
    return c;
}
static uint8_t *dupbytes(const uint8_t *p, size_t n) {
    uint8_t *c = xmalloc(n);
    memcpy(c, p, n);
    return c;
}

/* ------------------------------------------------ schemas */

static Sch *sch_parse(TV v) {
    Sch *s = xmalloc(sizeof(Sch));
    memset(s, 0, sizeof *s);
    if (v.t == T_NIL) return s;
    if (v.t == T_STR) {
        const char *t = STR(v)->s;
        static const char *const NAMES[] = {"any", "int", "float", "bool", "str"};
        for (int i = 0; i < 5; i++) if (!strcmp(t, NAMES[i])) { s->k = (uint8_t)i; return s; }
        size_t n = STR(v)->len;
        if (n < 2 || t[0] != '[' || t[n - 1] != ']')
            fail("link: unknown schema '%s' (use any, int, float, bool, str, \"[unit]\", [schema] or {field: schema})", t);
        int u = unit_find(t, n);
        if (u < 0) u = unit_parse(t + 1, n - 2);
        s->k = S_UNIT;
        s->unit = u;
        memcpy(s->dim, R.units[u].dim, 8);
        return s;
    }
    if (v.t == T_LIST) {
        if (LIST(v)->n != 1) fail("link: a list schema has exactly one element schema, e.g. [\"[m]\"]");
        s->k = S_LIST;
        s->elem = sch_parse(LIST(v)->v[0]);
        return s;
    }
    if (v.t == T_DICT) {
        Dict *d = DICT(v);
        s->k = S_RECORD;
        s->nf = (int)d->n;
        s->names = xmalloc((d->n + 1) * sizeof(char *));
        s->fields = xmalloc((d->n + 1) * sizeof(Sch *));
        for (uint32_t i = 0; i < d->n; i++) {
            char key[64];
            show_buf(d->k[i], key, sizeof key);
            Sch *f = sch_parse(d->v[i]);
            int at = (int)i; /* keep fields sorted by name */
            while (at > 0 && strcmp(s->names[at - 1], key) > 0) { s->names[at] = s->names[at - 1]; s->fields[at] = s->fields[at - 1]; at--; }
            s->names[at] = dupstr(key);
            s->fields[at] = f;
        }
        return s;
    }
    fail("link: a schema cannot be a %s", type_name(v));
}
static void sch_canon(Sch *s, SB *b) {
    static const char *const NAMES[] = {"any", "int", "float", "bool", "str"};
    switch (s->k) {
    case S_UNIT: sb_putc(b, '['); dim_name(s->dim, b); sb_putc(b, ']'); break;
    case S_LIST: sb_putc(b, '['); sch_canon(s->elem, b); sb_putc(b, ']'); break;
    case S_RECORD:
        sb_putc(b, '{');
        for (int i = 0; i < s->nf; i++) { if (i) sb_putc(b, ';'); sb_puts(b, s->names[i]); sb_putc(b, ':'); sch_canon(s->fields[i], b); }
        sb_putc(b, '}');
        break;
    default: sb_puts(b, NAMES[s->k]); break;
    }
}
static uint32_t sch_hash(Sch *s) {
    if (s->k == S_ANY) return 0;
    SB b = {0};
    sch_canon(s, &b);
    uint32_t h = 0x811c9dc5u;
    for (size_t i = 0; i < b.n; i++) h = (h ^ (uint8_t)b.p[i]) * 0x01000193u;
    free(b.p);
    return h;
}
/* Returns false and fills `why` when `v` does not fit the schema. */
static bool sch_check(Sch *s, TV v, const char *at, char *why, size_t n) {
    const char *want = NULL;
    char unit[48];
    switch (s->k) {
    case S_ANY: return true;
    case S_INT: if (v.t != T_INT) want = "int"; break;
    case S_FLOAT: if (v.t != T_INT && v.t != T_FLOAT) want = "float"; break;
    case S_BOOL: if (v.t != T_BOOL) want = "bool"; break;
    case S_STR: if (v.t != T_STR) want = "str"; break;
    case S_UNIT:
        if (v.t != T_QTY || !dim_eq(QTY(v)->dim, s->dim)) {
            snprintf(unit, sizeof unit, "a quantity in [%s]", SYM(R.units[s->unit].canon));
            want = unit;
        }
        break;
    case S_LIST:
        if (v.t != T_LIST) { want = "a list"; break; }
        for (uint32_t i = 0; i < LIST(v)->n; i++) {
            char sub[96];
            snprintf(sub, sizeof sub, "%s[%u]", at, (unsigned)i);
            if (!sch_check(s->elem, LIST(v)->v[i], sub, why, n)) return false;
        }
        return true;
    case S_RECORD:
        if (v.t != T_DICT) { want = "a record"; break; }
        for (int i = 0; i < s->nf; i++) {
            int ix = dict_find_c(DICT(v), s->names[i]);
            if (ix < 0) { snprintf(why, n, "%s: missing field '%s'", at, s->names[i]); return false; }
            char sub[96];
            snprintf(sub, sizeof sub, "%s.%s", at, s->names[i]);
            if (!sch_check(s->fields[i], DICT(v)->v[ix], sub, why, n)) return false;
        }
        for (uint32_t i = 0; i < DICT(v)->n; i++) {
            char key[64];
            show_buf(DICT(v)->k[i], key, sizeof key);
            bool known = false;
            for (int f = 0; f < s->nf; f++) known |= !strcmp(s->names[f], key);
            if (!known) { snprintf(why, n, "%s: unexpected field '%s'", at, key); return false; }
        }
        return true;
    }
    if (!want) return true;
    if (v.t == T_QTY) {
        SB b = {0};
        dim_name(QTY(v)->dim, &b);
        snprintf(why, n, "%s: expected %s, got a quantity in [%s]", at, want, b.p);
        free(b.p);
    } else snprintf(why, n, "%s: expected %s, got %s", at, want, type_name(v));
    return false;
}
/* Gives a received value the subscriber's units and number types. */
static TV sch_shape(Sch *s, TV v) {
    if (s->k == S_UNIT && v.t == T_QTY) return mk_qty(QTY(v)->si, QTY(v)->dim, s->unit);
    if (s->k == S_FLOAT && v.t == T_INT) return mk_float((double)v.u.i);
    if (s->k == S_LIST && v.t == T_LIST) {
        List *out = list_new(LIST(v)->n);
        push(mk_obj(&out->h));
        for (uint32_t i = 0; i < LIST(v)->n; i++) list_push(out, sch_shape(s->elem, LIST(v)->v[i]));
        R.sp--;
        return mk_obj(&out->h);
    }
    if (s->k == S_RECORD && v.t == T_DICT) {
        Dict *out = dict_new();
        push(mk_obj(&out->h));
        for (uint32_t i = 0; i < DICT(v)->n; i++) {
            TV x = DICT(v)->v[i];
            if (DICT(v)->k[i].t == T_STR)
                for (int f = 0; f < s->nf; f++) if (!strcmp(s->names[f], STR(DICT(v)->k[i])->s)) x = sch_shape(s->fields[f], x);
            dict_set(out, DICT(v)->k[i], x);
        }
        R.sp--;
        return mk_obj(&out->h);
    }
    return v;
}

/* ------------------------------------------------ wire format */

static void w_u8(SB *w, uint8_t v) { sb_put(w, (const char *)&v, 1); }
static void w_le(SB *w, uint64_t v, int bytes) { for (int i = 0; i < bytes; i++) w_u8(w, (uint8_t)(v >> (8 * i))); }
static void w_f64(SB *w, double f) { uint64_t u; memcpy(&u, &f, 8); w_le(w, u, 8); }
static void w_str(SB *w, const char *s) {
    size_t n = strlen(s);
    if (n > 65535) n = 65535;
    w_le(w, n, 2);
    sb_put(w, s, n);
}
static bool w_value(SB *w, TV v) {
    switch (v.t) {
    case T_NIL: w_u8(w, 0); return true;
    case T_BOOL: w_u8(w, v.u.i ? 2 : 1); return true;
    case T_INT: w_u8(w, 3); w_le(w, (uint64_t)v.u.i, 8); return true;
    case T_FLOAT: w_u8(w, 4); w_f64(w, v.u.f); return true;
    case T_STR: w_u8(w, 5); w_le(w, STR(v)->len, 4); sb_put(w, STR(v)->s, STR(v)->len); return true;
    case T_LIST:
        w_u8(w, 6);
        w_le(w, LIST(v)->n, 4);
        for (uint32_t i = 0; i < LIST(v)->n; i++) if (!w_value(w, LIST(v)->v[i])) return false;
        return true;
    case T_DICT:
        w_u8(w, 7);
        w_le(w, DICT(v)->n, 4);
        for (uint32_t i = 0; i < DICT(v)->n; i++) if (!w_value(w, DICT(v)->k[i]) || !w_value(w, DICT(v)->v[i])) return false;
        return true;
    case T_QTY: w_u8(w, 8); w_f64(w, QTY(v)->si); sb_put(w, (const char *)QTY(v)->dim, 8); return true;
    default: return false;
    }
}
static void w_value_or_fail(SB *w, TV v) {
    if (w_value(w, v)) return;
    free(w->p);
    fail("link: a %s cannot be sent over a topic", type_name(v));
}

typedef struct { const uint8_t *p; size_t n; bool bad; } Rdr;
static const uint8_t *r_take(Rdr *r, size_t n) {
    static const uint8_t ZERO[8];
    if (r->n < n) { r->bad = true; r->n = 0; return ZERO; }
    const uint8_t *p = r->p;
    r->p += n;
    r->n -= n;
    return p;
}
static uint64_t r_le(Rdr *r, int bytes) {
    const uint8_t *p = r_take(r, (size_t)bytes);
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}
static double r_f64(Rdr *r) { uint64_t u = r_le(r, 8); double f; memcpy(&f, &u, 8); return f; }
static char *r_str(Rdr *r) { /* malloc'd */
    size_t n = (size_t)r_le(r, 2);
    if (r->n < n) { r->bad = true; n = 0; }
    char *s = xmalloc(n + 1);
    memcpy(s, r_take(r, n), n);
    s[n] = 0;
    return s;
}
static TV r_value(Rdr *r, int depth) {
    if (depth > 32) { r->bad = true; return NIL; }
    switch (r_le(r, 1)) {
    case 0: return NIL;
    case 1: return mk_bool(false);
    case 2: return mk_bool(true);
    case 3: return mk_int((int64_t)r_le(r, 8));
    case 4: return mk_float(r_f64(r));
    case 5: {
        size_t n = (size_t)r_le(r, 4);
        if (r->n < n) { r->bad = true; return NIL; }
        return str_n((const char *)r_take(r, n), n);
    }
    case 6: {
        uint32_t n = (uint32_t)r_le(r, 4);
        List *l = list_new(n < 256 ? n : 256);
        push(mk_obj(&l->h));
        for (uint32_t i = 0; i < n && !r->bad; i++) list_push(l, r_value(r, depth + 1));
        R.sp--;
        return mk_obj(&l->h);
    }
    case 7: {
        uint32_t n = (uint32_t)r_le(r, 4);
        Dict *d = dict_new();
        push(mk_obj(&d->h));
        for (uint32_t i = 0; i < n && !r->bad; i++) {
            TV k = r_value(r, depth + 1);
            push(k);
            TV v = r_value(r, depth + 1);
            if (k.t == T_STR || k.t == T_INT || k.t == T_BOOL || k.t == T_NIL || k.t == T_FLOAT) dict_set(d, k, v);
            else r->bad = true;
            R.sp--;
        }
        R.sp--;
        return mk_obj(&d->h);
    }
    case 8: {
        double si = r_f64(r);
        int8_t dim[8];
        memcpy(dim, r_take(r, 8), 8);
        if (is_dimless(dim)) return mk_float(si);
        return mk_qty(si, dim, -1);
    }
    default: r->bad = true; return NIL;
    }
}

/* ------------------------------------------------ transports */

static double sim_rand(void) {
    uint64_t x = SIM.rng ? SIM.rng : 0x9e3779b97f4a7c15ULL;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    SIM.rng = x;
    return (double)((x * 0x2545f4914f6cdd1dULL) >> 11) / 9007199254740992.0;
}
static void sim_send_one(uint32_t from, uint32_t to, double now, const uint8_t *data, size_t len) {
    SIM.sent++;
    uint32_t lo = from < to ? from : to, hi = from < to ? to : from;
    bool cut = false;
    for (int i = 0; i < SIM.ncut; i++) cut |= SIM.cut[i].a == lo && SIM.cut[i].b == hi;
    if (cut || (SIM.loss > 0 && sim_rand() < SIM.loss)) { SIM.dropped++; return; }
    double delay = SIM.latency + (SIM.jitter > 0 ? sim_rand() * SIM.jitter : 0);
    SIM.queue = xrealloc(SIM.queue, (size_t)(SIM.nq + 1) * sizeof *SIM.queue);
    SIM.queue[SIM.nq++] = (struct SimPkt){.to = to, .from = from, .at = now + delay, .order = ++SIM.order,
                                          .data = dupbytes(data, len), .len = len};
}

static uint16_t crc16(const uint8_t *p, size_t n) {
    uint16_t c = 0xffff;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)p[i] << 8;
        for (int b = 0; b < 8; b++) c = (uint16_t)((c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1);
    }
    return c;
}
/* UART frame: COBS( dest node id (u64 LE, 0 = everyone) | packet | crc16 LE ) then a zero byte. */
static void uart_send(LNode *n, uint64_t dest, const uint8_t *data, size_t len) {
    size_t raw_n = len + 10;
    uint8_t *raw = xmalloc(raw_n), *out = xmalloc(raw_n + raw_n / 254 + 3);
    for (int i = 0; i < 8; i++) raw[i] = (uint8_t)(dest >> (8 * i));
    memcpy(raw + 8, data, len);
    uint16_t c = crc16(raw, len + 8);
    raw[len + 8] = (uint8_t)c;
    raw[len + 9] = (uint8_t)(c >> 8);
    size_t o = 1, code_at = 0;
    uint8_t code = 1;
    for (size_t i = 0; i < raw_n; i++) {
        if (raw[i] == 0) { out[code_at] = code; code_at = o++; code = 1; }
        else {
            out[o++] = raw[i];
            if (++code == 0xff) { out[code_at] = code; code_at = o++; code = 1; }
        }
    }
    out[code_at] = code;
    out[o++] = 0;
    tulpa_hal_uart_write(&n->uart, out, o);
    free(raw);
    free(out);
}

static void raw_send(LNode *n, const LAddr *to, double now, const uint8_t *data, size_t len) {
    switch (n->transport) {
    case TR_SIM:
        if (to) sim_send_one(n->sim_addr, (uint32_t)to->a, now, data, len);
        else
            for (int i = 0; i < SIM.nnodes; i++)
                if (SIM.nodes[i].addr != n->sim_addr && SIM.nodes[i].domain == n->domain) sim_send_one(n->sim_addr, SIM.nodes[i].addr, now, data, len);
        break;
    case TR_UART: uart_send(n, to ? to->a : 0, data, len); break;
#ifdef TULPA_LINK_UDP
    case TR_UDP: {
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof sa);
        sa.sin_family = AF_INET;
        if (to) {
            sa.sin_addr.s_addr = htonl((uint32_t)to->a);
            sa.sin_port = htons(to->port);
            sendto(n->sock, data, len, 0, (struct sockaddr *)&sa, sizeof sa);
            break;
        }
        for (int k = 0; k < TL_PORTS; k++) {
            uint16_t p = (uint16_t)(n->base + k);
            sa.sin_port = htons(p);
            if (p != n->port) { sa.sin_addr.s_addr = htonl(0x7f000001u); sendto(n->sock, data, len, 0, (struct sockaddr *)&sa, sizeof sa); }
            sa.sin_addr.s_addr = htonl(0xffffffffu);
            sendto(n->sock, data, len, 0, (struct sockaddr *)&sa, sizeof sa);
            for (int e = 0; e < n->nextra; e++) { sa.sin_addr.s_addr = htonl(n->extra[e]); sendto(n->sock, data, len, 0, (struct sockaddr *)&sa, sizeof sa); }
        }
        break;
    }
#endif
    default: break;
    }
}

static void node_send(LNode *n, const LAddr *to, double now, const uint8_t *data, size_t len);

/* ------------------------------------------------ node logic */

static void header(LNode *n, SB *w, uint8_t kind) {
    sb_put(w, "TL", 2);
    w_u8(w, 1);
    w_u8(w, kind);
    w_le(w, n->domain, 2);
    w_le(w, n->id, 8);
}
static TV ev_new(const char *kind) { /* left on the stack by the caller's push */
    Dict *d = dict_new();
    TV dv = mk_obj(&d->h);
    push(dv);
    dict_set_c(d, "kind", str_c(kind));
    R.sp--;
    return dv;
}
static void ev_str(TV ev, const char *k, const char *v) { push(ev); dict_set_c(DICT(ev), k, str_c(v)); R.sp--; }
static void ev_emit(LNode *n, TV ev) { list_push(LIST(n->owner->extra), ev); }

static Pub *find_pub(LNode *n, const char *topic) {
    for (int i = 0; i < n->npubs; i++) if (!strcmp(n->pubs[i].topic, topic)) return &n->pubs[i];
    return NULL;
}
static Sub *find_sub(LNode *n, const char *topic) {
    for (int i = 0; i < n->nsubs; i++) if (!strcmp(n->subs[i].topic, topic)) return &n->subs[i];
    return NULL;
}
static Peer *find_peer(LNode *n, uint64_t id) {
    for (int i = 0; i < n->npeers; i++) if (n->peers[i].id == id) return &n->peers[i];
    return NULL;
}
static bool has_service(LNode *n, const char *name) {
    for (int i = 0; i < n->nservices; i++) if (!strcmp(n->services[i], name)) return true;
    return false;
}
static void free_ends(Peer *p) {
    for (int i = 0; i < p->n; i++) free(p->ends[i].topic);
    free(p->ends);
}
static void sec_forget(LNode *n, uint64_t peer);
static void drop_peer(LNode *n, Peer *p, const char *reason) {
    sec_forget(n, p->id);
    TV ev = ev_new("peer_lost");
    push(ev);
    ev_str(ev, "peer", p->name);
    ev_str(ev, "reason", reason);
    ev_emit(n, ev);
    R.sp--;
    free(p->name);
    free_ends(p);
    int at = (int)(p - n->peers);
    memmove(p, p + 1, (size_t)(n->npeers - at - 1) * sizeof(Peer));
    n->npeers--;
}

static void announce(LNode *n, double now) {
    SB w = {0};
    header(n, &w, TL_ANNOUNCE);
    w_str(&w, n->name);
    w_le(&w, (uint64_t)(n->npubs + n->nsubs + n->nservices), 2);
    for (int i = 0; i < n->npubs; i++) {
        Pub *p = &n->pubs[i];
        w_u8(&w, 0); w_str(&w, p->topic); w_le(&w, sch_hash(p->schema), 4);
        w_u8(&w, (uint8_t)(p->reliable | (p->latched << 1)));
        w_le(&w, p->seq, 8);
    }
    for (int i = 0; i < n->nsubs; i++) {
        Sub *s = &n->subs[i];
        w_u8(&w, 1); w_str(&w, s->topic); w_le(&w, sch_hash(s->schema), 4); w_u8(&w, s->reliable); w_le(&w, 0, 8);
    }
    for (int i = 0; i < n->nservices; i++) { w_u8(&w, 2); w_str(&w, n->services[i]); w_le(&w, 0, 4); w_u8(&w, 0); w_le(&w, 0, 8); }
    node_send(n, NULL, now, (uint8_t *)w.p, w.n);
    free(w.p);
    n->last_announce = now;
    n->dirty = false;
}
static void data_packet(LNode *n, SB *w, const char *topic, uint64_t seq, double stamp, const uint8_t *payload, size_t len) {
    header(n, w, TL_DATA);
    w_str(w, topic);
    w_le(w, seq, 8);
    w_f64(w, stamp);
    sb_put(w, (const char *)payload, len);
}

static void emit_msg(LNode *n, Sub *s, const char *topic, const char *from_name, uint64_t seq, double stamp, TV v, double now) {
    s->received++;
    s->has_rx = true;
    s->last_rx = now;
    s->missed = false;
    int base = R.sp;
    push(v);
    TV shaped = sch_shape(s->schema, v);
    push(shaped);
    TV ev = ev_new("msg");
    push(ev);
    ev_str(ev, "topic", topic);
    dict_set_c(DICT(ev), "value", shaped);
    ev_str(ev, "from", from_name);
    dict_set_c(DICT(ev), "seq", mk_int((int64_t)seq));
    dict_set_c(DICT(ev), "stamp", mk_float(stamp));
    dict_set_c(DICT(ev), "latency", mk_float(now - stamp));
    ev_emit(n, ev);
    R.sp = base;
}

static void deliver(LNode *n, const char *topic, uint64_t from, const char *from_name, uint64_t seq, double stamp, TV v,
                    const uint8_t *payload, size_t len, double now, bool in_order) {
    Sub *s = find_sub(n, topic);
    if (!s) return;
    char why[160];
    push(v);
    if (!sch_check(s->schema, v, topic, why, sizeof why)) {
        TV ev = ev_new("incompatible");
        push(ev);
        ev_str(ev, "topic", topic);
        ev_str(ev, "peer", from_name);
        ev_str(ev, "reason", why);
        ev_emit(n, ev);
        R.sp -= 2;
        return;
    }
    bool reliable = s->reliable && !in_order;
    Stream *st = NULL;
    for (int i = 0; i < s->ns; i++) if (s->streams[i].from == from) st = &s->streams[i];
    if (!st) {
        s->streams = xrealloc(s->streams, (size_t)(s->ns + 1) * sizeof(Stream));
        st = &s->streams[s->ns++];
        *st = (Stream){.from = from, .expected = seq};
    }
    if (seq < st->expected) { R.sp--; return; } /* duplicate or stale */
    if (!reliable) {
        if (seq > st->expected) s->lost += seq - st->expected;
        st->expected = seq + 1;
        emit_msg(n, s, topic, from_name, seq, stamp, v, now);
        R.sp--;
        return;
    }
    R.sp--;
    bool have = false;
    for (int i = 0; i < st->n; i++) have |= st->held[i].seq == seq;
    if (!have) {
        st->held = xrealloc(st->held, (size_t)(st->n + 1) * sizeof(Held));
        st->held[st->n++] = (Held){.seq = seq, .stamp = stamp, .data = dupbytes(payload, len), .len = len};
    }
    for (;;) {
        int at = -1;
        for (int i = 0; i < st->n; i++) if (st->held[i].seq == st->expected) at = i;
        if (at < 0) break;
        Held h = st->held[at];
        st->held[at] = st->held[--st->n];
        Rdr r = {h.data, h.len, false};
        TV hv = r_value(&r, 0);
        uint64_t q = st->expected++;
        emit_msg(n, s, topic, from_name, q, h.stamp, hv, now);
        free(h.data);
        /* emit_msg cannot move the stream arrays, so `st` stays valid */
    }
}

static void request_missing(LNode *n, const char *topic, uint64_t from, uint64_t last, double now) {
    Sub *s = find_sub(n, topic);
    Peer *p = find_peer(n, from);
    if (!s || !s->reliable || !p) return;
    Stream *st = NULL;
    for (int i = 0; i < s->ns; i++) if (s->streams[i].from == from) st = &s->streams[i];
    if (!st) return;
    uint64_t missing[64];
    int nm = 0;
    for (uint64_t q = st->expected; q <= last && nm < 64; q++) {
        bool held = false;
        for (int i = 0; i < st->n; i++) held |= st->held[i].seq == q;
        if (!held) missing[nm++] = q;
    }
    if (!nm) return;
    SB w = {0};
    header(n, &w, TL_NACK);
    w_str(&w, topic);
    w_le(&w, (uint64_t)nm, 2);
    for (int i = 0; i < nm; i++) w_le(&w, missing[i], 8);
    node_send(n, &p->addr, now, (uint8_t *)w.p, w.n);
    free(w.p);
}

static void handle_v1(LNode *n, LAddr from_addr, const uint8_t *data, size_t len, double now) {
    Rdr r = {data, len, false};
    const uint8_t *magic = r_take(&r, 2);
    if (r.bad || magic[0] != 'T' || magic[1] != 'L' || r_le(&r, 1) != 1) return;
    uint8_t kind = (uint8_t)r_le(&r, 1);
    uint16_t domain = (uint16_t)r_le(&r, 2);
    uint64_t id = r_le(&r, 8);
    if (r.bad || domain != n->domain || id == n->id) return;
    if (n->transport == TR_UART) from_addr.a = id;
    int base = R.sp;
    switch (kind) {
    case TL_ANNOUNCE: {
        char *name = r_str(&r);
        int count = (int)r_le(&r, 2);
        Endpoint *ends = xmalloc((size_t)(count + 1) * sizeof(Endpoint));
        int ne = 0;
        for (int i = 0; i < count && !r.bad; i++) {
            Endpoint *e = &ends[ne++];
            e->role = (uint8_t)r_le(&r, 1);
            e->topic = r_str(&r);
            e->hash = (uint32_t)r_le(&r, 4);
            e->flags = (uint8_t)r_le(&r, 1);
            e->last_seq = r_le(&r, 8);
        }
        if (r.bad) {
            for (int i = 0; i < ne; i++) free(ends[i].topic);
            free(ends);
            free(name);
            return;
        }
        Peer *known = find_peer(n, id);
        if (!known) {
            TV ev = ev_new("peer_joined");
            push(ev);
            ev_str(ev, "peer", name);
            ev_emit(n, ev);
            R.sp = base;
            n->dirty = true; /* introduce ourselves promptly */
        }
        for (int i = 0; i < ne; i++) {
            Endpoint *e = &ends[i];
            bool is_new = true;
            if (known) for (int k = 0; k < known->n; k++) is_new &= !(known->ends[k].role == e->role && !strcmp(known->ends[k].topic, e->topic));
            Sub *s = e->role == 0 ? find_sub(n, e->topic) : NULL;
            Pub *p = e->role == 1 ? find_pub(n, e->topic) : NULL;
            Sch *mine = s ? s->schema : p ? p->schema : NULL;
            if (mine) {
                uint32_t h = sch_hash(mine);
                if (h != e->hash && h != 0 && e->hash != 0) {
                    bool warned = false;
                    for (int k = 0; k < n->nwarned; k++) warned |= n->warned[k].id == id && !strcmp(n->warned[k].topic, e->topic);
                    if (!warned) {
                        n->warned = xrealloc(n->warned, (size_t)(n->nwarned + 1) * sizeof *n->warned);
                        n->warned[n->nwarned].id = id;
                        n->warned[n->nwarned++].topic = dupstr(e->topic);
                        SB b = {0};
                        sb_puts(&b, "schema mismatch: this node uses ");
                        sch_canon(mine, &b);
                        TV ev = ev_new("incompatible");
                        push(ev);
                        ev_str(ev, "topic", e->topic);
                        ev_str(ev, "peer", name);
                        ev_str(ev, "reason", b.p);
                        free(b.p);
                        ev_emit(n, ev);
                        R.sp = base;
                    }
                    continue;
                }
            }
            if (e->role == 1 && is_new && p && p->latched && p->nh) {
                Held *h = &p->history[p->nh - 1];
                SB w = {0};
                data_packet(n, &w, e->topic, h->seq, now, h->data, h->len);
                node_send(n, &from_addr, now, (uint8_t *)w.p, w.n);
                free(w.p);
            }
            if (e->role == 0 && (e->flags & 1) && s && s->reliable) {
                bool have = false;
                for (int k = 0; k < s->ns; k++) have |= s->streams[k].from == id;
                if (!have) {
                    uint64_t expected = (e->flags & 2) ? (e->last_seq > 1 ? e->last_seq : 1) : e->last_seq + 1;
                    s->streams = xrealloc(s->streams, (size_t)(s->ns + 1) * sizeof(Stream));
                    s->streams[s->ns++] = (Stream){.from = id, .expected = expected};
                }
            }
        }
        if (known) {
            free(known->name);
            free_ends(known);
        } else {
            n->peers = xrealloc(n->peers, (size_t)(n->npeers + 1) * sizeof(Peer));
            int at = n->npeers++;
            while (at > 0 && n->peers[at - 1].id > id) { n->peers[at] = n->peers[at - 1]; at--; }
            known = &n->peers[at];
        }
        *known = (Peer){.id = id, .name = name, .addr = from_addr, .last_seen = now, .ends = ends, .n = ne};
        for (int i = 0; i < ne; i++)
            if (ends[i].role == 0 && (ends[i].flags & 1)) request_missing(n, ends[i].topic, id, ends[i].last_seq, now);
        break;
    }
    case TL_DATA: {
        char *topic = r_str(&r);
        uint64_t seq = r_le(&r, 8);
        double stamp = r_f64(&r);
        const uint8_t *payload = r.p;
        size_t plen = r.n;
        TV v = r_value(&r, 0);
        if (r.bad) { free(topic); return; }
        push(v);
        Peer *p = find_peer(n, id);
        char name[72];
        if (p) { snprintf(name, sizeof name, "%s", p->name); p->last_seen = now; }
        else snprintf(name, sizeof name, "%016llx", (unsigned long long)id);
        deliver(n, topic, id, name, seq, stamp, v, payload, plen - r.n, now, false);
        Sub *s = find_sub(n, topic);
        if (s)
            for (int i = 0; i < s->ns; i++)
                if (s->streams[i].from == id && s->streams[i].n) {
                    uint64_t last = 0;
                    for (int k = 0; k < s->streams[i].n; k++) if (s->streams[i].held[k].seq > last) last = s->streams[i].held[k].seq;
                    request_missing(n, topic, id, last, now);
                }
        free(topic);
        break;
    }
    case TL_NACK: {
        char *topic = r_str(&r);
        int count = (int)r_le(&r, 2);
        Pub *p = find_pub(n, topic);
        for (int i = 0; i < count && !r.bad; i++) {
            uint64_t q = r_le(&r, 8);
            if (!p) continue;
            for (int k = 0; k < p->nh; k++)
                if (p->history[k].seq == q) {
                    SB w = {0};
                    data_packet(n, &w, topic, q, now, p->history[k].data, p->history[k].len);
                    node_send(n, &from_addr, now, (uint8_t *)w.p, w.n);
                    free(w.p);
                }
        }
        free(topic);
        break;
    }
    case TL_REQUEST: {
        char *service = r_str(&r);
        uint64_t req = r_le(&r, 8);
        TV v = r_value(&r, 0);
        if (r.bad || !has_service(n, service)) { free(service); return; } /* someone else's service */
        push(v);
        for (int i = 0; i < n->nanswered; i++)
            if (n->answered[i].id == id && n->answered[i].req == req) {
                node_send(n, &from_addr, now, n->answered[i].pkt, n->answered[i].len);
                free(service);
                R.sp = base;
                return;
            }
        for (int i = 0; i < n->nprogress; i++)
            if (n->in_progress[i].id == id && n->in_progress[i].req == req) { free(service); R.sp = base; return; }
        n->in_progress = xrealloc(n->in_progress, (size_t)(n->nprogress + 1) * sizeof *n->in_progress);
        n->in_progress[n->nprogress].id = id;
        n->in_progress[n->nprogress++].req = req;
        Peer *p = find_peer(n, id);
        TV ev = ev_new("request");
        push(ev);
        ev_str(ev, "service", service);
        dict_set_c(DICT(ev), "id", mk_int((int64_t)req));
        dict_set_c(DICT(ev), "from", mk_int((int64_t)id));
        ev_str(ev, "peer", p ? p->name : "");
        dict_set_c(DICT(ev), "value", v);
        ev_emit(n, ev);
        free(service);
        break;
    }
    case TL_REPLY: {
        uint64_t req = r_le(&r, 8);
        bool ok = r_le(&r, 1) != 0;
        TV v = r_value(&r, 0);
        if (r.bad) return;
        push(v);
        for (int i = 0; i < n->npending; i++)
            if (n->pending[i].req == req) {
                free(n->pending[i].pkt);
                n->pending[i] = n->pending[--n->npending];
                TV ev = ev_new("reply");
                push(ev);
                dict_set_c(DICT(ev), "id", mk_int((int64_t)req));
                dict_set_c(DICT(ev), "ok", mk_bool(ok));
                dict_set_c(DICT(ev), "value", v);
                ev_emit(n, ev);
                break;
            }
        break;
    }
    case TL_BYE: {
        Peer *p = find_peer(n, id);
        if (p) drop_peer(n, p, "left");
        break;
    }
    default: break;
    }
    R.sp = base;
}

#include <ctype.h>
/* ------------------------------------------------ Link security: wire v2 (see src/link_sec.rs)
 *
 * The same protocol as the host: Noise_XX_25519_ChaChaPoly_BLAKE2s handshakes between node
 * identities (prologue "tulpa-link/2" + domain + cipher), then every Link packet sealed with
 * ChaCha20-Poly1305 under per-session keys, explicit 64-bit counters with a 1024-packet replay
 * window, the outer header repeated inside the ciphertext, rekeying every 120 s and sessions
 * refused for sending after 180 s. Plaintext v1 packets are dropped (no downgrade). The
 * primitives come from crypto.c (Monocypher and the BLAKE2 reference code). */

/* The provisioned identity (`tulpa build --link-identity`): the program object defines it; this
 * weak, all-zero definition stands in otherwise. A weak definition, unlike a weak reference,
 * links the same way on ELF and Mach-O. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((weak))
#endif
const uint8_t tulpa_link_identity[32] = {0};
static bool provisioned_identity(void) {
    volatile uint8_t any = 0; /* read the bytes at run time: the linker may have replaced them */
    for (int i = 0; i < 32; i++) any |= ((const volatile uint8_t *)tulpa_link_identity)[i];
    return any != 0;
}

enum { TL_BEACON = 32, TL_HS1, TL_HS2, TL_HS3, TL_SEALED };
#define TS_MAX 12
#define TP_MAX 6
#define TQ_MAX 24
#define TS_REKEY 120.0
#define TS_REJECT 180.0
#define TS_WINDOW 1024u
static const char NOISE_NAME[] = "Noise_XX_25519_ChaChaPoly_BLAKE2s";
static const char CIPHER_NAME[] = "ChaCha20-Poly1305";

typedef struct { uint64_t top, seen, bits[TS_WINDOW / 64]; } TWin;
typedef struct { uint8_t ck[32], h[32], k[32], e[32], epub[32], re[32], rs[32]; bool hask; uint64_t n; } NHS;
typedef struct { bool used, initiator; uint64_t peer; LAddr addr; uint32_t idx, ridx; NHS hs;
                 uint8_t last[200]; size_t lastn; double last_sent, started; } TPend;
typedef struct { bool used, initiator; uint64_t peer; LAddr addr; uint32_t idx, ridx; uint8_t ks[32], kr[32], key[32];
                 uint64_t ctr, sent, recv; TWin win; double created; } TSess;
typedef struct LSec {
    uint8_t priv[32], pub[32];
    int trust; /* 0: keyring + list, 1: any, 2: only the list */
    uint8_t (*keys)[32];
    int nkeys;
    TSess s[TS_MAX];
    TPend p[TP_MAX];
    struct { uint64_t peer; LAddr addr; char name[40]; } map[32]; /* peers */
    int nmap;
    struct { uint64_t peer; LAddr addr; } amap[48]; /* every address a peer was seen at */
    int namap;
    struct { uint64_t peer; uint8_t *data; size_t len; } q[TQ_MAX];
    int nq;
    uint64_t rekeys, rejected, dropped;
    double warned_at, hs1_at;
    char source[120];
} LSec;

static bool addr_eq(const LAddr *a, const LAddr *b) { return a->kind == b->kind && a->a == b->a && a->port == b->port; }
static void put_le(uint8_t *p, uint64_t v, int n) { for (int i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint64_t get_le(const uint8_t *p, int n) { uint64_t v = 0; for (int i = 0; i < n; i++) v |= (uint64_t)p[i] << (8 * i); return v; }
static void hex32(const uint8_t k[32], char out[65]) { for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", k[i]); }
static bool unhex32(const char *s, uint8_t out[32]) {
    if (!strncmp(s, "tlk:", 4)) s += 4;
    for (int i = 0; i < 32; i++) {
        unsigned v;
        if (!isxdigit((unsigned char)s[2 * i]) || !isxdigit((unsigned char)s[2 * i + 1]) || sscanf(s + 2 * i, "%2x", &v) != 1) return false;
        out[i] = (uint8_t)v;
    }
    return s[64] == 0 || isspace((unsigned char)s[64]);
}
static void sec_random(uint8_t *out, size_t n) {
    if (!tulpa_hal_random || tulpa_hal_random(out, n) != 0) fail("link: no secure random source on this board");
}

/* ---- Noise (the spec's HMAC/HKDF over BLAKE2s, CipherState and SymmetricState) */
static void nb_hash2(uint8_t out[32], const uint8_t *a, size_t an, const uint8_t *b, size_t bn) {
    blake2s_state st;
    blake2s_init(&st, 32);
    blake2s_update(&st, a, an);
    if (bn) blake2s_update(&st, b, bn);
    blake2s_final(&st, out, 32);
}
static void nb_hmac(uint8_t out[32], const uint8_t key[32], const uint8_t *d, size_t dn) {
    uint8_t pad[64], inner[32];
    blake2s_state st;
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)((i < 32 ? key[i] : 0) ^ 0x36);
    blake2s_init(&st, 32); blake2s_update(&st, pad, 64); if (dn) blake2s_update(&st, d, dn); blake2s_final(&st, inner, 32);
    for (int i = 0; i < 64; i++) pad[i] = (uint8_t)((i < 32 ? key[i] : 0) ^ 0x5c);
    blake2s_init(&st, 32); blake2s_update(&st, pad, 64); blake2s_update(&st, inner, 32); blake2s_final(&st, out, 32);
    crypto_wipe(pad, sizeof pad); crypto_wipe(inner, sizeof inner); crypto_wipe(&st, sizeof st);
}
static void nb_hkdf(const uint8_t ck[32], const uint8_t *ikm, size_t n, uint8_t o1[32], uint8_t o2[32]) {
    uint8_t t[32], b[33], one = 1;
    nb_hmac(t, ck, ikm, n);
    nb_hmac(o1, t, &one, 1);
    memcpy(b, o1, 32); b[32] = 2;
    nb_hmac(o2, t, b, 33);
    crypto_wipe(t, sizeof t); crypto_wipe(b, sizeof b);
}
static void aead_nonce(uint8_t nonce[12], uint64_t n) { memset(nonce, 0, 4); put_le(nonce + 4, n, 8); }
static void nb_seal(const uint8_t k[32], uint64_t n, const uint8_t *ad, size_t adn, const uint8_t *pt, size_t len, uint8_t *out) {
    uint8_t nonce[12];
    crypto_aead_ctx c;
    aead_nonce(nonce, n);
    crypto_aead_init_ietf(&c, k, nonce);
    crypto_aead_write(&c, out, out + len, ad, adn, pt, len);
    crypto_wipe(&c, sizeof c);
}
static bool nb_open(const uint8_t k[32], uint64_t n, const uint8_t *ad, size_t adn, const uint8_t *ct, size_t len, uint8_t *out) {
    if (len < 16) return false;
    uint8_t nonce[12];
    crypto_aead_ctx c;
    aead_nonce(nonce, n);
    crypto_aead_init_ietf(&c, k, nonce);
    int r = crypto_aead_read(&c, out, ct + len - 16, ad, adn, ct, len - 16);
    crypto_wipe(&c, sizeof c);
    return r == 0;
}
static void hs_mix_hash(NHS *h, const uint8_t *d, size_t n) { uint8_t t[32]; nb_hash2(t, h->h, 32, d, n); memcpy(h->h, t, 32); }
static void hs_mix_key(NHS *h, const uint8_t ikm[32]) {
    uint8_t a[32], b[32];
    nb_hkdf(h->ck, ikm, 32, a, b);
    memcpy(h->ck, a, 32); memcpy(h->k, b, 32);
    h->hask = true; h->n = 0;
    crypto_wipe(a, 32); crypto_wipe(b, 32);
}
static void hs_dh_mix(NHS *h, const uint8_t priv[32], const uint8_t pub[32]) {
    uint8_t ss[32];
    crypto_x25519(ss, priv, pub);
    hs_mix_key(h, ss);
    crypto_wipe(ss, 32);
}
static size_t hs_enc(NHS *h, const uint8_t *pt, size_t n, uint8_t *out) {
    size_t m = n;
    if (h->hask) { nb_seal(h->k, h->n++, h->h, 32, pt, n, out); m = n + 16; }
    else memcpy(out, pt, n);
    hs_mix_hash(h, out, m);
    return m;
}
static long hs_dec(NHS *h, const uint8_t *ct, size_t n, uint8_t *out) {
    size_t m = n;
    if (h->hask) {
        if (!nb_open(h->k, h->n, h->h, 32, ct, n, out)) return -1;
        h->n++; m = n - 16;
    } else memcpy(out, ct, n);
    hs_mix_hash(h, ct, n);
    return (long)m;
}
static void hs_init(NHS *h, LNode *n) {
    memset(h, 0, sizeof *h);
    nb_hash2(h->h, (const uint8_t *)NOISE_NAME, strlen(NOISE_NAME), NULL, 0); /* 33 bytes > HASHLEN: hashed */
    memcpy(h->ck, h->h, 32);
    uint8_t pro[64];
    size_t pn = 0;
    memcpy(pro, "tulpa-link/2", 12); pn = 12;
    put_le(pro + pn, n->domain, 2); pn += 2;
    memcpy(pro + pn, CIPHER_NAME, strlen(CIPHER_NAME)); pn += strlen(CIPHER_NAME);
    hs_mix_hash(h, pro, pn);
}
static void hs_ephemeral(NHS *h) { sec_random(h->e, 32); crypto_x25519_public_key(h->epub, h->e); }

/* ---- keys, trust */
static const char *link_home(char *buf, size_t n) {
#if defined(__linux__) || defined(__APPLE__)
    const char *e = getenv("TULPA_LINK_HOME");
    if (e && *e) { snprintf(buf, n, "%s", e); return buf; }
    const char *home = getenv("HOME");
    snprintf(buf, n, "%s/.tulpa/link", home && *home ? home : ".");
    return buf;
#else
    (void)n; buf[0] = 0; return NULL;
#endif
}
#if defined(__linux__) || defined(__APPLE__)
#include <sys/stat.h>
static bool keyfile_has(const char *name, const uint8_t key[32]) {
    char home[512], path[600], line[256];
    snprintf(path, sizeof path, "%s/%s", link_home(home, sizeof home), name);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool hit = false;
    while (!hit && fgets(line, sizeof line, f)) {
        uint8_t k[32];
        char *p = line;
        while (isspace((unsigned char)*p)) p++;
        if (*p == '#' || strlen(p) < 64) continue;
        if (unhex32(p, k) && !memcmp(k, key, 32)) hit = true;
    }
    fclose(f);
    return hit;
}
static void mkdirs(const char *dir) {
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", dir);
    for (char *p = tmp + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(tmp, 0700); *p = '/'; }
    mkdir(tmp, 0700);
}
/* The host's identity file format: "private <hex>" / "public <hex>" lines, mode 0600. */
static void load_identity_file(LSec *s, const char *path, bool create) {
    struct stat st;
    if (stat(path, &st) != 0) {
        if (!create) fail("link: no identity at %s (run `tulpa link id` to create one)", path);
        uint8_t priv[32], pub[32];
        char hp[65], hq[65], dir[512];
        sec_random(priv, 32);
        crypto_x25519_public_key(pub, priv);
        hex32(priv, hp); hex32(pub, hq);
        snprintf(dir, sizeof dir, "%s", path);
        char *slash = strrchr(dir, '/');
        if (slash) { *slash = 0; mkdirs(dir); }
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) {
            char text[220];
            int len = snprintf(text, sizeof text, "# Tulpa Link identity: keep private\nprivate %s\npublic %s\n", hp, hq);
            bool ok = write(fd, text, (size_t)len) == len;
            close(fd);
            crypto_wipe(text, sizeof text); crypto_wipe(hp, sizeof hp);
            if (!ok) fail("link: cannot write %s", path);
        }
        crypto_wipe(priv, 32);
        load_identity_file(s, path, false); /* ours, or the one another process created first */
        return;
    }
    if (st.st_mode & 077) fail("link: %s is readable by other users (mode %o); run `chmod 600 %s`", path, (unsigned)(st.st_mode & 0777), path);
    FILE *f = fopen(path, "r");
    if (!f) fail("link: cannot read %s", path);
    char line[256];
    bool have = false, pubok = true;
    uint8_t pub[32];
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "private ", 8)) have = unhex32(line + 8, s->priv);
        else if (!strncmp(line, "public ", 7)) pubok = unhex32(line + 7, pub);
    }
    fclose(f);
    crypto_wipe(line, sizeof line);
    if (!have) fail("link: %s has no private key", path);
    crypto_x25519_public_key(s->pub, s->priv);
    if (!pubok || memcmp(pub, s->pub, 32)) fail("link: %s is corrupt (public key doesn't match the private key)", path);
    snprintf(s->source, sizeof s->source, "%s", path);
}
#endif

static bool trusted(LSec *s, const uint8_t key[32], const char **why) {
#if defined(__linux__) || defined(__APPLE__)
    if (keyfile_has("revoked", key)) { *why = "revoked key"; return false; }
#endif
    if (!memcmp(key, s->pub, 32)) return true;
    if (s->trust == 1) return true;
    for (int i = 0; i < s->nkeys; i++) if (!memcmp(key, s->keys[i], 32)) return true;
#if defined(__linux__) || defined(__APPLE__)
    if (s->trust == 0 && keyfile_has("trusted", key)) return true;
#endif
    *why = "untrusted key (trust it with `tulpa link trust <key>`, or list it in trust:)";
    return false;
}

/* ---- sessions */
static uint32_t fresh_idx(LSec *s) {
    for (;;) {
        uint8_t b[4];
        sec_random(b, 4);
        uint32_t v = (uint32_t)get_le(b, 4);
        bool used = v == 0;
        for (int i = 0; i < TS_MAX && !used; i++) used = s->s[i].used && s->s[i].idx == v;
        for (int i = 0; i < TP_MAX && !used; i++) used = s->p[i].used && s->p[i].idx == v;
        if (!used) return v;
    }
}
static TSess *sess_newest(LSec *s, uint64_t peer) {
    TSess *best = NULL;
    for (int i = 0; i < TS_MAX; i++)
        if (s->s[i].used && s->s[i].peer == peer && (!best || s->s[i].created > best->created)) best = &s->s[i];
    return best;
}
static TPend *pend_for(LSec *s, uint64_t peer) {
    for (int i = 0; i < TP_MAX; i++) if (s->p[i].used && s->p[i].peer == peer) return &s->p[i];
    return NULL;
}
static TPend *pend_idx(LSec *s, uint32_t idx) {
    for (int i = 0; i < TP_MAX; i++) if (s->p[i].used && s->p[i].idx == idx) return &s->p[i];
    return NULL;
}
static TPend *pend_alloc(LSec *s) {
    TPend *old = &s->p[0];
    for (int i = 0; i < TP_MAX; i++) {
        if (!s->p[i].used) return &s->p[i];
        if (s->p[i].started < old->started) old = &s->p[i];
    }
    crypto_wipe(old, sizeof *old); /* full: the oldest attempt gives way */
    return old;
}
static const char *peer_name(LSec *s, uint64_t peer, char *buf, size_t n) {
    for (int i = 0; i < s->nmap; i++) if (s->map[i].peer == peer && s->map[i].name[0]) return s->map[i].name;
    snprintf(buf, n, "%016llx", (unsigned long long)peer);
    return buf;
}
static void addr_add(LSec *s, uint64_t peer, const LAddr *a);
static void map_set(LSec *s, uint64_t peer, const LAddr *a, const char *name) {
    int at = -1;
    for (int i = 0; i < s->nmap; i++) if (s->map[i].peer == peer) at = i;
    if (at < 0) {
        if (s->nmap < 32) at = s->nmap++;
        else { at = 0; }
        memset(&s->map[at], 0, sizeof s->map[at]);
        s->map[at].peer = peer;
    }
    if (a) { s->map[at].addr = *a; addr_add(s, peer, a); }
    if (name) snprintf(s->map[at].name, sizeof s->map[at].name, "%s", name);
}
static void addr_add(LSec *s, uint64_t peer, const LAddr *a) {
    for (int i = 0; i < s->namap; i++)
        if (addr_eq(&s->amap[i].addr, a)) { s->amap[i].peer = peer; return; }
    if (s->namap == 48) { memmove(&s->amap[0], &s->amap[1], 47 * sizeof s->amap[0]); s->namap--; }
    s->amap[s->namap].peer = peer;
    s->amap[s->namap++].addr = *a;
}
static bool map_peer(LSec *s, const LAddr *a, uint64_t *peer) {
    for (int i = 0; i < s->namap; i++) if (addr_eq(&s->amap[i].addr, a)) { *peer = s->amap[i].peer; return true; }
    return false;
}
static void sec_event(LNode *n, const char *kind, uint64_t peer, const uint8_t *key, const char *reason) {
    char buf[20], kh[65];
    TV ev = ev_new(kind);
    push(ev);
    ev_str(ev, "peer", peer_name(n->sec, peer, buf, sizeof buf));
    if (key) { hex32(key, kh); ev_str(ev, "key", kh); }
    if (reason) ev_str(ev, "reason", reason);
    ev_emit(n, ev);
    R.sp--;
}
static void sec_header(LNode *n, uint8_t *p, uint8_t kind) {
    p[0] = 'T'; p[1] = 'L'; p[2] = 2; p[3] = kind;
    put_le(p + 4, n->domain, 2);
    put_le(p + 6, n->id, 8);
}

static bool sec_seal_send(LNode *n, TSess *t, const uint8_t *inner, size_t len, double now) {
    if (now - t->created > TS_REJECT || len + 50 > TL_MAX_PACKET + 64) return false;
    size_t hl = 34, pl = hl + len;
    uint8_t *plain = xmalloc(pl), *pkt = xmalloc(hl + pl + 16);
    sec_header(n, plain, TL_SEALED);
    put_le(plain + 14, t->peer, 8);
    put_le(plain + 22, t->ridx, 4);
    put_le(plain + 26, t->ctr, 8);
    memcpy(plain + hl, inner, len);
    memcpy(pkt, plain, hl);
    nb_seal(t->ks, t->ctr, NULL, 0, plain, pl, pkt + hl);
    t->ctr++;
    t->sent++;
    raw_send(n, &t->addr, now, pkt, hl + pl + 16);
    free(plain); free(pkt);
    return true;
}

static void sec_start(LNode *n, uint64_t peer, const LAddr *addr, double now) {
    LSec *s = n->sec;
    if (pend_for(s, peer)) return;
    TPend *p = pend_alloc(s);
    memset(p, 0, sizeof *p);
    p->used = p->initiator = true;
    p->peer = peer; p->addr = *addr; p->idx = fresh_idx(s);
    p->started = p->last_sent = now;
    hs_init(&p->hs, n);
    hs_ephemeral(&p->hs);
    uint8_t *m = p->last;
    sec_header(n, m, TL_HS1);
    put_le(m + 14, peer, 8);
    put_le(m + 22, p->idx, 4);
    memcpy(m + 26, p->hs.epub, 32);
    hs_mix_hash(&p->hs, p->hs.epub, 32);
    hs_enc(&p->hs, NULL, 0, m + 58); /* empty payload */
    p->lastn = 58;
    raw_send(n, addr, now, m, p->lastn);
}

static void sec_established(LNode *n, TPend *p, double now) {
    LSec *s = n->sec;
    TSess *slot = NULL, *oldest = NULL;
    for (int i = 0; i < TS_MAX; i++) {
        if (!s->s[i].used) { slot = &s->s[i]; break; }
        if (!oldest || s->s[i].created < oldest->created) oldest = &s->s[i];
    }
    if (!slot) slot = oldest;
    bool first = sess_newest(s, p->peer) == NULL;
    memset(slot, 0, sizeof *slot);
    uint8_t k1[32], k2[32];
    nb_hkdf(p->hs.ck, NULL, 0, k1, k2);
    memcpy(slot->ks, p->initiator ? k1 : k2, 32);
    memcpy(slot->kr, p->initiator ? k2 : k1, 32);
    crypto_wipe(k1, 32); crypto_wipe(k2, 32);
    slot->used = true; slot->initiator = p->initiator;
    slot->peer = p->peer; slot->addr = p->addr; slot->idx = p->idx; slot->ridx = p->ridx;
    memcpy(slot->key, p->hs.rs, 32);
    slot->created = now;
    map_set(s, p->peer, &p->addr, NULL);
    crypto_wipe(p, sizeof *p);
    if (first) sec_event(n, "peer_authenticated", slot->peer, slot->key, NULL);
    for (int i = 0; i < s->nq;) {
        if (s->q[i].peer == slot->peer) {
            sec_seal_send(n, slot, s->q[i].data, s->q[i].len, now);
            free(s->q[i].data);
            s->q[i] = s->q[--s->nq];
        } else i++;
    }
}

static void sec_reject(LNode *n, uint64_t peer, const uint8_t *key, const char *why, double now) {
    n->sec->rejected++;
    if (now - n->sec->warned_at < 5.0) return;
    n->sec->warned_at = now;
    sec_event(n, "peer_rejected", peer, key, why);
}

static void sec_send_to(LNode *n, const LAddr *to, const uint8_t *inner, size_t len, double now) {
    LSec *s = n->sec;
    uint64_t peer;
    if (!map_peer(s, to, &peer)) { s->dropped++; return; }
    TSess *t = sess_newest(s, peer);
    if (t && sec_seal_send(n, t, inner, len, now)) return;
    int mine = 0, first = -1;
    for (int i = 0; i < s->nq; i++) if (s->q[i].peer == peer) { mine++; if (first < 0) first = i; }
    if (s->nq >= TQ_MAX || mine >= 8) { /* drop that peer's oldest (or anyone's) */
        int k = first >= 0 ? first : 0;
        free(s->q[k].data);
        memmove(&s->q[k], &s->q[k + 1], (size_t)(s->nq - k - 1) * sizeof s->q[0]);
        s->nq--;
        s->dropped++;
    }
    s->q[s->nq].peer = peer; s->q[s->nq].data = dupbytes(inner, len); s->q[s->nq].len = len; s->nq++;
    if (n->id < peer) sec_start(n, peer, to, now);
}

static void sec_broadcast(LNode *n, const uint8_t *inner, size_t len, double now) {
    LSec *s = n->sec;
    uint8_t b[14 + 1 + 255];
    size_t nl = strlen(n->name);
    if (nl > 255) nl = 255;
    sec_header(n, b, TL_BEACON);
    b[14] = (uint8_t)nl;
    memcpy(b + 15, n->name, nl);
    raw_send(n, NULL, now, b, 15 + nl);
    for (int i = 0; i < s->nmap; i++) {
        TSess *t = sess_newest(s, s->map[i].peer);
        if (t) sec_seal_send(n, t, inner, len, now);
    }
}

static void node_send(LNode *n, const LAddr *to, double now, const uint8_t *data, size_t len) {
    if (!n->sec) raw_send(n, to, now, data, len);
    else if (to) sec_send_to(n, to, data, len, now);
    else sec_broadcast(n, data, len, now);
}

static bool win_accept(TWin *w, uint64_t c) {
    if (w->seen > 0 && c + TS_WINDOW <= w->top) return false;
    if (w->seen == 0 || c > w->top) {
        uint64_t shift = w->seen == 0 ? TS_WINDOW : c - w->top;
        if (shift >= TS_WINDOW) memset(w->bits, 0, sizeof w->bits);
        else
            for (uint64_t k = 0; k < shift; k++) {
                uint64_t i = (w->top + 1) % TS_WINDOW;
                w->bits[i / 64] &= ~(1ULL << (i % 64));
                w->top++;
            }
        w->top = c;
        w->seen++;
        w->bits[(c % TS_WINDOW) / 64] |= 1ULL << (c % 64);
        return true;
    }
    uint64_t i = c % TS_WINDOW;
    if (w->bits[i / 64] & (1ULL << (i % 64))) return false;
    w->bits[i / 64] |= 1ULL << (i % 64);
    w->seen++;
    return true;
}

static void handle(LNode *n, LAddr from, const uint8_t *data, size_t len, double now) {
    if (len < 14 || data[0] != 'T' || data[1] != 'L') return;
    uint8_t ver = data[2], kind = data[3];
    uint16_t domain = (uint16_t)get_le(data + 4, 2);
    uint64_t sender = get_le(data + 6, 8);
    if (!n->sec) { if (ver == 1) handle_v1(n, from, data, len, now); return; }
    if (domain != n->domain || sender == n->id) return;
    LSec *s = n->sec;
    if (n->transport == TR_UART) from.a = sender;
    if (ver != 2) {
        s->dropped++;
        if (now - s->warned_at >= 5.0) {
            s->warned_at = now;
            sec_event(n, "insecure_peer", sender, NULL, "plaintext Link v1 packet refused: this node requires encryption");
        }
        return;
    }
    const uint8_t *b = data + 14;
    size_t bn = len - 14;
    uint8_t tmp[256];
    switch (kind) {
    case TL_BEACON: {
        char name[40] = "";
        if (bn >= 1 && bn >= 1u + b[0]) { size_t k = b[0] < 39 ? b[0] : 39; memcpy(name, b + 1, k); name[k] = 0; }
        map_set(s, sender, &from, name[0] ? name : NULL);
        if (!sess_newest(s, sender) && n->id < sender) sec_start(n, sender, &from, now);
        break;
    }
    case TL_HS1: { /* [to][sender_idx][e] */
        if (bn < 12 + 32 || get_le(b, 8) != n->id) return;
        TPend *mine = pend_for(s, sender);
        if (mine && !mine->initiator && !memcmp(mine->hs.re, b + 12, 32)) { /* a retransmission: same reply */
            raw_send(n, &from, now, mine->last, mine->lastn);
            return;
        }
        if (now - s->hs1_at < 0.05) return;
        s->hs1_at = now;
        if (mine) {
            if (n->id < sender && mine->initiator) return; /* simultaneous: the lower id's handshake wins */
            crypto_wipe(mine, sizeof *mine);
        }
        TPend *p = pend_alloc(s);
        memset(p, 0, sizeof *p);
        hs_init(&p->hs, n);
        memcpy(p->hs.re, b + 12, 32);
        hs_mix_hash(&p->hs, p->hs.re, 32);
        if (hs_dec(&p->hs, b + 44, bn - 44, tmp) < 0) { crypto_wipe(p, sizeof *p); return; }
        p->used = true; p->initiator = false;
        p->peer = sender; p->addr = from; p->idx = fresh_idx(s); p->ridx = (uint32_t)get_le(b + 8, 4);
        p->started = p->last_sent = now;
        /* <- e, ee, s, es + our name */
        hs_ephemeral(&p->hs);
        uint8_t *m = p->last;
        sec_header(n, m, TL_HS2);
        put_le(m + 14, sender, 8);
        put_le(m + 22, p->idx, 4);
        put_le(m + 26, p->ridx, 4);
        size_t at = 30;
        memcpy(m + at, p->hs.epub, 32); hs_mix_hash(&p->hs, p->hs.epub, 32); at += 32;
        hs_dh_mix(&p->hs, p->hs.e, p->hs.re);
        at += hs_enc(&p->hs, s->pub, 32, m + at);
        hs_dh_mix(&p->hs, s->priv, p->hs.re);
        size_t nl = strlen(n->name); if (nl > 64) nl = 64;
        at += hs_enc(&p->hs, (const uint8_t *)n->name, nl, m + at);
        p->lastn = at;
        raw_send(n, &from, now, m, at);
        break;
    }
    case TL_HS2: { /* [to][sender_idx][receiver_idx = ours][e][s][payload] */
        if (bn < 16 + 32 + 48 + 16 || get_le(b, 8) != n->id) return;
        TPend *p = pend_idx(s, (uint32_t)get_le(b + 12, 4));
        if (!p || !p->initiator || p->peer != sender) return;
        NHS h = p->hs; /* work on a copy: a forged reply mustn't spoil the real handshake */
        const uint8_t *m = b + 16;
        size_t mn = bn - 16;
        memcpy(h.re, m, 32); hs_mix_hash(&h, h.re, 32);
        hs_dh_mix(&h, h.e, h.re);
        if (hs_dec(&h, m + 32, 48, h.rs) != 32) { sec_reject(n, sender, NULL, "handshake failed (different cipher, domain or protocol?)", now); crypto_wipe(&h, sizeof h); return; }
        hs_dh_mix(&h, h.e, h.rs);
        long pl = hs_dec(&h, m + 80, mn - 80, tmp);
        if (pl < 0) { sec_reject(n, sender, NULL, "handshake failed", now); crypto_wipe(&h, sizeof h); return; }
        char name[40];
        size_t k = (size_t)pl < 39 ? (size_t)pl : 39;
        memcpy(name, tmp, k); name[k] = 0;
        map_set(s, sender, NULL, name);
        const char *why = NULL;
        if (!trusted(s, h.rs, &why)) { sec_reject(n, sender, h.rs, why, now); crypto_wipe(&h, sizeof h); crypto_wipe(p, sizeof *p); return; }
        /* -> s, se + our name */
        uint8_t out[200];
        sec_header(n, out, TL_HS3);
        put_le(out + 14, sender, 8);
        put_le(out + 22, (uint32_t)get_le(b + 8, 4), 4);
        size_t at = 26;
        at += hs_enc(&h, s->pub, 32, out + at);
        hs_dh_mix(&h, s->priv, h.re);
        size_t nl = strlen(n->name); if (nl > 64) nl = 64;
        at += hs_enc(&h, (const uint8_t *)n->name, nl, out + at);
        p->hs = h;
        crypto_wipe(&h, sizeof h);
        p->ridx = (uint32_t)get_le(b + 8, 4);
        p->addr = from;
        raw_send(n, &from, now, out, at);
        sec_established(n, p, now);
        break;
    }
    case TL_HS3: { /* [to][receiver_idx = ours][s][payload] */
        if (bn < 12 + 48 + 16 || get_le(b, 8) != n->id) return;
        TPend *p = pend_idx(s, (uint32_t)get_le(b + 8, 4));
        if (!p || p->initiator || p->peer != sender) return;
        NHS h = p->hs;
        if (hs_dec(&h, b + 12, 48, h.rs) != 32) { sec_reject(n, sender, NULL, "handshake failed", now); crypto_wipe(&h, sizeof h); crypto_wipe(p, sizeof *p); return; }
        hs_dh_mix(&h, h.e, h.rs);
        long pl = hs_dec(&h, b + 60, bn - 60, tmp);
        if (pl < 0) { sec_reject(n, sender, NULL, "handshake failed", now); crypto_wipe(&h, sizeof h); crypto_wipe(p, sizeof *p); return; }
        char name[40];
        size_t k = (size_t)pl < 39 ? (size_t)pl : 39;
        memcpy(name, tmp, k); name[k] = 0;
        map_set(s, sender, NULL, name);
        const char *why = NULL;
        if (!trusted(s, h.rs, &why)) { sec_reject(n, sender, h.rs, why, now); crypto_wipe(&h, sizeof h); crypto_wipe(p, sizeof *p); return; }
        p->hs = h;
        crypto_wipe(&h, sizeof h);
        p->addr = from;
        sec_established(n, p, now);
        break;
    }
    case TL_SEALED: { /* [to][receiver_idx][ctr][ciphertext of header ++ inner] */
        if (bn < 20 + 16 || get_le(b, 8) != n->id) return;
        uint32_t idx = (uint32_t)get_le(b + 8, 4);
        uint64_t ctr = get_le(b + 12, 8);
        TSess *t = NULL;
        for (int i = 0; i < TS_MAX; i++) if (s->s[i].used && s->s[i].idx == idx) t = &s->s[i];
        if (!t || t->peer != sender || now - t->created > TS_REJECT + 10.0) { s->dropped++; return; }
        size_t hl = 34, cn = len - hl;
        uint8_t *plain = xmalloc(cn);
        if (!nb_open(t->kr, ctr, NULL, 0, data + hl, cn, plain) || cn - 16 < hl || memcmp(plain, data, hl) || !win_accept(&t->win, ctr)) {
            s->dropped++;
            free(plain);
            return;
        }
        t->recv++;
        if (!addr_eq(&t->addr, &from)) { t->addr = from; map_set(s, sender, &from, NULL); } /* authenticated roaming */
        handle_v1(n, from, plain + hl, cn - 16 - hl, now);
        free(plain);
        break;
    }
    default: break;
    }
}

static void sec_tick(LNode *n, double now) {
    LSec *s = n->sec;
    for (int i = 0; i < TP_MAX; i++) {
        TPend *p = &s->p[i];
        if (!p->used) continue;
        if (now - p->started > 5.0) crypto_wipe(p, sizeof *p);
        else if (p->initiator && now - p->last_sent >= 0.25) { p->last_sent = now; raw_send(n, &p->addr, now, p->last, p->lastn); }
    }
    for (int i = 0; i < TS_MAX; i++) {
        TSess *t = &s->s[i];
        if (!t->used) continue;
        if (now - t->created > TS_REJECT + 10.0) { crypto_wipe(t, sizeof *t); continue; }
        double age = now - t->created;
        if (sess_newest(s, t->peer) == t && ((age > TS_REKEY && t->initiator) || age > TS_REKEY + 30.0) && !pend_for(s, t->peer)) {
            s->rekeys++;
            sec_start(n, t->peer, &t->addr, now);
        }
    }
}

static void sec_forget(LNode *n, uint64_t peer) {
    LSec *s = n->sec;
    if (!s) return;
    for (int i = 0; i < TS_MAX; i++) if (s->s[i].used && s->s[i].peer == peer) crypto_wipe(&s->s[i], sizeof s->s[i]);
    for (int i = 0; i < TP_MAX; i++) if (s->p[i].used && s->p[i].peer == peer) crypto_wipe(&s->p[i], sizeof s->p[i]);
    for (int i = 0; i < s->nq;) if (s->q[i].peer == peer) { free(s->q[i].data); s->q[i] = s->q[--s->nq]; } else i++;
}

/* security: "required" | "off" (default required on udp and uart, off on the sim network),
 * trust: "keyring" | "any" | [keys], identity: path (hosted builds), cipher: "chacha20-poly1305". */
static bool opt(int argc, TV *argv, int i, const char *key, TV *out);
static void sec_setup(LNode *n, int argc, TV *argv) {
    TV tv;
    bool on = n->transport != TR_SIM;
#if defined(__linux__) || defined(__APPLE__)
    const char *env = getenv("TULPA_LINK_SECURITY");
    if (env && !strcmp(env, "off") && on) { on = false; fprintf(stderr, "warning: TULPA_LINK_SECURITY=off: Tulpa Link traffic is unencrypted and unauthenticated\n"); }
    if (env && !strcmp(env, "required")) on = true;
#endif
    if (opt(argc, argv, 1, "security", &tv) && tv.t != T_NIL) {
        if (tv.t == T_BOOL) on = truthy(tv);
        else if (tv.t == T_STR && !strcmp(STR(tv)->s, "off")) on = false;
        else if (tv.t == T_STR && !strcmp(STR(tv)->s, "required")) on = true;
        else fail("link: security must be \"required\" or \"off\"");
    }
    if (!on) return;
    if (opt(argc, argv, 1, "cipher", &tv) && tv.t == T_STR) {
        const char *c = STR(tv)->s;
        if (strcmp(c, "chacha20-poly1305") && strcmp(c, "chachapoly") && strcmp(c, "chacha"))
            fail("link: firmware nodes use chacha20-poly1305 (AES-GCM is host-only; use the default cipher on both sides)");
    }
    LSec *s = xmalloc(sizeof(LSec));
    memset(s, 0, sizeof *s);
    if (opt(argc, argv, 1, "trust", &tv)) {
        if (tv.t == T_STR && !strcmp(STR(tv)->s, "any")) s->trust = 1;
        else if (tv.t == T_STR && !strcmp(STR(tv)->s, "keyring")) s->trust = 0;
        else if (tv.t == T_LIST) {
            s->trust = 2;
            s->nkeys = (int)LIST(tv)->n;
            s->keys = xmalloc((size_t)(s->nkeys + 1) * 32);
            for (int i = 0; i < s->nkeys; i++) {
                TV k = LIST(tv)->v[i];
                if (k.t != T_STR || !unhex32(STR(k)->s, s->keys[i])) fail("link: trust keys are 64 hex digits");
            }
        } else if (tv.t != T_NIL) fail("link: trust must be \"keyring\", \"any\" or a list of keys");
    }
    if (!tulpa_hal_random) fail("link: this board's HAL has no tulpa_hal_random(); secure nodes need a random source");
    TV idv;
    bool have_path = opt(argc, argv, 1, "identity", &idv) && idv.t == T_STR;
    if (!have_path && provisioned_identity()) {
        /* volatile: some compilers (clang 14) fold reads of a weak const to its zero initializer */
        for (int i = 0; i < 32; i++) s->priv[i] = ((const volatile uint8_t *)tulpa_link_identity)[i];
        crypto_x25519_public_key(s->pub, s->priv);
        snprintf(s->source, sizeof s->source, "provisioned (tulpa build --link-identity)");
    } else {
#if defined(__linux__) || defined(__APPLE__)
        char home[512], path[600];
        if (have_path) snprintf(path, sizeof path, "%s", STR(idv)->s);
        else snprintf(path, sizeof path, "%s/identity.key", link_home(home, sizeof home));
        load_identity_file(s, path, true);
#else
        fail("link: no Link identity on this board; build with `tulpa build --link-identity <key file>` "
             "(or TULPA_LINK_IDENTITY=<key file>), or use security: \"off\" here and on its peers");
#endif
    }
    n->sec = s;
}

static void uart_pump(LNode *n, double now) {
    uint8_t chunk[64];
    for (int rounds = 0; rounds < 256; rounds++) {
        int avail = tulpa_hal_uart_available(&n->uart);
        if (avail <= 0) break;
        int got = tulpa_hal_uart_read(&n->uart, chunk, (size_t)(avail < 64 ? avail : 64));
        if (got <= 0) break;
        for (int i = 0; i < got; i++) {
            if (chunk[i] != 0) {
                if (n->rxn < TL_MAX_PACKET + 64) n->rx[n->rxn++] = chunk[i];
                continue;
            }
            /* end of frame: undo COBS in place */
            size_t in = 0, out = 0, fn = n->rxn;
            n->rxn = 0;
            bool ok = fn > 0;
            while (ok && in < fn) {
                uint8_t code = n->rx[in++];
                if (in + code - 1 > fn) { ok = false; break; }
                for (uint8_t k = 1; k < code; k++) n->rx[out++] = n->rx[in++];
                if (code != 0xff && in < fn) n->rx[out++] = 0;
            }
            if (!ok || out < 10) continue;
            uint16_t want = (uint16_t)(n->rx[out - 2] | (n->rx[out - 1] << 8));
            if (crc16(n->rx, out - 2) != want) continue;
            uint64_t dest = 0;
            for (int k = 0; k < 8; k++) dest |= (uint64_t)n->rx[k] << (8 * k);
            if (dest != 0 && dest != n->id) continue;
            LAddr from = {.kind = TR_UART};
            uint8_t *pkt = dupbytes(n->rx + 8, out - 10);
            handle(n, from, pkt, out - 10, now);
            free(pkt);
        }
    }
}

static void pump(LNode *n, double now) {
    if (n->closed) return;
    if (n->transport == TR_SIM) {
        for (;;) { /* due packets, oldest first */
            int best = -1;
            for (int i = 0; i < SIM.nq; i++) {
                struct SimPkt *p = &SIM.queue[i];
                if (p->to != n->sim_addr || p->at > now + 1e-12) continue;
                if (best < 0 || p->at < SIM.queue[best].at || (p->at == SIM.queue[best].at && p->order < SIM.queue[best].order)) best = i;
            }
            if (best < 0) break;
            struct SimPkt p = SIM.queue[best];
            memmove(&SIM.queue[best], &SIM.queue[best + 1], (size_t)(SIM.nq - best - 1) * sizeof p);
            SIM.nq--;
            LAddr from = {.kind = TR_SIM, .a = p.from};
            handle(n, from, p.data, p.len, now);
            free(p.data);
        }
    } else if (n->transport == TR_UART) uart_pump(n, now);
#ifdef TULPA_LINK_UDP
    else {
        static uint8_t buf[TL_MAX_PACKET];
        for (int k = 0; k < 256; k++) {
            struct sockaddr_in sa;
            socklen_t sl = sizeof sa;
            ssize_t got = recvfrom(n->sock, buf, sizeof buf, 0, (struct sockaddr *)&sa, &sl);
            if (got <= 0) break;
            LAddr from = {.kind = TR_UDP, .a = ntohl(sa.sin_addr.s_addr), .port = ntohs(sa.sin_port)};
            handle(n, from, buf, (size_t)got, now);
        }
    }
#endif
    if (n->sec) sec_tick(n, now);
    if (n->dirty || now - n->last_announce >= 0.25) announce(n, now);
    for (int i = 0; i < n->npending; i++) {
        Pending *p = &n->pending[i];
        if (now - p->last >= 0.05 && p->tries < 40) {
            p->last = now;
            p->tries++;
            node_send(n, &p->addr, now, p->pkt, p->len);
        }
    }
    for (int i = n->npeers - 1; i >= 0; i--)
        if (now - n->peers[i].last_seen > 1.5) drop_peer(n, &n->peers[i], "timeout");
    for (int i = 0; i < n->nsubs; i++) {
        Sub *s = &n->subs[i];
        if (s->has_deadline && s->has_rx && !s->missed && now - s->last_rx > s->deadline) {
            s->missed = true;
            TV ev = ev_new("deadline");
            push(ev);
            ev_str(ev, "topic", s->topic);
            dict_set_c(DICT(ev), "age", mk_float(now - s->last_rx));
            ev_emit(n, ev);
            R.sp--;
        }
    }
}

/* ------------------------------------------------ tlink:: natives */

static LNode *node_arg(int argc, TV *argv) {
    if (argc < 1 || argv[0].t != T_NATIVE || ((Native *)argv[0].u.o)->kind != N_LINK) fail("link: expected a node handle");
    return (LNode *)((Native *)argv[0].u.o)->d.ptr;
}
static const char *text_arg(int argc, TV *argv, int i, const char *what) {
    if (argc <= i || argv[i].t != T_STR) fail("link: %s must be a string", what);
    return STR(argv[i])->s;
}
static bool opt(int argc, TV *argv, int i, const char *key, TV *out) {
    if (argc <= i || argv[i].t != T_DICT) return false;
    int ix = dict_find_c(DICT(argv[i]), key);
    if (ix < 0) return false;
    *out = DICT(argv[i])->v[ix];
    return true;
}
static bool opt_num(int argc, TV *argv, int i, const char *key, double *out) {
    TV v;
    if (!opt(argc, argv, i, key, &v)) return false;
    if (v.t == T_QTY) { *out = QTY(v)->si; return true; }
    return as_f64(v, out);
}
static uint64_t fnv64(const char *s) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 0x00000100000001b3ULL;
    return h;
}

B(tl_node) {
    const char *name = text_arg(argc, argv, 0, "the node name");
    double domain = 0;
    opt_num(argc, argv, 1, "domain", &domain);
    TV tv;
    char kind[16] = "";
    if (opt(argc, argv, 1, "transport", &tv) && tv.t == T_STR) snprintf(kind, sizeof kind, "%s", STR(tv)->s);
    if (!*kind) {
#if defined(__linux__) || defined(__APPLE__)
        const char *env = getenv("TULPA_LINK");
        if (env) snprintf(kind, sizeof kind, "%s", env);
#endif
        if (!*kind) {
#ifdef TULPA_LINK_UDP
            snprintf(kind, sizeof kind, "%s", tulpa_sim_gpio_level ? "sim" : "udp");
#else
            snprintf(kind, sizeof kind, "sim");
#endif
        }
    }
    LNode *n = xmalloc(sizeof(LNode));
    memset(n, 0, sizeof *n);
    n->name = dupstr(name);
    n->domain = (uint16_t)domain;
    n->last_announce = -1.0;
    n->dirty = true;
    n->sock = -1;
    if (!strcmp(kind, "sim")) {
        n->transport = TR_SIM;
        n->sim_addr = ++SIM.next;
        SIM.nodes = xrealloc(SIM.nodes, (size_t)(SIM.nnodes + 1) * sizeof *SIM.nodes);
        SIM.nodes[SIM.nnodes].addr = n->sim_addr;
        SIM.nodes[SIM.nnodes++].domain = n->domain;
        n->id = fnv64(name) ^ ((uint64_t)n->sim_addr << 48);
    } else if (!strcmp(kind, "uart") || !strcmp(kind, "serial")) {
        TV port;
        double baud = 115200;
        if (!opt(argc, argv, 1, "port", &port) || port.t != T_STR) fail("link: the uart transport needs a port, e.g. {transport: \"uart\", port: \"uart0\"}");
        opt_num(argc, argv, 1, "baud", &baud);
        n->transport = TR_UART;
        n->rx = xmalloc(TL_MAX_PACKET + 64);
        tulpa_uart_open(&n->uart, dupstr(STR(port)->s), (int32_t)baud);
        n->id = fnv64(name) ^ ((tulpa_hal_micros() | 1) * 0x9e3779b97f4a7c15ULL);
    } else if (!strcmp(kind, "udp")) {
#ifdef TULPA_LINK_UDP
        if (n->domain > 200) fail("link: UDP domains are 0..=200");
        n->transport = TR_UDP;
        n->base = (uint16_t)(TL_PORT_BASE + n->domain * TL_PORTS);
        n->sock = socket(AF_INET, SOCK_DGRAM, 0);
        if (n->sock < 0) fail("link: cannot open a UDP socket (is the network up?)");
        bool bound = false;
        for (int k = 0; k < TL_PORTS && !bound; k++) {
            struct sockaddr_in sa;
            memset(&sa, 0, sizeof sa);
            sa.sin_family = AF_INET;
            sa.sin_addr.s_addr = htonl(INADDR_ANY);
            sa.sin_port = htons((uint16_t)(n->base + k));
            if (bind(n->sock, (struct sockaddr *)&sa, sizeof sa) == 0) { bound = true; n->port = (uint16_t)(n->base + k); }
        }
        if (!bound) {
            close(n->sock);
            fail("link: no free UDP port in %d..%d (too many nodes on this host)", n->base, n->base + TL_PORTS);
        }
        fcntl(n->sock, F_SETFL, fcntl(n->sock, F_GETFL, 0) | O_NONBLOCK);
        int yes = 1;
        setsockopt(n->sock, SOL_SOCKET, SO_BROADCAST, &yes, sizeof yes);
        TV peers;
        if (opt(argc, argv, 1, "peers", &peers) && peers.t == T_LIST)
            for (uint32_t i = 0; i < LIST(peers)->n && n->nextra < 8; i++) {
                char host[48];
                show_buf(LIST(peers)->v[i], host, sizeof host);
                struct in_addr ia;
                if (inet_pton(AF_INET, host, &ia) != 1) fail("link: peer '%s' is not an IP address", host);
                n->extra[n->nextra++] = ntohl(ia.s_addr);
            }
        n->id = fnv64(name) ^ (((tulpa_hal_micros() | 1) ^ ((uint64_t)n->port << 32)) * 0x9e3779b97f4a7c15ULL);
#else
        fail("link: this board has no network stack; use {transport: \"uart\", port: ...} with `tulpa link bridge`");
#endif
    } else fail("link: unknown transport '%s' (use \"sim\", \"udp\" or \"uart\")", kind);
    Native *h = native_new(N_LINK);
    h->d.ptr = n;
    n->owner = h;
    TV hv = mk_obj(&h->h);
    push(hv);
    h->extra = mk_obj(&list_new(0)->h);
    R.sp--;
    sec_setup(n, argc, argv);
    announce(n, now_secs());
    return hv;
}
B(tl_advertise) {
    LNode *n = node_arg(argc, argv);
    const char *topic = text_arg(argc, argv, 1, "the topic name");
    Sch *schema = sch_parse(argc > 2 ? argv[2] : NIL);
    Pub *p = find_pub(n, topic);
    if (p) {
        if (sch_hash(p->schema) != sch_hash(schema)) {
            SB b = {0};
            sch_canon(p->schema, &b);
            char canon[120];
            snprintf(canon, sizeof canon, "%s", b.p);
            free(b.p);
            fail("link: '%s' is already advertised as %s", topic, canon);
        }
        return NIL;
    }
    TV f;
    double keep = 32;
    opt_num(argc, argv, 3, "keep", &keep);
    n->pubs = xrealloc(n->pubs, (size_t)(n->npubs + 1) * sizeof(Pub));
    int at = n->npubs++;
    while (at > 0 && strcmp(n->pubs[at - 1].topic, topic) > 0) { n->pubs[at] = n->pubs[at - 1]; at--; }
    n->pubs[at] = (Pub){.topic = dupstr(topic), .schema = schema, .keep = keep < 1 ? 1 : (int)keep,
                        .reliable = opt(argc, argv, 3, "reliable", &f) && truthy(f),
                        .latched = opt(argc, argv, 3, "latched", &f) && truthy(f)};
    n->dirty = true;
    return NIL;
}
B(tl_subscribe) {
    LNode *n = node_arg(argc, argv);
    const char *topic = text_arg(argc, argv, 1, "the topic name");
    Sch *schema = sch_parse(argc > 2 ? argv[2] : NIL);
    Sub *s = find_sub(n, topic);
    if (s) {
        if (sch_hash(s->schema) != sch_hash(schema)) {
            SB b = {0};
            sch_canon(s->schema, &b);
            char canon[120];
            snprintf(canon, sizeof canon, "%s", b.p);
            free(b.p);
            fail("link: '%s' is already subscribed as %s", topic, canon);
        }
        return NIL;
    }
    TV f;
    double deadline = 0;
    bool has_deadline = opt_num(argc, argv, 3, "deadline", &deadline);
    n->subs = xrealloc(n->subs, (size_t)(n->nsubs + 1) * sizeof(Sub));
    int at = n->nsubs++;
    while (at > 0 && strcmp(n->subs[at - 1].topic, topic) > 0) { n->subs[at] = n->subs[at - 1]; at--; }
    n->subs[at] = (Sub){.topic = dupstr(topic), .schema = schema, .reliable = opt(argc, argv, 3, "reliable", &f) && truthy(f),
                        .has_deadline = has_deadline, .deadline = deadline};
    n->dirty = true;
    return NIL;
}
B(tl_publish) {
    LNode *n = node_arg(argc, argv);
    const char *topic = text_arg(argc, argv, 1, "the topic name");
    TV v = argc > 2 ? argv[2] : NIL;
    double now = now_secs();
    Pub *p = find_pub(n, topic);
    if (!p) fail("link: '%s' is not advertised by node '%s'", topic, n->name);
    char why[160];
    if (!sch_check(p->schema, v, topic, why, sizeof why)) fail("%s", why);
    SB w = {0};
    w_value_or_fail(&w, v);
    p->seq++;
    p->sent++;
    if (p->nh == p->keep) {
        free(p->history[0].data);
        memmove(p->history, p->history + 1, (size_t)(p->nh - 1) * sizeof(Held));
        p->nh--;
    }
    p->history = xrealloc(p->history, (size_t)(p->nh + 1) * sizeof(Held));
    p->history[p->nh++] = (Held){.seq = p->seq, .data = dupbytes((uint8_t *)w.p, w.n), .len = w.n};
    uint32_t hash = sch_hash(p->schema);
    SB pkt = {0};
    data_packet(n, &pkt, topic, p->seq, now, (uint8_t *)w.p, w.n);
    for (int i = 0; i < n->npeers; i++) {
        bool listens = false;
        for (int k = 0; k < n->peers[i].n; k++) {
            Endpoint *e = &n->peers[i].ends[k];
            listens |= e->role == 1 && !strcmp(e->topic, topic) && (e->hash == hash || e->hash == 0 || hash == 0);
        }
        if (listens) node_send(n, &n->peers[i].addr, now, (uint8_t *)pkt.p, pkt.n);
    }
    free(pkt.p);
    uint64_t seq = p->seq;
    if (find_sub(n, topic)) deliver(n, topic, n->id, n->name, seq, now, v, (uint8_t *)w.p, w.n, now, true);
    free(w.p);
    return NIL;
}
B(tl_serve) {
    LNode *n = node_arg(argc, argv);
    const char *name = text_arg(argc, argv, 1, "the service name");
    if (!has_service(n, name)) {
        n->services = xrealloc(n->services, (size_t)(n->nservices + 1) * sizeof(char *));
        int at = n->nservices++;
        while (at > 0 && strcmp(n->services[at - 1], name) > 0) { n->services[at] = n->services[at - 1]; at--; }
        n->services[at] = dupstr(name);
    }
    n->dirty = true;
    return NIL;
}
B(tl_request) {
    LNode *n = node_arg(argc, argv);
    const char *service = text_arg(argc, argv, 1, "the service name");
    TV v = argc > 2 ? argv[2] : NIL;
    double now = now_secs();
    uint64_t req = ++n->next_req;
    if (has_service(n, service)) {
        TV ev = ev_new("request");
        push(ev);
        ev_str(ev, "service", service);
        dict_set_c(DICT(ev), "id", mk_int((int64_t)req));
        dict_set_c(DICT(ev), "from", mk_int((int64_t)n->id));
        ev_str(ev, "peer", n->name);
        dict_set_c(DICT(ev), "value", v);
        ev_emit(n, ev);
        R.sp--;
        return mk_int((int64_t)req);
    }
    Peer *target = NULL;
    for (int i = 0; i < n->npeers && !target; i++)
        for (int k = 0; k < n->peers[i].n; k++)
            if (n->peers[i].ends[k].role == 2 && !strcmp(n->peers[i].ends[k].topic, service)) target = &n->peers[i];
    if (!target) return NIL;
    SB w = {0};
    header(n, &w, TL_REQUEST);
    w_str(&w, service);
    w_le(&w, req, 8);
    w_value_or_fail(&w, v);
    n->pending = xrealloc(n->pending, (size_t)(n->npending + 1) * sizeof(Pending));
    n->pending[n->npending++] = (Pending){.req = req, .addr = target->addr, .pkt = dupbytes((uint8_t *)w.p, w.n), .len = w.n, .last = now, .tries = 1};
    node_send(n, &target->addr, now, (uint8_t *)w.p, w.n);
    free(w.p);
    return mk_int((int64_t)req);
}
B(tl_reply) {
    LNode *n = node_arg(argc, argv);
    if (argc < 3 || argv[1].t != T_INT || argv[2].t != T_INT) fail("link: reply(node, from, id, ok, value)");
    uint64_t from = (uint64_t)argv[1].u.i, req = (uint64_t)argv[2].u.i;
    bool ok = argc > 3 ? truthy(argv[3]) : true;
    TV v = argc > 4 ? argv[4] : NIL;
    double now = now_secs();
    if (from == n->id) {
        TV ev = ev_new("reply");
        push(ev);
        dict_set_c(DICT(ev), "id", mk_int((int64_t)req));
        dict_set_c(DICT(ev), "ok", mk_bool(ok));
        dict_set_c(DICT(ev), "value", v);
        ev_emit(n, ev);
        R.sp--;
        return NIL;
    }
    Peer *p = find_peer(n, from);
    if (!p) return NIL;
    SB w = {0};
    header(n, &w, TL_REPLY);
    w_le(&w, req, 8);
    w_u8(&w, ok);
    w_value_or_fail(&w, v);
    for (int i = 0; i < n->nprogress; i++)
        if (n->in_progress[i].id == from && n->in_progress[i].req == req) { n->in_progress[i] = n->in_progress[--n->nprogress]; break; }
    if (n->nanswered == 64) {
        free(n->answered[0].pkt);
        memmove(n->answered, n->answered + 1, 63 * sizeof(Answered));
        n->nanswered--;
    }
    n->answered[n->nanswered++] = (Answered){.id = from, .req = req, .pkt = dupbytes((uint8_t *)w.p, w.n), .len = w.n};
    node_send(n, &p->addr, now, (uint8_t *)w.p, w.n);
    free(w.p);
    return NIL;
}
B(tl_poll) {
    LNode *n = node_arg(argc, argv);
    pump(n, now_secs());
    TV events = n->owner->extra;
    push(events);
    n->owner->extra = mk_obj(&list_new(0)->h);
    R.sp--;
    return events;
}
static TV name_list(char **names, int n) {
    List *l = list_new((uint32_t)n);
    push(mk_obj(&l->h));
    for (int i = 0; i < n; i++) list_push(l, str_c(names[i]));
    R.sp--;
    return mk_obj(&l->h);
}
static TV ends_dict(const char *name, char **pubs, int np, char **subs, int ns, char **svcs, int nv) {
    Dict *e = dict_new();
    push(mk_obj(&e->h));
    dict_set_c(e, "publishes", name_list(pubs, np));
    dict_set_c(e, "subscribes", name_list(subs, ns));
    dict_set_c(e, "services", name_list(svcs, nv));
    dict_set_c(e, "name", str_c(name));
    R.sp--;
    return mk_obj(&e->h);
}
B(tl_info) {
    LNode *n = node_arg(argc, argv);
    int base = R.sp;
    Dict *d = dict_new();
    push(mk_obj(&d->h));
    dict_set_c(d, "name", str_c(n->name));
    dict_set_c(d, "domain", mk_int(n->domain));
    char tr[24];
    if (n->transport == TR_SIM) snprintf(tr, sizeof tr, "sim");
    else if (n->transport == TR_UDP) snprintf(tr, sizeof tr, "udp:%d", n->port);
    else snprintf(tr, sizeof tr, "uart:%s", n->uart.port);
    dict_set_c(d, "transport", str_c(tr));
    List *nodes = list_new(0);
    push(mk_obj(&nodes->h));
    int most = n->npubs + n->nsubs + 1;
    for (int i = 0; i < n->npeers; i++) if (n->peers[i].n + 1 > most) most = n->peers[i].n + 1;
    char **names = xmalloc((size_t)most * 3 * sizeof(char *));
    for (int i = 0; i < n->npubs; i++) names[i] = n->pubs[i].topic;
    for (int i = 0; i < n->nsubs; i++) names[most + i] = n->subs[i].topic;
    list_push(nodes, ends_dict(n->name, names, n->npubs, names + most, n->nsubs, n->services, n->nservices));
    for (int i = 0; i < n->npeers; i++) {
        Peer *p = &n->peers[i];
        int c[3] = {0, 0, 0};
        for (int k = 0; k < p->n; k++) if (p->ends[k].role < 3) names[p->ends[k].role * most + c[p->ends[k].role]++] = p->ends[k].topic;
        list_push(nodes, ends_dict(p->name, names, c[0], names + most, c[1], names + 2 * most, c[2]));
    }
    free(names);
    dict_set_c(d, "nodes", mk_obj(&nodes->h));
    List *topics = list_new(0);
    push(mk_obj(&topics->h));
    for (int i = 0; i < n->npubs + n->nsubs; i++) {
        bool is_pub = i < n->npubs;
        Pub *p = is_pub ? &n->pubs[i] : NULL;
        Sub *s = is_pub ? NULL : &n->subs[i - n->npubs];
        TV ev = ev_new(is_pub ? "publisher" : "subscriber");
        push(ev);
        ev_str(ev, "topic", is_pub ? p->topic : s->topic);
        SB b = {0};
        sch_canon(is_pub ? p->schema : s->schema, &b);
        ev_str(ev, "schema", b.p);
        free(b.p);
        if (is_pub) {
            dict_set_c(DICT(ev), "sent", mk_int((int64_t)p->sent));
            dict_set_c(DICT(ev), "reliable", mk_bool(p->reliable));
            dict_set_c(DICT(ev), "latched", mk_bool(p->latched));
        } else {
            dict_set_c(DICT(ev), "received", mk_int((int64_t)s->received));
            dict_set_c(DICT(ev), "lost", mk_int((int64_t)s->lost));
            dict_set_c(DICT(ev), "reliable", mk_bool(s->reliable));
        }
        list_push(topics, ev);
        R.sp--;
    }
    dict_set_c(d, "topics", mk_obj(&topics->h));
    R.sp = base;
    return mk_obj(&d->h);
}
B(tl_close) {
    LNode *n = node_arg(argc, argv);
    if (n->closed) return NIL;
    SB w = {0};
    header(n, &w, TL_BYE);
    node_send(n, NULL, now_secs(), (uint8_t *)w.p, w.n);
    free(w.p);
    n->closed = true;
    if (n->transport == TR_SIM)
        for (int i = 0; i < SIM.nnodes; i++)
            if (SIM.nodes[i].addr == n->sim_addr) { SIM.nodes[i] = SIM.nodes[--SIM.nnodes]; break; }
#ifdef TULPA_LINK_UDP
    if (n->transport == TR_UDP && n->sock >= 0) { close(n->sock); n->sock = -1; }
#endif
    return NIL;
}
B(tl_sim) {
    double v;
    if (opt_num(argc, argv, 0, "latency", &v)) SIM.latency = v < 0 ? 0 : v;
    if (opt_num(argc, argv, 0, "jitter", &v)) SIM.jitter = v < 0 ? 0 : v;
    if (opt_num(argc, argv, 0, "loss", &v)) SIM.loss = v < 0 ? 0 : v > 1 ? 1 : v;
    if (opt_num(argc, argv, 0, "seed", &v)) SIM.rng = (uint64_t)v ^ 0x9e3779b97f4a7c15ULL;
    Dict *d = dict_new();
    push(mk_obj(&d->h));
    dict_set_c(d, "sent", mk_int((int64_t)SIM.sent));
    dict_set_c(d, "dropped", mk_int((int64_t)SIM.dropped));
    dict_set_c(d, "in_flight", mk_int(SIM.nq));
    R.sp--;
    return mk_obj(&d->h);
}
B(tl_security) {
    LNode *n = node_arg(argc, argv);
    Dict *d = dict_new();
    push(mk_obj(&d->h));
    LSec *s = n->sec;
    if (!s) { dict_set_c(d, "mode", str_c("off")); R.sp--; return mk_obj(&d->h); }
    char kh[65];
    double now = now_secs();
    hex32(s->pub, kh);
    dict_set_c(d, "mode", str_c("required"));
    dict_set_c(d, "protocol", str_c("Noise_XX_25519 (tulpa-link/2)"));
    dict_set_c(d, "cipher", str_c(CIPHER_NAME));
    dict_set_c(d, "key", str_c(kh));
    dict_set_c(d, "identity", str_c(s->source));
    List *peers = list_new(0);
    push(mk_obj(&peers->h));
    for (int i = 0; i < s->nmap; i++) {
        TSess *t = sess_newest(s, s->map[i].peer);
        if (!t) continue;
        char buf[20], pk[65], fp[17];
        hex32(t->key, pk);
        memcpy(fp, pk, 16); fp[16] = 0;
        Dict *e = dict_new();
        push(mk_obj(&e->h));
        dict_set_c(e, "name", str_c(peer_name(s, t->peer, buf, sizeof buf)));
        dict_set_c(e, "key", str_c(pk));
        dict_set_c(e, "fingerprint", str_c(fp));
        dict_set_c(e, "session_age", mk_float(now - t->created));
        dict_set_c(e, "sent", mk_int((int64_t)t->sent));
        dict_set_c(e, "received", mk_int((int64_t)t->recv));
        list_push(peers, mk_obj(&e->h));
        R.sp--;
    }
    dict_set_c(d, "peers", mk_obj(&peers->h));
    R.sp--;
    dict_set_c(d, "rekeys", mk_int((int64_t)s->rekeys));
    dict_set_c(d, "rejected", mk_int((int64_t)s->rejected));
    dict_set_c(d, "dropped", mk_int((int64_t)s->dropped));
    R.sp--;
    return mk_obj(&d->h);
}
B(tl_partition) {
    LNode *x = node_arg(argc, argv), *y = node_arg(argc - 1, argv + 1);
    bool cut = argc > 2 ? truthy(argv[2]) : true;
    if (x->transport != TR_SIM || y->transport != TR_SIM) fail("link: partition() only applies to sim nodes");
    uint32_t a = x->sim_addr < y->sim_addr ? x->sim_addr : y->sim_addr, b = x->sim_addr < y->sim_addr ? y->sim_addr : x->sim_addr;
    for (int i = 0; i < SIM.ncut; i++)
        if (SIM.cut[i].a == a && SIM.cut[i].b == b) {
            if (!cut) SIM.cut[i] = SIM.cut[--SIM.ncut];
            return NIL;
        }
    if (cut) {
        SIM.cut = xrealloc(SIM.cut, (size_t)(SIM.ncut + 1) * sizeof *SIM.cut);
        SIM.cut[SIM.ncut].a = a;
        SIM.cut[SIM.ncut++].b = b;
    }
    return NIL;
}
static TV link_method(TV o, const char *name, int argc, TV *argv) {
    (void)o; (void)argc; (void)argv;
    fail("LinkNode has no method '%s'", name);
}
/* ---------------------------------------------------------------- pack:: (binary structs, CRC, COBS) */

typedef struct { uint8_t kind, size, is_signed; } PCode; /* kind: 0 pad, 1 int, 2 f32, 3 f64, 4 bool */

/* Parses a struct-style format ("<HBf", ">2H4x"). Returns the codes in a malloc'd array. */
static PCode *pack_parse(const char *fmt, int *count, bool *little) {
    const char *p = fmt;
    *little = true;
    if (*p == '<' || *p == '=' || *p == '@') p++;
    else if (*p == '>' || *p == '!') { *little = false; p++; }
    PCode *out = NULL;
    int n = 0;
    while (*p) {
        if (*p == ' ' || *p == '\t') { p++; continue; }
        int repeat = 1;
        if (*p >= '0' && *p <= '9') {
            repeat = 0;
            while (*p >= '0' && *p <= '9') repeat = repeat * 10 + (*p++ - '0');
            if (!*p) { free(out); fail("pack: format '%s' ends with a count", fmt); }
        }
        PCode c = {0, 1, 0};
        switch (*p++) {
        case 'x': break;
        case 'b': c = (PCode){1, 1, 1}; break;
        case 'B': c = (PCode){1, 1, 0}; break;
        case 'h': c = (PCode){1, 2, 1}; break;
        case 'H': c = (PCode){1, 2, 0}; break;
        case 'i': case 'l': c = (PCode){1, 4, 1}; break;
        case 'I': case 'L': c = (PCode){1, 4, 0}; break;
        case 'q': c = (PCode){1, 8, 1}; break;
        case 'Q': c = (PCode){1, 8, 0}; break;
        case 'f': c = (PCode){2, 4, 0}; break;
        case 'd': c = (PCode){3, 8, 0}; break;
        case '?': c = (PCode){4, 1, 0}; break;
        default:
            free(out);
            fail("pack: unknown format code '%c' in '%s' (use x b B h H i I q Q f d ?)", p[-1], fmt);
        }
        if (repeat > 4096) { free(out); fail("pack: repeat count too large in '%s'", fmt); }
        out = xrealloc(out, (size_t)(n + repeat + 1) * sizeof(PCode));
        for (int i = 0; i < repeat; i++) out[n++] = c;
    }
    *count = n;
    return out;
}
static bool pack_num(TV v, double *out) {
    if (v.t == T_QTY) { *out = QTY(v)->si; return true; }
    return as_f64(v, out);
}
static TV pack_values(const char *fmt, TV *vals, int nvals) {
    bool little;
    int n, need = 0, vi = 0;
    PCode *codes = pack_parse(fmt, &n, &little);
    for (int i = 0; i < n; i++) need += codes[i].kind != 0;
    if (need != nvals) { free(codes); fail("pack('%s'): format needs %d values, got %d", fmt, need, nvals); }
    SB out = {0};
    sb_puts(&out, "");
    for (int i = 0; i < n; i++) {
        PCode c = codes[i];
        uint8_t b[8] = {0};
        if (c.kind == 0) { sb_put(&out, (char *)b, 1); continue; }
        TV v = vals[vi++];
        double f;
        int64_t x;
        const char *err = NULL;
        char msg[96];
        if (c.kind == 4) b[0] = truthy(v);
        else if (c.kind == 2) {
            if (!pack_num(v, &f)) { snprintf(msg, sizeof msg, "pack: 'f' expects a number, got %s", type_name(v)); err = msg; }
            float f32 = (float)f;
            uint32_t u;
            memcpy(&u, &f32, 4);
            for (int k = 0; k < 4; k++) b[k] = (uint8_t)(u >> (8 * k));
        } else if (c.kind == 3) {
            if (!pack_num(v, &f)) { snprintf(msg, sizeof msg, "pack: 'd' expects a number, got %s", type_name(v)); err = msg; }
            uint64_t u;
            memcpy(&u, &f, 8);
            for (int k = 0; k < 8; k++) b[k] = (uint8_t)(u >> (8 * k));
        } else {
            if (!as_i64(v, &x)) { snprintf(msg, sizeof msg, "pack: integer code expects an int, got %s", type_name(v)); err = msg; }
            else {
                int bits = c.size * 8;
                bool ok = c.is_signed ? (bits == 64 || (x >= -((int64_t)1 << (bits - 1)) && x < ((int64_t)1 << (bits - 1))))
                                      : (x >= 0 && (bits == 64 || x < ((int64_t)1 << bits)));
                if (!ok) { snprintf(msg, sizeof msg, "pack: %lld does not fit in %s %d-bit", (long long)x, c.is_signed ? "signed" : "unsigned", bits); err = msg; }
                for (int k = 0; k < c.size; k++) b[k] = (uint8_t)((uint64_t)x >> (8 * k));
            }
        }
        if (err) { free(codes); free(out.p); fail("%s", err); }
        if (!little) for (int k = 0; k < c.size / 2; k++) { uint8_t t = b[k]; b[k] = b[c.size - 1 - k]; b[c.size - 1 - k] = t; }
        sb_put(&out, (char *)b, c.size);
    }
    free(codes);
    TV r = from_bytes((uint8_t *)out.p, out.n);
    free(out.p);
    return r;
}
static TV unpack_bytes(const char *fmt, const uint8_t *data, size_t len) {
    bool little;
    int n;
    size_t size = 0, off = 0;
    PCode *codes = pack_parse(fmt, &n, &little);
    for (int i = 0; i < n; i++) size += codes[i].size;
    if (size != len) { free(codes); fail("unpack('%s'): needs %u bytes, got %u", fmt, (unsigned)size, (unsigned)len); }
    List *out = list_new((uint32_t)n);
    for (int i = 0; i < n; i++) {
        PCode c = codes[i];
        uint8_t b[8] = {0};
        for (int k = 0; k < c.size; k++) b[k] = data[off + (little ? (size_t)k : (size_t)(c.size - 1 - k))];
        off += c.size;
        uint64_t u = 0;
        for (int k = 0; k < c.size; k++) u |= (uint64_t)b[k] << (8 * k);
        if (c.kind == 4) list_push(out, mk_bool(b[0] != 0));
        else if (c.kind == 2) { float f; uint32_t u32 = (uint32_t)u; memcpy(&f, &u32, 4); list_push(out, mk_float((double)f)); }
        else if (c.kind == 3) { double f; memcpy(&f, &u, 8); list_push(out, mk_float(f)); }
        else if (c.kind == 1) {
            if (c.is_signed && c.size < 8 && (b[c.size - 1] & 0x80)) u |= ~(uint64_t)0 << (8 * c.size);
            list_push(out, mk_int((int64_t)u));
        }
    }
    free(codes);
    return mk_obj(&out->h);
}
static const char *fmt_arg(int argc, TV *argv, const char *what) {
    if (argc < 1 || argv[0].t != T_STR) fail("%s: argument 1 must be a string", what);
    return STR(argv[0])->s;
}
static uint8_t *bytes_arg(int argc, TV *argv, int i, const char *what, size_t *n) {
    if (argc <= i) fail("%s: missing bytes argument", what);
    return to_bytes(argv[i], n);
}
B(pack_pack) {
    const char *fmt = fmt_arg(argc, argv, "pack::pack(fmt, values)");
    if (argc == 2 && argv[1].t == T_LIST) return pack_values(fmt, LIST(argv[1])->v, (int)LIST(argv[1])->n);
    return pack_values(fmt, argv + 1, argc - 1);
}
B(pack_unpack) {
    const char *fmt = fmt_arg(argc, argv, "pack::unpack(fmt, bytes)");
    size_t n;
    uint8_t *b = bytes_arg(argc, argv, 1, "pack::unpack", &n);
    push(mk_obj(&list_new(0)->h)); /* keeps a slot so the buffer is freed on the error path too */
    Try t = {.sp = R.sp, .depth = R.depth, .line = R.line, .reacting = R.reacting};
    if (R.ntry >= 32) { free(b); fail("try blocks nested too deeply"); }
    R.tries[R.ntry++] = &t;
    if (setjmp(t.jb)) {
        R.ntry--;
        free(b);
        char msg[240];
        snprintf(msg, sizeof msg, "%s", R.errmsg);
        fail("%s", msg);
    }
    TV r = unpack_bytes(fmt, b, n);
    R.ntry--;
    R.sp--;
    free(b);
    return r;
}
B(pack_calcsize) {
    bool little;
    int n;
    int64_t size = 0;
    PCode *codes = pack_parse(fmt_arg(argc, argv, "pack::calcsize(fmt)"), &n, &little);
    for (int i = 0; i < n; i++) size += codes[i].size;
    free(codes);
    return mk_int(size);
}
B(pack_f32s) {
    if (argc < 1 || argv[0].t != T_LIST) fail("pack::f32s(list)");
    char fmt[24];
    snprintf(fmt, sizeof fmt, "<%uf", (unsigned)LIST(argv[0])->n);
    return pack_values(fmt, LIST(argv[0])->v, (int)LIST(argv[0])->n);
}
B(pack_to_f32s) {
    size_t n;
    uint8_t *b = bytes_arg(argc, argv, 0, "pack::to_f32s", &n);
    if (n % 4) { free(b); fail("pack::to_f32s: %u bytes is not a multiple of 4", (unsigned)n); }
    char fmt[24];
    snprintf(fmt, sizeof fmt, "<%uf", (unsigned)(n / 4));
    TV r = unpack_bytes(fmt, b, n);
    free(b);
    return r;
}
B(pack_crc16) {
    size_t n;
    uint8_t *b = bytes_arg(argc, argv, 0, "pack::crc16", &n);
    uint16_t c = crc16(b, n);
    free(b);
    return mk_int(c);
}
B(pack_crc32) {
    size_t n;
    uint8_t *b = bytes_arg(argc, argv, 0, "pack::crc32", &n);
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= b[i];
        for (int k = 0; k < 8; k++) crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    free(b);
    return mk_int((int64_t)(~crc & 0xFFFFFFFFu));
}
B(pack_cobs_encode) {
    size_t n;
    uint8_t *b = bytes_arg(argc, argv, 0, "pack::cobs_encode", &n), *out = xmalloc(n + n / 254 + 2);
    size_t o = 1, code_at = 0;
    uint8_t code = 1;
    for (size_t i = 0; i < n; i++) {
        if (b[i] == 0) { out[code_at] = code; code_at = o++; code = 1; }
        else {
            out[o++] = b[i];
            if (++code == 0xff) { out[code_at] = code; code_at = o++; code = 1; }
        }
    }
    out[code_at] = code;
    TV r = from_bytes(out, o);
    free(b);
    free(out);
    return r;
}
B(pack_cobs_decode) {
    size_t n, i = 0, o = 0;
    uint8_t *b = bytes_arg(argc, argv, 0, "pack::cobs_decode", &n), *out = xmalloc(n + 1);
    const char *err = NULL;
    while (i < n && !err) {
        uint8_t code = b[i++];
        if (!code) { err = "cobs_decode: unexpected zero byte"; break; }
        for (uint8_t k = 1; k < code; k++) {
            if (i >= n) { err = "cobs_decode: truncated frame"; break; }
            out[o++] = b[i++];
        }
        if (!err && code < 0xff && i < n) out[o++] = 0;
    }
    TV r = err ? NIL : from_bytes(out, o);
    free(b);
    free(out);
    if (err) fail("%s", err);
    return r;
}

/* ---------------------------------------------------------------- json:: */

static void json_str(const char *s, size_t n, SB *b) {
    sb_putc(b, '"');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': sb_puts(b, "\\\""); break;
        case '\\': sb_puts(b, "\\\\"); break;
        case '\n': sb_puts(b, "\\n"); break;
        case '\r': sb_puts(b, "\\r"); break;
        case '\t': sb_puts(b, "\\t"); break;
        case '\b': sb_puts(b, "\\b"); break;
        case '\f': sb_puts(b, "\\f"); break;
        default:
            if (c < 0x20) sb_printf(b, "\\u%04x", c);
            else sb_putc(b, (char)c);
        }
    }
    sb_putc(b, '"');
}
static void json_num(double f, SB *b) {
    if (!isfinite(f)) { sb_puts(b, "null"); return; }
    double a = fabs(f);
    if (f == floor(f) && a < 1e16) { sb_printf(b, "%.1f", f); return; }
    if (a >= 1e-5 && a < 1e16) { fmt_shortest(f, b); return; }
    /* shortest digits in exponent form, e.g. 1.5e-7 */
    char e[40];
    for (int prec = 0; prec < 17; prec++) {
        snprintf(e, sizeof e, "%.*e", prec, f);
        if (strtod(e, NULL) == f) break;
    }
    char *ex = strchr(e, 'e');
    int en = atoi(ex + 1);
    *ex = 0;
    sb_printf(b, "%se%d", e, en);
}
static void json_indent(SB *b, int pretty, int depth) {
    if (!pretty) return;
    sb_putc(b, '\n');
    for (int i = 0; i < depth * 2; i++) sb_putc(b, ' ');
}
static void json_encode(TV v, SB *b, int pretty, int depth) {
    if (depth > 64) { free(b->p); b->p = NULL; fail("json::encode: value nested too deeply"); }
    switch (v.t) {
    case T_NIL: sb_puts(b, "null"); break;
    case T_BOOL: sb_puts(b, v.u.i ? "true" : "false"); break;
    case T_INT: fmt_i64(v.u.i, b); break;
    case T_FLOAT: json_num(v.u.f, b); break;
    case T_QTY: json_num(QTY(v)->si, b); break;
    case T_STR: json_str(STR(v)->s, STR(v)->len, b); break;
    case T_SIGNAL: json_encode(((Signal *)v.u.o)->value, b, pretty, depth); break;
    case T_RANGE: case T_LIST: {
        TV items = v.t == T_RANGE ? iterate(v, 1) : v;
        push(items);
        List *l = LIST(items);
        sb_putc(b, '[');
        for (uint32_t i = 0; i < l->n; i++) {
            if (i) sb_putc(b, ',');
            json_indent(b, pretty, depth + 1);
            json_encode(l->v[i], b, pretty, depth + 1);
        }
        if (l->n) json_indent(b, pretty, depth);
        sb_putc(b, ']');
        R.sp--;
        break;
    }
    case T_DICT: case T_OBJ: {
        /* keys are written in sorted order, as the host does */
        uint32_t n = v.t == T_DICT ? DICT(v)->n : ((Inst *)v.u.o)->n;
        char **keys = xmalloc((n + 1) * sizeof(char *));
        uint32_t *order = xmalloc((n + 1) * sizeof(uint32_t));
        for (uint32_t i = 0; i < n; i++) {
            if (v.t == T_OBJ) keys[i] = dupstr(SYM(KID(KID(((Inst *)v.u.o)->cls->def, 0), i)->a));
            else {
                SB k = {0};
                to_sb(DICT(v)->k[i], &k, false);
                sb_puts(&k, "");
                keys[i] = k.p;
            }
            uint32_t at = i;
            while (at > 0 && strcmp(keys[order[at - 1]], keys[i]) > 0) { order[at] = order[at - 1]; at--; }
            order[at] = i;
        }
        sb_putc(b, '{');
        bool any = false;
        for (uint32_t q = 0; q < n; q++) {
            uint32_t i = order[q];
            /* of two keys that print alike, the later one wins */
            if (q + 1 < n && !strcmp(keys[order[q + 1]], keys[i])) continue;
            if (any) sb_putc(b, ',');
            any = true;
            json_indent(b, pretty, depth + 1);
            json_str(keys[i], strlen(keys[i]), b);
            sb_puts(b, pretty ? ": " : ":");
            json_encode(v.t == T_DICT ? DICT(v)->v[i] : ((Inst *)v.u.o)->f[i], b, pretty, depth + 1);
        }
        if (any) json_indent(b, pretty, depth);
        sb_putc(b, '}');
        for (uint32_t i = 0; i < n; i++) free(keys[i]);
        free(keys);
        free(order);
        break;
    }
    default: {
        SB s = {0};
        to_sb(v, &s, false);
        sb_puts(&s, "");
        json_str(s.p, s.n, b);
        free(s.p);
    }
    }
}
B(json_encode) {
    if (argc < 1) fail("json::encode(value, pretty=false)");
    SB b = {0};
    json_encode(argv[0], &b, argc > 1 && truthy(argv[1]), 0);
    return sb_done(&b);
}

typedef struct { const char *s, *p; bool bad; } JP;
static void jp_ws(JP *j) { while (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r') j->p++; }
static TV jp_value(JP *j, int depth);
static TV jp_string(JP *j) {
    SB b = {0};
    sb_puts(&b, "");
    j->p++;
    while (*j->p && *j->p != '"') {
        unsigned char c = (unsigned char)*j->p++;
        if (c < 0x20) { j->bad = true; break; }
        if (c != '\\') { sb_putc(&b, (char)c); continue; }
        char e = *j->p++;
        switch (e) {
        case 'n': sb_putc(&b, '\n'); break;
        case 't': sb_putc(&b, '\t'); break;
        case 'r': sb_putc(&b, '\r'); break;
        case 'b': sb_putc(&b, '\b'); break;
        case 'f': sb_putc(&b, '\f'); break;
        case '"': case '\\': case '/': sb_putc(&b, e); break;
        case 'u': {
            uint32_t cp = 0;
            for (int pass = 0; pass < 2; pass++) {
                uint32_t u = 0;
                for (int k = 0; k < 4; k++) {
                    char h = *j->p;
                    int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
                    if (d < 0) { j->bad = true; break; }
                    u = u * 16 + (uint32_t)d;
                    j->p++;
                }
                if (pass == 0) {
                    cp = u;
                    if (u < 0xD800 || u > 0xDBFF || j->p[0] != '\\' || j->p[1] != 'u') break;
                    j->p += 2;
                } else cp = 0x10000 + ((cp - 0xD800) << 10) + (u - 0xDC00);
            }
            if (cp < 0x80) sb_putc(&b, (char)cp);
            else if (cp < 0x800) { sb_putc(&b, (char)(0xC0 | (cp >> 6))); sb_putc(&b, (char)(0x80 | (cp & 0x3F))); }
            else if (cp < 0x10000) { sb_putc(&b, (char)(0xE0 | (cp >> 12))); sb_putc(&b, (char)(0x80 | ((cp >> 6) & 0x3F))); sb_putc(&b, (char)(0x80 | (cp & 0x3F))); }
            else { sb_putc(&b, (char)(0xF0 | (cp >> 18))); sb_putc(&b, (char)(0x80 | ((cp >> 12) & 0x3F))); sb_putc(&b, (char)(0x80 | ((cp >> 6) & 0x3F))); sb_putc(&b, (char)(0x80 | (cp & 0x3F))); }
            break;
        }
        default: j->bad = true;
        }
        if (j->bad) break;
    }
    if (*j->p != '"') j->bad = true; else j->p++;
    return sb_done(&b);
}
static TV jp_value(JP *j, int depth) {
    jp_ws(j);
    if (depth > 64) { j->bad = true; return NIL; }
    char c = *j->p;
    if (c == '"') return jp_string(j);
    if (c == '{') {
        Dict *d = dict_new();
        push(mk_obj(&d->h));
        j->p++;
        jp_ws(j);
        if (*j->p == '}') j->p++;
        else
            for (;;) {
                jp_ws(j);
                if (*j->p != '"') { j->bad = true; break; }
                TV k = jp_string(j);
                push(k);
                jp_ws(j);
                if (j->bad || *j->p != ':') { j->bad = true; R.sp--; break; }
                j->p++;
                TV v = jp_value(j, depth + 1);
                R.sp--;
                if (j->bad) break;
                /* object keys come back sorted, as on the host */
                uint32_t before = d->n;
                dict_set(d, k, v);
                if (d->n > before) {
                    uint32_t at = d->n - 1;
                    while (at > 0 && compare(d->k[at - 1], k) > 0) { d->k[at] = d->k[at - 1]; d->v[at] = d->v[at - 1]; at--; }
                    d->k[at] = k;
                    d->v[at] = v;
                }
                jp_ws(j);
                if (*j->p == ',') { j->p++; continue; }
                if (*j->p == '}') { j->p++; break; }
                j->bad = true;
                break;
            }
        R.sp--;
        return mk_obj(&d->h);
    }
    if (c == '[') {
        List *l = list_new(0);
        push(mk_obj(&l->h));
        j->p++;
        jp_ws(j);
        if (*j->p == ']') j->p++;
        else
            for (;;) {
                TV v = jp_value(j, depth + 1);
                if (j->bad) break;
                list_push(l, v);
                jp_ws(j);
                if (*j->p == ',') { j->p++; continue; }
                if (*j->p == ']') { j->p++; break; }
                j->bad = true;
                break;
            }
        R.sp--;
        return mk_obj(&l->h);
    }
    if (!strncmp(j->p, "true", 4)) { j->p += 4; return mk_bool(true); }
    if (!strncmp(j->p, "false", 5)) { j->p += 5; return mk_bool(false); }
    if (!strncmp(j->p, "null", 4)) { j->p += 4; return NIL; }
    if (c == '-' || (c >= '0' && c <= '9')) {
        const char *start = j->p;
        bool is_float = false;
        if (*j->p == '-') j->p++;
        if (!(*j->p >= '0' && *j->p <= '9')) { j->bad = true; return NIL; }
        while (*j->p >= '0' && *j->p <= '9') j->p++;
        if (*j->p == '.') { is_float = true; j->p++; while (*j->p >= '0' && *j->p <= '9') j->p++; }
        if (*j->p == 'e' || *j->p == 'E') {
            is_float = true;
            j->p++;
            if (*j->p == '+' || *j->p == '-') j->p++;
            while (*j->p >= '0' && *j->p <= '9') j->p++;
        }
        if (!is_float) {
            /* an integer that fits in 64 bits stays an integer */
            size_t digits = (size_t)(j->p - start) - (*start == '-');
            if (digits <= 18) return mk_int(strtoll(start, NULL, 10));
            double f = strtod(start, NULL);
            if (f >= -9223372036854775808.0 && f < 9223372036854775808.0) {
                long long ll = strtoll(start, NULL, 10);
                char back[32];
                snprintf(back, sizeof back, "%lld", ll);
                if ((size_t)(j->p - start) == strlen(back) && !strncmp(back, start, strlen(back))) return mk_int(ll);
            }
            return mk_float(f);
        }
        return mk_float(strtod(start, NULL));
    }
    j->bad = true;
    return NIL;
}
B(json_decode) {
    if (argc < 1 || argv[0].t != T_STR) fail("json::decode(text): argument 1 must be a string");
    JP j = {STR(argv[0])->s, STR(argv[0])->s, false};
    int base = R.sp;
    TV v = jp_value(&j, 0);
    push(v);
    jp_ws(&j);
    R.sp = base;
    if (j.bad || *j.p) fail("json::decode: invalid JSON at character %d", (int)(j.p - j.s) + 1);
    return v;
}

/* ---------------------------------------------------------------- tlm:: (IDE telemetry; off in firmware) */

B(tlm_enabled) { (void)argc; (void)argv; return mk_bool(false); }
B(tlm_off) { (void)argc; (void)argv; return NIL; }
/* ---------------------------------------------------------------- builtin table */

static const struct { const char *name; TV (*fn)(int argc, TV *argv); } BUILTINS[] = {
    {"print", b_print}, {"println", b_print}, {"input", b_input}, {"len", b_len}, {"str", b_str}, {"repr", b_repr},
    {"int", b_int}, {"float", b_float}, {"bool", b_bool}, {"implements", b_implements}, {"type", b_type},
    {"list", b_list}, {"dict", b_dict}, {"range", b_range}, {"abs", b_abs}, {"min", b_min}, {"max", b_max},
    {"sum", b_sum}, {"round", b_round}, {"floor", b_floor}, {"ceil", b_ceil}, {"sqrt", b_sqrt}, {"sin", b_sin},
    {"cos", b_cos}, {"tan", b_tan}, {"asin", b_asin}, {"acos", b_acos}, {"atan", b_atan}, {"exp", b_exp},
    {"log", b_log}, {"log10", b_log10}, {"atan2", b_atan2}, {"hypot", b_hypot}, {"pow", b_pow},
    {"radians", b_radians}, {"degrees", b_degrees}, {"clamp", b_clamp}, {"lerp", b_lerp}, {"map", b_map},
    {"filter", b_filter}, {"reduce", b_reduce}, {"sorted", b_sorted}, {"reversed", b_reversed},
    {"enumerate", b_enumerate}, {"zip", b_zip}, {"any", b_any}, {"all", b_all}, {"keys", b_keys},
    {"values", b_values}, {"items", b_items}, {"sleep", b_sleep}, {"sleep_ms", b_sleep_ms},
    {"quantity", b_quantity}, {"signal", b_signal}, {"derive", b_derive}, {"check", b_check},
    {"millis", b_millis}, {"micros", b_micros}, {"now", b_now}, {"randint", b_randint}, {"random", b_random},
    {"choice", b_choice}, {"read_file", b_read_file}, {"write_file", b_write_file},
    {"append_file", b_append_file}, {"format", b_format}, {"hex", b_hex}, {"bin", b_bin}, {"ord", b_ord},
    {"chr", b_chr}, {"bytes", b_bytes}, {"decode", b_decode}, {"int_from_bytes", b_int_from_bytes},
    {"int_to_bytes", b_int_to_bytes}, {"error", b_error}, {"exit", b_exit}, {"join_all", b_join_all},
    {"await_all", b_await_all},
    /* names below this line are reached as module::name only */
    {"kin::velocity", b_kin_velocity}, {"kin::position", b_kin_position}, {"kin::acceleration", b_kin_acceleration},
    {"kin::time_of_flight", b_kin_time_of_flight}, {"kin::range", b_kin_range}, {"kin::max_height", b_kin_max_height},
    {"kin::fk2", b_kin_fk2}, {"kin::ik2", b_kin_ik2},
    {"GPIO::new", b_gpio_new}, {"I2C::new", b_i2c_new}, {"I2C::scan", b_i2c_scan}, {"SPI::new", b_spi_new},
    {"UART::new", b_uart_new}, {"PWM::new", b_pwm_new}, {"Servo::new", b_servo_new}, {"PID::new", b_pid_new},
    {"sim::virtual_time", b_sim_virtual_time}, {"sim::advance", b_sim_advance}, {"sim::backend", b_sim_backend},
    {"sim::gpio_input", b_sim_gpio_input}, {"sim::gpio_level", b_sim_gpio_level}, {"sim::i2c_set", b_sim_i2c_set},
    {"sim::i2c_get", b_sim_i2c_get}, {"sim::spi_respond", b_sim_spi_respond}, {"sim::uart_feed", b_sim_uart_feed},
    {"pack::pack", b_pack_pack}, {"pack::unpack", b_pack_unpack}, {"pack::calcsize", b_pack_calcsize},
    {"pack::f32s", b_pack_f32s}, {"pack::to_f32s", b_pack_to_f32s}, {"pack::crc16", b_pack_crc16},
    {"pack::crc32", b_pack_crc32}, {"pack::cobs_encode", b_pack_cobs_encode}, {"pack::cobs_decode", b_pack_cobs_decode},
    {"json::encode", b_json_encode}, {"json::decode", b_json_decode},
    {"tlm::enabled", b_tlm_enabled}, {"tlm::plot", b_tlm_off}, {"tlm::event", b_tlm_off}, {"tlm::status", b_tlm_off},
    {"tlm::artifact", b_tlm_off},
    {"tlink::node", b_tl_node}, {"tlink::advertise", b_tl_advertise}, {"tlink::subscribe", b_tl_subscribe},
    {"tlink::publish", b_tl_publish}, {"tlink::serve", b_tl_serve}, {"tlink::request", b_tl_request},
    {"tlink::reply", b_tl_reply}, {"tlink::poll", b_tl_poll}, {"tlink::info", b_tl_info}, {"tlink::close", b_tl_close},
    {"tlink::sim", b_tl_sim}, {"tlink::partition", b_tl_partition},
    {"tlink::security", b_tl_security},
};
#define NBUILTINS ((int)(sizeof BUILTINS / sizeof BUILTINS[0]))

static const char *builtin_name(int ix) { return BUILTINS[ix].name; }
static TV builtin_call(int ix, int argc, TV *argv) { return BUILTINS[ix].fn(argc, argv); }
static int builtin_find(const char *name) {
    for (int i = 0; i < NBUILTINS; i++) if (!strcmp(BUILTINS[i].name, name)) return i;
    return -1;
}
/* A bare name: a builtin index, a constant code (-2..-6), or -1. */
static int global_find(const char *name) {
    if (strchr(name, ':')) return -1;
    static const char *const CONSTS[] = {"PI", "TAU", "E", "HIGH", "LOW"};
    for (int i = 0; i < 5; i++) if (!strcmp(CONSTS[i], name)) return -2 - i;
    return builtin_find(name);
}

static bool path_value(const char *m, const char *name, TV *out) {
    static const struct { const char *from, *to; } ALIAS[] = {
        {"kinematics", "kin"}, {"gpio", "GPIO"}, {"i2c", "I2C"}, {"spi", "SPI"}, {"uart", "UART"}, {"serial", "UART"},
        {"pwm", "PWM"}, {"servo", "Servo"}, {"control", "PID"}};
    for (size_t i = 0; i < sizeof ALIAS / sizeof ALIAS[0]; i++) if (!strcmp(m, ALIAS[i].from)) m = ALIAS[i].to;
    if (!strcmp(m, "math")) {
        if (!strcmp(name, "pi")) { *out = mk_float(3.14159265358979323846); return true; }
        if (!strcmp(name, "tau")) { *out = mk_float(6.28318530717958647692); return true; }
        if (!strcmp(name, "e")) { *out = mk_float(2.71828182845904523536); return true; }
        if (!strcmp(name, "inf")) { *out = mk_float(INFINITY); return true; }
        if (!strcmp(name, "nan")) { *out = mk_float(NAN); return true; }
    }
    char full[64];
    if (!strcmp(m, "math") || !strcmp(m, "std") || !strcmp(m, "io") || !strcmp(m, "time")) snprintf(full, sizeof full, "%s", name);
    else {
        if ((!strcmp(name, "open") || !strcmp(name, "pid")) && strcmp(m, "sim") && strcmp(m, "tlink") && strcmp(m, "kin") && strcmp(m, "pack") && strcmp(m, "json") && strcmp(m, "tlm")) name = "new";
        snprintf(full, sizeof full, "%s::%s", m, name);
    }
    int ix = strchr(full, ':') ? builtin_find(full) : global_find(full);
    if (ix < 0) return false;
    out->t = T_BUILTIN;
    out->u.i = ix;
    return true;
}
