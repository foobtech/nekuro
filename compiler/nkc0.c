/* nkc0: bootstrap compiler for .nk. One file, stack-machine codegen. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/wait.h>

static int line = 1, arm = 0, freestanding = 0, labels = 0;
static FILE *out;

static void die(int ln, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "nkc0: line %d: ", ln); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
    exit(1);
}
static void *zalloc(size_t n) { void *p = calloc(1, n); if (!p) die(0, "out of memory"); return p; }
static void emit(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vfprintf(out, fmt, ap); va_end(ap); fputc('\n', out);
}

/* ---------- lexer ---------- */
enum { T_EOF, T_ID, T_NUM, T_STR, T_PUNCT, T_META };
typedef struct { int kind, line, len; char *s; unsigned long long num; } Tok;
static Tok *toks; static int ntok, cap, pos;

static void push_tok(Tok t) {
    if (ntok == cap) { cap = cap ? cap * 2 : 256; toks = realloc(toks, cap * sizeof *toks); if (!toks) die(0, "oom"); }
    toks[ntok++] = t;
}
static int escape(const char **p) {
    char c = *(*p)++;
    if (c != '\\') return c;
    c = *(*p)++;
    switch (c) {
    case 'n': return '\n'; case 't': return '\t'; case 'r': return '\r'; case '0': return 0;
    case 'e': return 27; case '\\': return '\\'; case '"': return '"'; case '\'': return '\'';
    }
    die(line, "bad escape"); return 0;
}
static void lex(const char *p) {
    static const char *two[] = { "==", "!=", "<=", ">=", "&&", "||", "<<", ">>", "->" };
    while (*p) {
        if (*p == '\n') { line++; p++; continue; }
        if (isspace((unsigned char)*p)) { p++; continue; }
        if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
        Tok t = {0}; t.line = line;
        if (isalpha((unsigned char)*p) || *p == '_' || *p == '@') {
            const char *s = p++; while (isalnum((unsigned char)*p) || *p == '_') p++;
            t.kind = *s == '@' ? T_META : T_ID; t.s = strndup(s, p - s);
        } else if (isdigit((unsigned char)*p)) {
            char *e; t.kind = T_NUM; t.num = strtoull(p, &e, 0); t.s = "number"; p = e;
        } else if (*p == '\'') {
            p++; t.kind = T_NUM; t.num = (unsigned char)escape(&p); t.s = "char";
            if (*p++ != '\'') die(line, "unterminated char");
        } else if (*p == '"') {
            p++; char *b = zalloc(strlen(p) + 1); int n = 0;
            while (*p && *p != '"' && *p != '\n') b[n++] = escape(&p);
            if (*p++ != '"') die(line, "unterminated string");
            t.kind = T_STR; t.s = b; t.len = n;
        } else {
            int n = 1;
            for (size_t i = 0; i < sizeof two / sizeof *two; i++) if (!strncmp(p, two[i], 2)) n = 2;
            t.kind = T_PUNCT; t.s = strndup(p, n); p += n;
        }
        push_tok(t);
    }
    Tok e = {0}; e.kind = T_EOF; e.s = "end of file"; e.line = line; push_tok(e);
}
static Tok *peek(void) { return &toks[pos]; }
static int is(const char *s) { return (peek()->kind == T_PUNCT || peek()->kind == T_ID) && !strcmp(peek()->s, s); }
static int eat(const char *s) { if (is(s)) { pos++; return 1; } return 0; }
static void need(const char *s) { if (!eat(s)) die(peek()->line, "expected '%s', got '%s'", s, peek()->s); }
static char *ident(void) { if (peek()->kind != T_ID) die(peek()->line, "expected name"); return toks[pos++].s; }

/* ---------- types ---------- */
typedef struct Type Type; typedef struct Field Field;
struct Field { char *name; Type *type; int off; Field *next; };
struct Type { int kind, size, align; Type *base; int count; char *name; Field *fields; Type *next; };
enum { TY_INT, TY_PTR, TY_ARR, TY_STRUCT, TY_VOID };
static Type ty_void = {TY_VOID,0,1,0,0,0,0,0};
static Type ty_u8 = {TY_INT,1,1,0,0,"u8",0,0}, ty_u16 = {TY_INT,2,2,0,0,"u16",0,0},
    ty_u32 = {TY_INT,4,4,0,0,"u32",0,0}, ty_u64 = {TY_INT,8,8,0,0,"u64",0,0},
    ty_i64 = {TY_INT,8,8,0,0,"i64",0,0}, ty_bool = {TY_INT,1,1,0,0,"bool",0,0};
static Type *structs;

static Type *ptr_to(Type *b) { Type *t = zalloc(sizeof *t); t->kind = TY_PTR; t->size = t->align = 8; t->base = b; return t; }
static Type *parse_type(void) {
    if (eat("*")) return ptr_to(parse_type());
    if (eat("&&")) die(peek()->line, "bad type");
    if (eat("[")) {
        if (peek()->kind != T_NUM) die(peek()->line, "array size must be a number");
        int n = toks[pos++].num; need("]");
        Type *t = zalloc(sizeof *t); t->kind = TY_ARR; t->base = parse_type(); t->count = n;
        t->size = n * t->base->size; t->align = t->base->align; return t;
    }
    Type *prim[] = { &ty_u8, &ty_u16, &ty_u32, &ty_u64, &ty_i64, &ty_bool };
    int ln = peek()->line; char *n = ident();
    for (int i = 0; i < 6; i++) if (!strcmp(n, prim[i]->name)) return prim[i];
    for (Type *s = structs; s; s = s->next) if (!strcmp(n, s->name)) return s;
    die(ln, "unknown type '%s'", n); return 0;
}

/* ---------- AST ---------- */
typedef struct Node Node; typedef struct Var Var; typedef struct Func Func;
enum { N_NUM, N_STR, N_NAME, N_BIN, N_UN, N_CALL, N_INDEX, N_FIELD, N_CAST,
       N_LET, N_ASSIGN, N_IF, N_WHILE, N_RET, N_BREAK, N_CONT, N_ASM, N_EXPR };
struct Node { int kind, line, len; char *s; unsigned long long num; Type *type; Node *a, *b, *c, *next; };
struct Var { char *name; Type *type; int off, global; unsigned long long init; Var *next; };
struct Func { char *name; Type *ret; Var *params; int nparams; Node *body; Func *next; };
static Func *funcs; static Var *globals, *locals;
typedef struct Meta { char *kind, *text; int len; struct Meta *next; } Meta;
static Meta *metas;

static Node *node(int k, Node *a, Node *b) {
    Node *n = zalloc(sizeof *n); n->kind = k; n->a = a; n->b = b; n->line = peek()->line; return n;
}
static Node *expr(void);
static Node *primary(void) {
    Tok *t = peek();
    if (t->kind == T_NUM) { Node *n = node(N_NUM, 0, 0); n->num = t->num; pos++; return n; }
    if (t->kind == T_STR) { Node *n = node(N_STR, 0, 0); n->s = t->s; n->len = t->len; pos++; return n; }
    if (eat("(")) { Node *n = expr(); need(")"); return n; }
    if (eat("true") || eat("false")) { Node *n = node(N_NUM, 0, 0); n->num = !strcmp(t->s, "true"); n->type = &ty_bool; return n; }
    Node *n = node(N_NAME, 0, 0); n->s = ident();
    if (eat("(")) {
        n->kind = N_CALL; Node **tail = &n->a;
        while (!eat(")")) { *tail = expr(); tail = &(*tail)->next; n->num++; if (!is(")")) need(","); }
    }
    return n;
}
static Node *postfix(void) {
    Node *n = primary();
    for (;;) {
        if (eat("[")) { n = node(N_INDEX, n, expr()); need("]"); }
        else if (eat(".")) { n = node(N_FIELD, n, 0); n->s = ident(); }
        else return n;
    }
}
static Node *unary(void) {
    static const char *ops[] = { "-", "!", "~", "*", "&" };
    for (int i = 0; i < 5; i++) if (is(ops[i])) { pos++; Node *n = node(N_UN, 0, 0); n->s = (char *)ops[i]; n->a = unary(); return n; }
    Node *n = postfix();
    while (eat("as")) { n = node(N_CAST, n, 0); n->type = parse_type(); }
    return n;
}
static Node *binary(int level) {
    static const char *ops[][5] = { {"||"}, {"&&"}, {"|"}, {"^"}, {"&"}, {"==","!="},
        {"<","<=",">",">="}, {"<<",">>"}, {"+","-"}, {"*","/","%"} };
    if (level == 10) return unary();
    Node *n = binary(level + 1);
    for (;;) {
        const char *op = 0;
        for (int i = 0; i < 5 && ops[level][i]; i++) if (is(ops[level][i])) op = ops[level][i];
        if (!op) return n;
        pos++; n = node(N_BIN, n, 0); n->s = (char *)op; n->b = binary(level + 1);
    }
}
static Node *expr(void) { return binary(0); }
static Node *block(void);
static Node *stmt(void) {
    Node *n;
    if (eat("let")) {
        n = node(N_LET, 0, 0); n->s = ident(); need(":"); n->type = parse_type();
        if (eat("=")) n->a = expr();
        need(";"); return n;
    }
    if (eat("if")) {
        n = node(N_IF, expr(), 0); n->b = block();
        if (eat("else")) n->c = is("if") ? stmt() : block();
        return n;
    }
    if (eat("while")) { n = node(N_WHILE, expr(), 0); n->b = block(); return n; }
    if (eat("return")) { n = node(N_RET, 0, 0); if (!is(";")) n->a = expr(); need(";"); return n; }
    if (eat("break")) { n = node(N_BREAK, 0, 0); need(";"); return n; }
    if (eat("continue")) { n = node(N_CONT, 0, 0); need(";"); return n; }
    if (eat("asm")) {
        n = node(N_ASM, 0, 0); need("{"); Node **tail = &n->a;
        while (!eat("}")) {
            if (peek()->kind != T_STR) die(peek()->line, "asm lines must be strings");
            *tail = node(N_STR, 0, 0); (*tail)->s = toks[pos++].s; tail = &(*tail)->next; eat(";");
        }
        return n;
    }
    n = node(N_EXPR, expr(), 0);
    if (eat("=")) { n->kind = N_ASSIGN; n->b = expr(); }
    need(";"); return n;
}
static Node *block(void) {
    need("{"); Node *head = 0, **tail = &head;
    while (!eat("}")) { *tail = stmt(); tail = &(*tail)->next; }
    return head;
}
static void program(void) {
    while (peek()->kind != T_EOF) {
        if (peek()->kind == T_META) {
            char *k = toks[pos++].s + 1;
            if (strcmp(k, "info") && strcmp(k, "protocol")) die(peek()->line, "unknown @%s", k);
            Meta *m = zalloc(sizeof *m); m->kind = k; m->text = zalloc(1); need("{");
            while (!eat("}")) {
                if (peek()->kind != T_STR) die(peek()->line, "@%s takes strings", k);
                Tok *t = &toks[pos++];
                m->text = realloc(m->text, m->len + t->len + 2);
                memcpy(m->text + m->len, t->s, t->len); m->len += t->len; m->text[m->len++] = '\n';
            }
            m->next = metas; metas = m;
        } else if (eat("struct")) {
            Type *s = zalloc(sizeof *s); s->kind = TY_STRUCT; s->align = 1; s->name = ident();
            s->next = structs; structs = s; need("{"); Field **tail = &s->fields;
            while (!eat("}")) {
                Field *f = zalloc(sizeof *f); f->name = ident(); need(":"); f->type = parse_type();
                if (f->type == s) die(peek()->line, "struct cannot contain itself");
                s->size = (s->size + f->type->align - 1) / f->type->align * f->type->align;
                f->off = s->size; s->size += f->type->size;
                if (f->type->align > s->align) s->align = f->type->align;
                *tail = f; tail = &f->next; if (!is("}")) need(",");
            }
            s->size = (s->size + s->align - 1) / s->align * s->align;
        } else if (eat("let")) {
            Var *v = zalloc(sizeof *v); v->global = 1; v->name = ident(); need(":"); v->type = parse_type();
            if (eat("=")) {
                if (peek()->kind != T_NUM || v->type->kind == TY_ARR || v->type->kind == TY_STRUCT)
                    die(peek()->line, "global initializer must be a number for a scalar");
                v->init = toks[pos++].num;
            }
            need(";"); v->next = globals; globals = v;
        } else {
            need("fn"); Func *f = zalloc(sizeof *f); f->name = ident(); need("(");
            Var **tail = &f->params;
            while (!eat(")")) {
                Var *v = zalloc(sizeof *v); v->name = ident(); need(":"); v->type = parse_type();
                if (v->type->size > 8 || v->type->kind == TY_STRUCT || v->type->kind == TY_ARR)
                    die(peek()->line, "pass arrays and structs by pointer");
                *tail = v; tail = &v->next; f->nparams++; if (!is(")")) need(",");
            }
            if (f->nparams > 6) die(peek()->line, "max 6 parameters");
            f->ret = eat("->") ? parse_type() : &ty_void;
            f->body = block(); f->next = funcs; funcs = f;
        }
    }
}

/* ---------- codegen: result in rax / x0 ---------- */
static int frame, ret_label, brk_label = -1, cont_label = -1;

static void push(void) { emit(arm ? "  str x0, [sp, #-16]!" : "  pushq %%rax"); }
static void pop_reg(int i) {
    static const char *x[] = { "rdi","rsi","rdx","rcx","r8","r9" };
    if (arm) emit("  ldr x%d, [sp], #16", i); else emit("  popq %%%s", x[i]);
}
static void pop_other(void) { emit(arm ? "  ldr x1, [sp], #16" : "  popq %%rcx"); }
static void imm(unsigned long long v) { if (arm) emit("  ldr x0, =%llu", v); else emit("  movabsq $%llu, %%rax", v); }
static void jmp(int l) { emit(arm ? "  b .L%d" : "  jmp .L%d", l); }
static void jz(int l) { if (arm) emit("  cbz x0, .L%d", l); else emit("  testq %%rax, %%rax\n  jz .L%d", l); }
static void label(int l) { emit(".L%d:", l); }
static void local_addr(int off) {
    if (arm) emit("  ldr x9, =%d\n  sub x0, x29, x9", off); else emit("  leaq -%d(%%rbp), %%rax", off);
}
static void sym_addr(const char *s) {
    if (arm) emit("  adrp x0, %s\n  add x0, x0, :lo12:%s", s, s); else emit("  leaq %s(%%rip), %%rax", s);
}
static void load(Type *t) {
    if (arm) emit(t->size == 1 ? "  ldrb w0, [x0]" : t->size == 2 ? "  ldrh w0, [x0]" : t->size == 4 ? "  ldr w0, [x0]" : "  ldr x0, [x0]");
    else emit(t->size == 1 ? "  movzbl (%%rax), %%eax" : t->size == 2 ? "  movzwl (%%rax), %%eax" : t->size == 4 ? "  movl (%%rax), %%eax" : "  movq (%%rax), %%rax");
}
/* value in acc, address on top of stack */
static void store(Type *t) {
    pop_other();
    if (arm) emit(t->size == 1 ? "  strb w0, [x1]" : t->size == 2 ? "  strh w0, [x1]" : t->size == 4 ? "  str w0, [x1]" : "  str x0, [x1]");
    else emit(t->size == 1 ? "  movb %%al, (%%rcx)" : t->size == 2 ? "  movw %%ax, (%%rcx)" : t->size == 4 ? "  movl %%eax, (%%rcx)" : "  movq %%rax, (%%rcx)");
}
static void truncate_to(Type *t) {
    if (t->kind != TY_INT || t->size == 8) return;
    if (arm) emit(t->size == 1 ? "  and x0, x0, #0xff" : t->size == 2 ? "  and x0, x0, #0xffff" : "  mov w0, w0");
    else emit(t->size == 1 ? "  movzbl %%al, %%eax" : t->size == 2 ? "  movzwl %%ax, %%eax" : "  movl %%eax, %%eax");
}
static void string_lit(const char *s, int n) {
    int l = labels++;
    emit("  .section .rodata\n.L%d:", l);
    for (int i = 0; i < n; i++) emit("  .byte %d", (unsigned char)s[i]);
    emit("  .byte 0\n  .text");
    char name[32]; snprintf(name, sizeof name, ".L%d", l); sym_addr(name);
}
static Var *find_var(const char *n) {
    for (Var *v = locals; v; v = v->next) if (!strcmp(v->name, n)) return v;
    for (Var *v = globals; v; v = v->next) if (!strcmp(v->name, n)) return v;
    return 0;
}
static Type *gen(Node *n);
static Type *gen_addr(Node *n) {
    if (n->kind == N_NAME) {
        Var *v = find_var(n->s);
        if (!v) die(n->line, "unknown name '%s'", n->s);
        if (v->global) { char *s = zalloc(strlen(v->name) + 4); sprintf(s, "nk_%s", v->name); sym_addr(s); }
        else local_addr(v->off);
        return v->type;
    }
    if (n->kind == N_UN && !strcmp(n->s, "*")) {
        Type *t = gen(n->a); if (t->kind != TY_PTR) die(n->line, "cannot dereference non-pointer");
        return t->base;
    }
    if (n->kind == N_INDEX) {
        Type *t = gen(n->a); if (t->kind != TY_PTR) die(n->line, "cannot index this");
        push(); gen(n->b); push(); imm(t->base->size); pop_other();
        emit(arm ? "  mul x0, x1, x0" : "  imulq %%rcx, %%rax");
        pop_other(); emit(arm ? "  add x0, x1, x0" : "  addq %%rcx, %%rax");
        return t->base;
    }
    if (n->kind == N_FIELD) {
        Type *t;
        /* a.b works on a struct or a pointer to a struct */
        t = gen_addr(n->a);
        if (t->kind == TY_PTR) { load(t); t = t->base; }
        if (t->kind != TY_STRUCT) die(n->line, "'.%s' on a non-struct", n->s);
        for (Field *f = t->fields; f; f = f->next) if (!strcmp(f->name, n->s)) {
            if (arm) emit("  ldr x9, =%d\n  add x0, x0, x9", f->off); else emit("  addq $%d, %%rax", f->off);
            return f->type;
        }
        die(n->line, "no field '%s'", n->s);
    }
    die(n->line, "not assignable"); return 0;
}
/* load from the address in acc; arrays decay to pointers */
static Type *value_of(Type *t, int ln) {
    if (t->kind == TY_ARR) return ptr_to(t->base);
    if (t->kind == TY_STRUCT) die(ln, "use a struct through its fields or &");
    load(t); return t;
}
static void args(Node *n, int count) {
    if ((int)n->num != count) die(n->line, "%s expects %d arguments", n->s, count);
    for (Node *a = n->a; a; a = a->next) { gen(a); push(); }
    for (int i = count - 1; i >= 0; i--) pop_reg(i);
}
static Type *gen_call(Node *n) {
    if (!strcmp(n->s, "sys_write") || !strcmp(n->s, "sys_exit")) {
        if (freestanding) die(n->line, "%s is not available in --freestanding", n->s);
        int w = n->s[4] == 'w';
        args(n, w ? 3 : 1);
        if (arm) emit("  mov x8, #%d\n  svc #0", w ? 64 : 93);
        else emit("  movq $%d, %%rax\n  syscall", w ? 1 : 60);
        return &ty_i64;
    }
    if (!strcmp(n->s, "sys_open") || !strcmp(n->s, "sys_read") || !strcmp(n->s, "sys_close")) {
        if (freestanding) die(n->line, "%s is not available in --freestanding", n->s);
        if (n->s[4] == 'o') { /* openat(AT_FDCWD, path, O_RDONLY) */
            if (n->num != 1) die(n->line, "sys_open(path)");
            gen(n->a);
            if (arm) emit("  mov x1, x0\n  mov x0, #-100\n  mov x2, #0\n  mov x8, #56\n  svc #0");
            else emit("  movq %%rax, %%rsi\n  movq $-100, %%rdi\n  xorl %%edx, %%edx\n  movq $257, %%rax\n  syscall");
        } else {
            int rd = n->s[4] == 'r';
            args(n, rd ? 3 : 1);
            if (arm) emit("  mov x8, #%d\n  svc #0", rd ? 63 : 57);
            else emit("  movq $%d, %%rax\n  syscall", rd ? 0 : 3);
        }
        return &ty_i64;
    }
    if (!strcmp(n->s, "mmio_read")) {
        if (n->num != 1) die(n->line, "mmio_read(ptr)");
        Type *t = gen(n->a); if (t->kind != TY_PTR || t->base->kind != TY_INT) die(n->line, "mmio needs an integer pointer");
        load(t->base); if (arm) emit("  dsb sy");
        return t->base;
    }
    if (!strcmp(n->s, "mmio_write")) {
        if (n->num != 2) die(n->line, "mmio_write(ptr, value)");
        Type *t = gen(n->a); if (t->kind != TY_PTR || t->base->kind != TY_INT) die(n->line, "mmio needs an integer pointer");
        push(); gen(n->a->next); if (arm) emit("  dsb sy");
        store(t->base); return &ty_void;
    }
    Func *f = funcs; while (f && strcmp(f->name, n->s)) f = f->next;
    if (!f) die(n->line, "unknown function '%s'", n->s);
    args(n, f->nparams);
    emit(arm ? "  bl nk_%s" : "  call nk_%s", f->name);
    truncate_to(f->ret);
    return f->ret;
}
static Type *gen(Node *n) {
    switch (n->kind) {
    case N_NUM: imm(n->num); return n->type ? n->type : &ty_u64;
    case N_STR: string_lit(n->s, n->len); return ptr_to(&ty_u8);
    case N_NAME: case N_INDEX: case N_FIELD: return value_of(gen_addr(n), n->line);
    case N_CALL: return gen_call(n);
    case N_CAST: gen(n->a); truncate_to(n->type); return n->type;
    case N_UN: {
        if (!strcmp(n->s, "*")) return value_of(gen_addr(n), n->line);
        if (!strcmp(n->s, "&")) return ptr_to(gen_addr(n->a));
        Type *t = gen(n->a);
        if (*n->s == '-') { emit(arm ? "  neg x0, x0" : "  negq %%rax"); t = &ty_i64; }
        else if (*n->s == '~') { emit(arm ? "  mvn x0, x0" : "  notq %%rax"); truncate_to(t); }
        else { if (arm) emit("  cmp x0, #0\n  cset x0, eq"); else emit("  testq %%rax, %%rax\n  sete %%al\n  movzbl %%al, %%eax"); t = &ty_bool; }
        return t;
    }
    case N_BIN: {
        const char *op = n->s;
        if (!strcmp(op, "&&") || !strcmp(op, "||")) {
            int end = labels++, isor = *op == '|';
            for (int i = 0; i < 2; i++) {
                gen(i ? n->b : n->a);
                if (arm) emit("  cmp x0, #0\n  cset x0, ne"); else emit("  testq %%rax, %%rax\n  setne %%al\n  movzbl %%al, %%eax");
                if (!i) { if (isor) { if (arm) emit("  cbnz x0, .L%d", end); else emit("  testq %%rax, %%rax\n  jnz .L%d", end); } else jz(end); }
            }
            label(end); return &ty_bool;
        }
        Type *a = gen(n->a); push(); Type *b = gen(n->b); push();
        pop_reg(0); /* right operand */
        if (arm) emit("  mov x2, x0"); else emit("  movq %%rdi, %%rsi");
        if (arm) emit("  ldr x0, [sp], #16"); else emit("  popq %%rax\n  movq %%rsi, %%rcx");
        /* now: left = x0/rax, right = x2/rcx */
        int sg = a == &ty_i64 || b == &ty_i64;
        Type *res = a->size >= b->size ? a : b;
        if (sg) res = &ty_i64;
        if (a->kind == TY_PTR && (*op == '+' || *op == '-') && !op[1]) {
            if (b->kind == TY_PTR) die(n->line, "pointer arithmetic with two pointers");
            if (arm) emit("  ldr x9, =%d\n  mul x2, x2, x9", a->base->size); else emit("  imulq $%d, %%rcx", a->base->size);
            res = a;
        }
        static const char *names[] = { "+","-","*","&","|","^","<<",">>" };
        static const char *x86[] = { "addq %rcx, %rax","subq %rcx, %rax","imulq %rcx, %rax","andq %rcx, %rax","orq %rcx, %rax","xorq %rcx, %rax","shlq %cl, %rax","shrq %cl, %rax" };
        static const char *a64[] = { "add","sub","mul","and","orr","eor","lsl","lsr" };
        for (int i = 0; i < 8; i++) if (!strcmp(op, names[i])) {
            if (i == 7 && a == &ty_i64) { if (arm) emit("  asr x0, x0, x2"); else emit("  sarq %%cl, %%rax"); }
            else if (arm) emit("  %s x0, x0, x2", a64[i]); else emit("  %s", x86[i]);
            truncate_to(res); return res;
        }
        if (*op == '/' || *op == '%') {
            if (arm) {
                emit("  %s x3, x0, x2", sg ? "sdiv" : "udiv");
                if (*op == '/') emit("  mov x0, x3"); else emit("  msub x0, x3, x2, x0");
            } else {
                emit(sg ? "  cqto\n  idivq %%rcx" : "  xorl %%edx, %%edx\n  divq %%rcx");
                if (*op == '%') emit("  movq %%rdx, %%rax");
            }
            truncate_to(res); return res;
        }
        const char *cc = !strcmp(op, "==") ? "eq" : !strcmp(op, "!=") ? "ne"
            : !strcmp(op, "<") ? (sg ? "lt" : "lo") : !strcmp(op, "<=") ? (sg ? "le" : "ls")
            : !strcmp(op, ">") ? (sg ? "gt" : "hi") : (sg ? "ge" : "hs");
        if (arm) emit("  cmp x0, x2\n  cset x0, %s", cc);
        else {
            const char *s = !strcmp(cc,"eq") ? "e" : !strcmp(cc,"ne") ? "ne" : !strcmp(cc,"lt") ? "l" : !strcmp(cc,"lo") ? "b"
                : !strcmp(cc,"le") ? "le" : !strcmp(cc,"ls") ? "be" : !strcmp(cc,"gt") ? "g" : !strcmp(cc,"hi") ? "a" : !strcmp(cc,"ge") ? "ge" : "ae";
            emit("  cmpq %%rcx, %%rax\n  set%s %%al\n  movzbl %%al, %%eax", s);
        }
        return &ty_bool;
    }
    }
    die(n->line, "bad expression"); return 0;
}
static void gen_block(Node *n);
static void gen_stmt(Node *n) {
    switch (n->kind) {
    case N_LET: {
        frame = (frame + n->type->size + 7) / 8 * 8;
        Var *v = zalloc(sizeof *v); v->name = n->s; v->type = n->type; v->off = frame;
        if (n->a) {
            if (n->type->kind == TY_ARR || n->type->kind == TY_STRUCT) die(n->line, "arrays/structs have no initializer");
            local_addr(v->off); push(); gen(n->a); store(v->type);
        }
        v->next = locals; locals = v; break;
    }
    case N_ASSIGN: {
        Type *t = gen_addr(n->a);
        if (t->kind == TY_ARR || t->kind == TY_STRUCT) die(n->line, "cannot assign whole arrays/structs");
        push(); gen(n->b); store(t); break;
    }
    case N_EXPR: gen(n->a); break;
    case N_IF: {
        int no = labels++, end = labels++;
        gen(n->a); jz(no); gen_block(n->b); jmp(end); label(no);
        if (n->c) { if (n->c->kind == N_IF) gen_stmt(n->c); else gen_block(n->c); }
        label(end); break;
    }
    case N_WHILE: {
        int top = labels++, end = labels++, ob = brk_label, oc = cont_label;
        brk_label = end; cont_label = top;
        label(top); gen(n->a); jz(end); gen_block(n->b); jmp(top); label(end);
        brk_label = ob; cont_label = oc; break;
    }
    case N_BREAK: case N_CONT: {
        int l = n->kind == N_BREAK ? brk_label : cont_label;
        if (l < 0) die(n->line, "not inside a loop");
        jmp(l); break;
    }
    case N_RET: if (n->a) gen(n->a); else imm(0); jmp(ret_label); break;
    case N_ASM: for (Node *s = n->a; s; s = s->next) emit("  %s", s->s); break;
    }
}
static void gen_block(Node *n) {
    Var *saved = locals;
    for (; n; n = n->next) gen_stmt(n);
    locals = saved;
}
static void gen_func(Func *f) {
    char *body; size_t len; FILE *real = out;
    out = open_memstream(&body, &len);
    locals = 0; frame = 0; ret_label = labels++;
    int i = 0;
    for (Var *p = f->params; p; p = p->next, i++) {
        frame += 8; Var *v = zalloc(sizeof *v); *v = *p; v->off = frame; v->next = locals; locals = v;
        static const char *r[] = { "rdi","rsi","rdx","rcx","r8","r9" };
        /* must not touch x0: it still holds the first argument */
        if (arm) emit("  ldr x9, =%d\n  sub x9, x29, x9\n  str x%d, [x9]", v->off, i);
        else emit("  movq %%%s, -%d(%%rbp)", r[i], v->off);
    }
    gen_block(f->body);
    imm(0); label(ret_label);
    fclose(out); out = real;
    frame = (frame + 15) / 16 * 16;
    emit("  .globl nk_%s\nnk_%s:", f->name, f->name);
    if (arm) emit("  stp x29, x30, [sp, #-16]!\n  mov x29, sp\n  ldr x9, =%d\n  sub sp, sp, x9", frame);
    else emit("  pushq %%rbp\n  movq %%rsp, %%rbp\n  subq $%d, %%rsp", frame);
    fputs(body, out); free(body);
    if (arm) emit("  mov sp, x29\n  ldp x29, x30, [sp], #16\n  ret\n  .ltorg");
    else emit("  leave\n  ret");
}
static void codegen(void) {
    emit("  .text");
    if (!freestanding) {
        int has = 0; for (Func *f = funcs; f; f = f->next) if (!strcmp(f->name, "main")) has = 1;
        if (!has) die(0, "no main function");
        emit("  .globl _start\n_start:");
        if (arm) emit("  ldr x0, [sp]\n  add x1, sp, #8\n  bl nk_main\n  mov x8, #93\n  svc #0");
        else emit("  movq (%%rsp), %%rdi\n  leaq 8(%%rsp), %%rsi\n  andq $-16, %%rsp\n  call nk_main\n  movq %%rax, %%rdi\n  movq $60, %%rax\n  syscall");
    }
    for (Func *f = funcs; f; f = f->next) gen_func(f);
    for (Var *v = globals; v; v = v->next) {
        emit("  .data\n  .balign 16\n  .globl nk_%s\nnk_%s:", v->name, v->name);
        if (v->init) emit(v->type->size == 1 ? "  .byte %llu" : v->type->size == 2 ? "  .2byte %llu" : v->type->size == 4 ? "  .4byte %llu" : "  .8byte %llu", v->init);
        else emit("  .zero %d", v->type->size);
    }
    for (Meta *m = metas; m; m = m->next) {
        emit("  .section .nekuro.%s,\"a\"", m->kind);
        for (int i = 0; i < m->len; i++) emit("  .byte %d", (unsigned char)m->text[i]);
    }
    emit("  .section .note.GNU-stack,\"\",%sprogbits", arm ? "%" : "@");
}

/* ---------- driver ---------- */
static void run(char *const argv[]) {
    pid_t p = fork(); int st = 0;
    if (p == 0) { execvp(argv[0], argv); perror(argv[0]); _exit(127); }
    if (p < 0 || waitpid(p, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) die(0, "%s failed", argv[0]);
}
int main(int argc, char **argv) {
    const char *in = 0, *output = "a.out", *metadir = 0; int asm_only = 0;
#ifdef __aarch64__
    arm = 1;
#endif
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) output = argv[++i];
        else if (!strcmp(argv[i], "--target") && i + 1 < argc) {
            char *t = argv[++i];
            if (!strcmp(t, "aarch64")) arm = 1; else if (!strcmp(t, "x86_64")) arm = 0; else die(0, "unknown target %s", t);
        }
        else if (!strcmp(argv[i], "--emit-meta") && i + 1 < argc) metadir = argv[++i];
        else if (!strcmp(argv[i], "--freestanding")) freestanding = 1;
        else if (!strcmp(argv[i], "-S")) asm_only = 1;
        else if (argv[i][0] != '-' && !in) in = argv[i];
        else die(0, "bad argument %s", argv[i]);
    }
    if (!in) die(0, "usage: nkc0 file.nk -o out [--target aarch64|x86_64] [--freestanding] [-S] [--emit-meta dir]");
    FILE *f = fopen(in, "rb"); if (!f) die(0, "cannot open %s", in);
    char *src = 0; size_t n = 0, r; char buf[4096];
    while ((r = fread(buf, 1, sizeof buf, f)) > 0) { src = realloc(src, n + r + 1); memcpy(src + n, buf, r); n += r; }
    fclose(f); if (!src) die(0, "empty file"); src[n] = 0;
    lex(src); program();

    size_t L = strlen(output) + 8; char *s = zalloc(L), *o = zalloc(L);
    snprintf(s, L, asm_only ? "%s" : "%s.s", output); snprintf(o, L, freestanding ? "%s" : "%s.o", output);
    out = fopen(s, "w"); if (!out) die(0, "cannot write %s", s);
    codegen(); fclose(out);
    for (Meta *m = metas; metadir && m; m = m->next) {
        char path[1024]; snprintf(path, sizeof path, "%s/%s", metadir, m->kind);
        FILE *mf = fopen(path, "w"); if (!mf) die(0, "cannot write %s", path);
        fwrite(m->text, 1, m->len, mf); fclose(mf);
    }
    if (asm_only) return 0;
    char *cc[] = { "clang", arm ? "--target=aarch64-linux-gnu" : "--target=x86_64-linux-gnu", "-c", s, "-o", o, 0 };
    run(cc);
    if (!freestanding) {
        char *ld[] = { "ld.lld", "-static", "-e", "_start", o, "-o", (char *)output, 0 };
        run(ld); unlink(o);
    }
    unlink(s);
    return 0;
}
