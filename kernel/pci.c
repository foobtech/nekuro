/* PCI scan and a read-only look at the USB ports. Nothing is written to the
 * controllers, so this cannot disturb the stick. */
#include "sys.h"
static uint32_t cfg(int bus, int dev, int fn, int off) {
    uint32_t addr = 0x80000000u | bus << 16 | dev << 11 | fn << 8 | (off & 0xfc), v;
    __asm__ volatile("outl %0, %1" : : "a"(addr), "Nd"((uint16_t)0xcf8));
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"((uint16_t)0xcfc));
    return v;
}
static void cfg_write(const PciDev *d, int off, uint32_t v) {
    uint32_t addr = 0x80000000u | d->bus << 16 | d->dev << 11 | d->fn << 8 | (off & 0xfc);
    __asm__ volatile("outl %0, %1" : : "a"(addr), "Nd"((uint16_t)0xcf8));
    __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"((uint16_t)0xcfc));
}
static void wait_ms(int ms) { uint64_t t = arch_ticks(); while (arch_ticks() - t < ms * B->tsc_per_ms) __asm__ volatile("pause"); }
static int wait_clear(volatile uint32_t *r, uint32_t bits) {
    for (int i = 0; i < 1000; i++) { if (!(*r & bits)) return 1; wait_ms(1); }
    return 0;
}
/* Take the xHCI controller over from the firmware, reset it and power its
 * ports. This talks to the controller only; nothing is sent to any device. */
int usb_start(const PciDev *d) {
    if (d->class_code != 0x0c0330 || !d->base || !d->mem_on) return 0;
    volatile uint8_t *regs = (volatile uint8_t *)d->base;
    volatile uint32_t *r32 = (volatile uint32_t *)regs;
    if (r32[0] == 0xffffffff) return 0;
    uint32_t off = r32[4] >> 16;                    /* extended capabilities */
    for (int i = 0; off && i < 64; i++) {
        volatile uint32_t *cap = r32 + off;
        if ((*cap & 0xff) == 1) {                   /* firmware handoff */
            *cap |= 1u << 24;
            wait_clear(cap, 1u << 16);
            cap[1] = 0xe0000000;                    /* no more firmware interrupts */
        }
        uint32_t next = *cap >> 8 & 0xff;
        off = next ? off + next : 0;
    }
    cfg_write(d, 4, (cfg(d->bus, d->dev, d->fn, 4) & 0xffff) | 6);   /* memory + DMA */
    if (d->vendor == 0x8086) {                      /* route shared Intel ports to xHCI */
        cfg_write(d, 0xd8, cfg(d->bus, d->dev, d->fn, 0xdc));
        cfg_write(d, 0xd0, cfg(d->bus, d->dev, d->fn, 0xd4));
    }
    volatile uint32_t *op = (volatile uint32_t *)(regs + (r32[0] & 0xff));
    op[0] &= ~1u;                                   /* stop */
    for (int i = 0; i < 100 && !(op[1] & 1); i++) wait_ms(1);
    op[0] |= 2;                                     /* reset */
    wait_ms(1);
    if (!wait_clear(&op[0], 2) || !wait_clear(&op[1], 1u << 11)) return -1;
    int n = r32[1] >> 24;
    for (int i = 0; i < n; i++) {
        volatile uint32_t *sc = op + 0x100 + 4 * i;
        *sc = (*sc & 0x0e00c3e0) | 1u << 9;         /* port power */
    }
    wait_ms(500);                                   /* let devices show up */
    return 1;
}
/* ask the firmware to let go of an EHCI controller */
void usb_takeover_ehci(const PciDev *d, int off) {
    cfg_write(d, 4, (cfg(d->bus, d->dev, d->fn, 4) & 0xffff) | 6);
    if (off < 0x40 || (cfg(d->bus, d->dev, d->fn, off) & 0xff) != 1) return;
    cfg_write(d, off, cfg(d->bus, d->dev, d->fn, off) | 1u << 24);
    for (int i = 0; i < 500 && cfg(d->bus, d->dev, d->fn, off) & 1u << 16; i++) {
        uint64_t t = arch_ticks(); while (arch_ticks() - t < B->tsc_per_ms) __asm__ volatile("pause");
    }
    cfg_write(d, off + 4, 0);           /* no firmware interrupts */
}
uint32_t pci_read(const PciDev *d, int off) { return cfg(d->bus, d->dev, d->fn, off); }
void pci_write(const PciDev *d, int off, uint32_t v) { cfg_write(d, off, v); }
void pci_scan(void (*found)(const PciDev *)) {
    for (int bus = 0; bus < 256; bus++)
        for (int dev = 0; dev < 32; dev++)
            for (int fn = 0; fn < 8; fn++) {
                uint32_t id = cfg(bus, dev, fn, 0);
                if ((id & 0xffff) == 0xffff) { if (!fn) break; continue; }
                PciDev d = { bus, dev, fn, id & 0xffff, id >> 16, cfg(bus, dev, fn, 8) >> 8, 0, 0 };
                uint32_t bar = cfg(bus, dev, fn, 0x10);
                if (!(bar & 1)) {
                    d.base = bar & ~0xfull;
                    if ((bar & 6) == 4) d.base |= (uint64_t)cfg(bus, dev, fn, 0x14) << 32;
                }
                d.mem_on = cfg(bus, dev, fn, 4) >> 1 & 1;
                found(&d);
                if (!fn && !(cfg(bus, dev, 0, 0x0c) & 0x800000)) break;  /* single function */
            }
}
