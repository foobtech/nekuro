#include "../../sys.h"
static inline uint8_t inb(uint16_t p) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(p)); return v; }
uint64_t arch_ticks(void) { uint32_t a, d; __asm__ volatile("rdtsc" : "=a"(a), "=d"(d)); return (uint64_t)d << 32 | a; }
void arch_halt(void) { for (;;) __asm__ volatile("cli; hlt"); }
void arch_crash(void) { __asm__ volatile("ud2"); }

/* ---- exceptions ---- */
typedef struct { uint16_t lo, sel; uint8_t ist, attr; uint16_t mid; uint32_t hi, zero; } __attribute__((packed)) Gate;
typedef struct { uint64_t rip, cs, flags, rsp, ss; } Frame;
static Gate idt[256];
#define H(n, name) __attribute__((interrupt)) static void n(Frame *f) { panic(name, f->rip, 0); }
#define HE(n, name) __attribute__((interrupt)) static void n(Frame *f, uint64_t c) { panic(name, f->rip, c); }
H(de, "divide error") H(ud, "invalid opcode") HE(df, "double fault")
HE(gp, "general protection fault") HE(pf, "page fault")
static void gate(int n, void *fn) {
    uint64_t a = (uint64_t)fn; uint16_t cs; __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    idt[n] = (Gate){ a, cs, 0, 0x8e, a >> 16, a >> 32, 0 };
}
void arch_init(void) {
    __asm__ volatile("cli");            /* everything is polled for now */
    gate(0, de); gate(6, ud); gate(8, df); gate(13, gp); gate(14, pf);
    struct { uint16_t limit; void *base; } __attribute__((packed)) p = { sizeof idt - 1, idt };
    __asm__ volatile("lidt %0" : : "m"(p));
    for (int i = 0; i < 64 && (inb(0x64) & 1); i++) inb(0x60);
}

/* ---- PS/2 keyboard (laptop keyboards), US layout ---- */
int arch_getchar(void) {
    static const char lo[58] = "\0\0331234567890-=\b\tqwertyuiop[]\n\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
    static const char up[58] = "\0\033!@#$%^&*()_+\b\tQWERTYUIOP{}\n\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
    static int shift, ctrl, caps, ext;
    uint8_t st = inb(0x64);
    if (!(st & 1)) return -1;
    uint8_t s = inb(0x60);
    if (st & 0x20) return -1;           /* touchpad byte */
    if (s == 0xe0) { ext = 1; return -1; }
    int release = s & 0x80, e = ext; s &= 0x7f; ext = 0;
    if (s == 0x2a || s == 0x36) { if (!e) shift = !release; return -1; }
    if (s == 0x1d) { ctrl = !release; return -1; }
    if (release) return -1;
    if (s == 0x3a) { caps = !caps; return -1; }
    if (e) switch (s) {
        case 0x48: return K_UP; case 0x50: return K_DOWN; case 0x4b: return K_LEFT; case 0x4d: return K_RIGHT;
        case 0x47: return K_HOME; case 0x4f: return K_END; case 0x53: return K_DEL; case 0x1c: return '\n';
        case 0x35: return '/'; default: return -1;
    }
    if (s >= 58) return -1;
    char c = shift ? up[s] : lo[s];
    if (caps && c >= 'a' && c <= 'z') c -= 32; else if (caps && shift && c >= 'A' && c <= 'Z') c += 32;
    if (ctrl && (c | 32) >= 'a' && (c | 32) <= 'z') return (c | 32) - 'a' + 1;
    return c ? c : -1;
}
void arch_cpu_name(char out[49]) {
    uint32_t *r = (uint32_t *)out, a, b, c, d;
    for (int i = 0; i < 3; i++) {
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000002 + i), "c"(0));
        r[i*4] = a; r[i*4+1] = b; r[i*4+2] = c; r[i*4+3] = d;
    }
    out[48] = 0;
}

/* ---- timer interrupt and context switch ---- */
static inline void outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(p)); }
void isr_timer(void);
void isr_ignore(void);
__asm__(
    ".globl isr_ignore\n isr_ignore: iretq\n"
    ".globl isr_timer\n isr_timer:\n"
    "pushq %rax; pushq %rbx; pushq %rcx; pushq %rdx; pushq %rsi; pushq %rdi; pushq %rbp; pushq %r8\n"
    "pushq %r9; pushq %r10; pushq %r11; pushq %r12; pushq %r13; pushq %r14; pushq %r15\n"
    "movb $0x20, %al; outb %al, $0x20\n"
    "cld; movq %rsp, %rcx; subq $32, %rsp; call sched; movq %rax, %rsp\n"
    "popq %r15; popq %r14; popq %r13; popq %r12; popq %r11; popq %r10; popq %r9; popq %r8\n"
    "popq %rbp; popq %rdi; popq %rsi; popq %rdx; popq %rcx; popq %rbx; popq %rax; iretq\n");
uint64_t arch_new_stack(void *top, void (*fn)(Proc *), Proc *arg) {
    uint16_t cs, ss;
    __asm__ volatile("mov %%cs, %0; mov %%ss, %1" : "=r"(cs), "=r"(ss));
    uint64_t *s = top;
    s -= 5;                              /* keeps the entry stack MS ABI aligned */
    uint64_t rsp = (uint64_t)s;
    *--s = ss; *--s = rsp; *--s = 0x202; *--s = cs; *--s = (uint64_t)fn;
    for (int i = 0; i < 15; i++) *--s = i == 2 ? (uint64_t)arg : 0;   /* rcx */
    return (uint64_t)s;
}
void arch_timer_start(void) {
    for (int i = 32; i < 256; i++) gate(i, isr_ignore);
    gate(32, isr_timer);
    outb(0x20, 0x11); outb(0xa0, 0x11); outb(0x21, 32); outb(0xa1, 40);
    outb(0x21, 4); outb(0xa1, 2); outb(0x21, 1); outb(0xa1, 1);
    outb(0x21, 0xfe); outb(0xa1, 0xff);  /* only the timer */
    outb(0x43, 0x36); outb(0x40, 11932 & 0xff); outb(0x40, 11932 >> 8);  /* 100 Hz */
    __asm__ volatile("sti");
}
/* firmware calls must not be interrupted */
int arch_time(EfiTime *t) {
    __asm__ volatile("cli"); int r = B->rt->get_time(t, 0) != 0; __asm__ volatile("sti");
    return r;
}
void arch_reset(int type) {
    __asm__ volatile("cli");
    if (type == 2) acpi_poweroff(); else acpi_reset();
    B->rt->reset_system(type, 0, 0, 0);         /* only if that did nothing */
    __asm__ volatile("sti");
}
