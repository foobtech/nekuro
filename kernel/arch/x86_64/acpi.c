/* Power off and reset by talking to the hardware, so we do not depend on the
 * firmware's runtime call (it faults on some machines). */
#include "../../sys.h"
static void outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(p)); }
static void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(p)); }
static uint16_t inw(uint16_t p) { uint16_t v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t u64(const uint8_t *p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }
static int is(const uint8_t *p, const char *s) { while (*s) if (*p++ != *s++) return 0; return 1; }
static void pause_ms(int ms) { uint64_t t = arch_ticks(); while (arch_ticks() - t < ms * B->tsc_per_ms) __asm__ volatile("pause"); }

void acpi_reset(void) { outb(0xcf9, 2); pause_ms(10); outb(0xcf9, 6); pause_ms(500); }
/* returns only if it could not turn the machine off */
void acpi_poweroff(void) {
    const uint8_t *rsdp = B->rsdp;
    if (!rsdp || !is(rsdp, "RSD PTR ") || rsdp[15] < 2) return;
    const uint8_t *xsdt = (const uint8_t *)u64(rsdp + 24), *fadt = 0;
    if (!xsdt || !is(xsdt, "XSDT")) return;
    for (uint32_t off = 36; off + 8 <= u32(xsdt + 4); off += 8) {
        const uint8_t *t = (const uint8_t *)u64(xsdt + off);
        if (is(t, "FACP")) fadt = t;
    }
    if (!fadt) return;
    const uint8_t *dsdt = (const uint8_t *)(u32(fadt + 4) >= 148 && u64(fadt + 140) ? u64(fadt + 140) : u32(fadt + 40));
    if (!dsdt || !is(dsdt, "DSDT")) return;
    uint32_t len = u32(dsdt + 4);
    for (uint32_t i = 36; i + 12 < len; i++) {
        if (!is(dsdt + i, "_S5_") || dsdt[i + 4] != 0x12) continue;    /* a package */
        const uint8_t *p = dsdt + i + 5;
        p += (*p >> 6) + 2;                                            /* length, count */
        if (*p == 0x0a) p++;
        uint16_t a = *p++;
        if (*p == 0x0a) p++;
        uint16_t b = *p;
        uint16_t pm1a = u32(fadt + 64), pm1b = u32(fadt + 68), smi = u32(fadt + 48);
        if (!pm1a) return;
        if (smi && fadt[52] && !(inw(pm1a) & 1)) {                     /* enter ACPI mode */
            outb(smi, fadt[52]);
            for (int w = 0; w < 300 && !(inw(pm1a) & 1); w++) pause_ms(10);
        }
        outw(pm1a, (inw(pm1a) & ~0x1c00) | a << 10 | 1 << 13);
        if (pm1b) outw(pm1b, (inw(pm1b) & ~0x1c00) | b << 10 | 1 << 13);
        pause_ms(1000);
        return;
    }
}
