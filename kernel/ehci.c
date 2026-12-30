/* Polled EHCI (USB 2) driver: root ports, one level of high-speed hub (Intel
 * chipsets put one in front of every port) and bulk-only drives. */
#include "usb.h"
typedef struct { uint32_t next, alt, token, buf[5], hi[5]; uint32_t pad[3]; } __attribute__((aligned(64))) Qtd;
typedef struct { uint32_t link, chars, caps, cur, next, alt, token, buf[5], hi[5]; uint32_t pad[15]; } __attribute__((aligned(128))) Qh;
typedef struct { int addr, mps0, ep[2], mps[2], toggle[2]; } Dev;
static Qh qh; static Qtd td[3];
static uint8_t data[512], setup[8], dbuf[4096] __attribute__((aligned(4096))), wrap[64] __attribute__((aligned(64)));
static volatile uint32_t *op;
static int naddr;

static void wait_ms(int ms) { uint64_t t = arch_ticks(); while (arch_ticks() - t < ms * B->tsc_per_ms) __asm__ volatile("pause"); }
static int until(volatile uint32_t *r, uint32_t mask, uint32_t want, int ms) {
    uint64_t end = arch_ticks() + ms * B->tsc_per_ms;
    while ((*r & mask) != want) if (arch_ticks() > end) return 0;
    return 1;
}
static uint32_t phys(const void *p) { return (uint32_t)(uint64_t)p; }
static void fill(Qtd *t, int pid, int toggle, const void *p, int len) {
    memset(t, 0, sizeof *t);
    t->next = t->alt = 1;
    t->token = (uint32_t)toggle << 31 | len << 16 | 1 << 15 | 3 << 10 | pid << 8 | 0x80;
    t->buf[0] = phys(p);
    for (int i = 1; i < 5; i++) t->buf[i] = (phys(p) & ~0xfffu) + i * 4096;
}
/* run the chain td[0..n-1] on one endpoint; *toggle is updated if given */
static int run(int addr, int ep, int mps, int n, int *toggle) {
    for (int i = 0; i + 1 < n; i++) td[i].next = phys(&td[i + 1]);
    memset(&qh, 0, sizeof qh);
    qh.link = phys(&qh) | 2;
    qh.chars = addr | ep << 8 | 2 << 12 | (toggle ? 0 : 1 << 14) | 1 << 15 | mps << 16;
    qh.caps = 1u << 30;
    qh.next = phys(&td[0]); qh.alt = 1;
    if (toggle) qh.token = (uint32_t)*toggle << 31;
    __asm__ volatile("" ::: "memory");
    op[6] = phys(&qh);
    op[0] |= 1 << 5;
    int ok = 0;
    uint64_t end = arch_ticks() + 5000 * B->tsc_per_ms;
    while (arch_ticks() < end) {
        volatile Qtd *v = td;
        int halted = 0; for (int i = 0; i < n; i++) halted |= v[i].token & 0x40;
        if (halted) break;
        if (!(v[n - 1].token & 0x80)) { ok = 1; break; }
    }
    op[0] &= ~(1u << 5);
    until(&op[1], 1 << 15, 0, 100);
    if (toggle) *toggle = ((volatile Qh *)&qh)->token >> 31;
    return ok;
}
static int control(Dev *d, int type, int req, int value, int index, void *p, int len) {
    uint8_t s[8] = { type, req, value, value >> 8, index, index >> 8, len, len >> 8 };
    int in = type & 0x80, n = 0;
    memcpy(setup, s, 8);
    fill(&td[n++], 2, 0, setup, 8);
    if (len) fill(&td[n++], in ? 1 : 0, 1, p, len);
    fill(&td[n++], in && len ? 0 : 1, 1, setup, 0);
    return run(d->addr, 0, d->mps0, n, 0);
}
static int bulk(Disk *k, int in, void *p, int len) {
    Dev *d = k->host;
    for (int done = 0; done < len;) {
        int c = len - done < 16384 ? len - done : 16384;
        fill(&td[0], in, 0, (uint8_t *)p + done, c);
        if (!run(d->addr, d->ep[in] & 15, d->mps[in], 1, &d->toggle[in])) return 0;
        done += c;
    }
    return 1;
}
/* a freshly reset high-speed device is waiting at address 0 */
static void device(int port, UsbDev *list, int max, int *found, int depth);
static void hub(Dev *h, int port, UsbDev *list, int max, int *found) {
    if (!control(h, 0xa0, 6, 0x2900, 0, data, 8)) return;
    int n = data[2], settle = data[5] * 2;
    for (int p = 1; p <= n; p++) control(h, 0x23, 3, 8, p, 0, 0);       /* port power */
    wait_ms(settle + 100);
    for (int p = 1; p <= n && *found < max; p++) {
        if (!control(h, 0xa3, 0, 0, p, data, 4) || !(data[0] & 1)) continue;
        control(h, 0x23, 3, 4, p, 0, 0);                                /* port reset */
        wait_ms(60);
        control(h, 0x23, 1, 20, p, 0, 0);
        wait_ms(20);
        if (!control(h, 0xa3, 0, 0, p, data, 4) || !(data[0] & 2)) continue;
        if (data[1] & 4) device(port * 10 + p, list, max, found, 1);    /* high speed only */
        else control(h, 0x23, 1, 1, p, 0, 0);                           /* disable others */
    }
}
static void device(int port, UsbDev *list, int max, int *found, int depth) {
    Dev d = { .addr = 0, .mps0 = 64 };
    if (!control(&d, 0x80, 6, 0x100, 0, data, 8)) return;
    d.mps0 = data[7];
    int addr = naddr++;
    if (!control(&d, 0, 5, addr, 0, 0, 0)) return;
    d.addr = addr; wait_ms(10);
    if (!control(&d, 0x80, 6, 0x100, 0, data, 18)) return;
    int vendor = data[8] | data[9] << 8, product = data[10] | data[11] << 8, cls = data[4], name = data[15];
    int drive = 0, config = 1;
    if (control(&d, 0x80, 6, 0x200, 0, data, 9)) {
        int total = data[2] | data[3] << 8; if (total > 512) total = 512;
        if (control(&d, 0x80, 6, 0x200, 0, data, total)) {
            config = data[5];
            int c = cls;
            drive = usb_parse_config(data, total, &c, d.ep, d.mps);
            if (!cls) cls = c;
        }
    }
    if (cls == 9 && !depth) {                   /* look behind the hub, don't list it */
        if (control(&d, 0, 9, config, 0, 0, 0)) hub(&d, port, list, max, found);
        return;
    }
    UsbDev *u = &list[(*found)++];
    memset(u, 0, sizeof *u);
    u->port = port; u->ehci = 1; u->speed = 3; u->vendor = vendor; u->product = product; u->class_code = cls;
    if (name && control(&d, 0x80, 6, 0x300 | name, 0x409, data, 255))
        for (int i = 0; i < 31 && 2 + 2 * i < data[0]; i++) u->name[i] = data[2 + 2 * i] >= 32 && data[2 + 2 * i] < 127 ? data[2 + 2 * i] : '?';
    if (!drive || !control(&d, 0, 9, config, 0, 0, 0)) return;
    wait_ms(100);
    Disk k = { bulk, &d, dbuf, wrap };
    usb_read_disk(&k, u);
}
int ehci_scan(const PciDev *pd, UsbDev *list, int max) {
    if (!pd->base || !pd->mem_on || (uint64_t)&qh >> 32) return -1;
    volatile uint8_t *regs = (volatile uint8_t *)pd->base;
    uint32_t caps = *(volatile uint32_t *)regs, params = *(volatile uint32_t *)(regs + 4),
             hcc = *(volatile uint32_t *)(regs + 8);
    if (caps == 0xffffffff) return -1;
    op = (volatile uint32_t *)(regs + (caps & 0xff));
    usb_takeover_ehci(pd, hcc >> 8 & 0xff);
    op[0] &= ~1u;
    if (!until(&op[1], 1 << 12, 1 << 12, 100)) return -1;       /* halted */
    op[0] |= 2;                                                 /* reset */
    if (!until(&op[0], 2, 0, 500)) return -1;
    op[4] = 0;                                                  /* 4 GiB segment */
    op[2] = 0;                                                  /* no interrupts */
    op[0] = 0x00080001;                                         /* run */
    op[16] = 1;                                                 /* ports are ours */
    int ports = params & 15, found = 0;
    naddr = 1;
    for (int i = 0; i < ports; i++) op[17 + i] = (op[17 + i] & ~0x2au) | 1 << 12;    /* power */
    wait_ms(200);
    for (int i = 0; i < ports && found < max; i++) {
        volatile uint32_t *sc = &op[17 + i];
        if (!(*sc & 1)) continue;
        *sc = (*sc & ~0x2eu) | 1 << 8;                          /* reset the port */
        wait_ms(60);
        *sc &= ~(0x2au | 1u << 8);
        until(sc, 1 << 8, 0, 20);
        wait_ms(20);
        if (*sc & 4) device(i + 1, list, max, &found, 0);       /* enabled = high speed */
    }
    op[0] &= ~1u;
    until(&op[1], 1 << 12, 1 << 12, 100);
    return found;
}
