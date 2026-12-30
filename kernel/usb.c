/* A small polled xHCI driver: start the controller, reset each port with
 * something on it and read the device's descriptors. It only reads. The
 * controller is stopped again afterwards. */
#include "usb.h"
typedef struct { uint64_t param; uint32_t status, control; } Trb;
typedef volatile uint32_t Reg;
static struct {
    Reg *op, *db, *ir;
    Trb *cmd, *ev; int ncmd, nev, csz;
    uint64_t *dcbaa;
    int ccs;                            /* event ring cycle bit */
    int last;                           /* last completion code, -1 = timed out */
} x;
static void *held[600]; static int nheld;

static void wait_ms(int ms) { uint64_t t = arch_ticks(); while (arch_ticks() - t < ms * B->tsc_per_ms) __asm__ volatile("pause"); }
static void *page(void) {
    if (nheld == 600) return 0;
    void *p = page_alloc(); if (p) { memset(p, 0, 4096); held[nheld++] = p; }
    return p;
}
static void reg64(Reg *r, const void *p) { r[0] = (uint32_t)(uint64_t)p; r[1] = (uint64_t)p >> 32; }

/* next event of one type; returns its completion code, or -1 on timeout */
static int event(int type, Trb *got) {
    uint64_t end = arch_ticks() + 5000 * B->tsc_per_ms;   /* some sticks are slow */
    for (;;) {
        volatile Trb *e = &x.ev[x.nev];
        if ((e->control & 1) == (uint32_t)x.ccs) {
            Trb t = { e->param, e->status, e->control };
            x.nev = (x.nev + 1) & 255; if (!x.nev) x.ccs ^= 1;
            uint64_t dp = (uint64_t)&x.ev[x.nev] | 8;
            x.ir[6] = dp; x.ir[7] = dp >> 32;
            if ((int)(t.control >> 10 & 63) == type) { if (got) *got = t; return x.last = t.status >> 24; }
        } else if (arch_ticks() > end) return x.last = -1;
    }
}
static int command(uint64_t param, uint32_t control, int *slot) {
    if (x.ncmd >= 255) return -1;
    Trb *t = &x.cmd[x.ncmd++], got;
    t->param = param; t->status = 0;
    __asm__ volatile("" ::: "memory");
    t->control = control | 1;
    x.db[0] = 0;
    int code = event(33, &got);
    if (slot && code == 1) *slot = got.control >> 24;
    return code;
}
typedef struct { int slot, n; Trb *ring; uint8_t *buf; } Dev;
static void trb(Dev *d, uint64_t param, uint32_t status, uint32_t control) {
    Trb *t = &d->ring[d->n++]; t->param = param; t->status = status; t->control = control | 1;
}
/* GET_DESCRIPTOR over the default control pipe */
static int descriptor(Dev *d, int type, int index, int lang, int len) {
    if (d->n > 250) return 0;
    memset(d->buf, 0, len);
    uint64_t setup = 0x80 | 6 << 8 | (uint64_t)(type << 8 | index) << 16 | (uint64_t)lang << 32 | (uint64_t)len << 48;
    trb(d, setup, 8, 2 << 10 | 1 << 6 | 3 << 16);
    trb(d, (uint64_t)d->buf, len, 3 << 10 | 1 << 16);
    trb(d, 0, 0, 4 << 10 | 1 << 5);
    __asm__ volatile("" ::: "memory");
    x.db[d->slot] = 1;
    int code = event(32, 0);
    return code == 1 || code == 13;
}
/* ---- storage: bulk-only transport carrying SCSI commands (read only) ---- */
typedef struct { int slot, dci[2], n[2], cyc[2]; Trb *ring[2]; } Pipes;   /* 0 out, 1 in */
static int bulk(Disk *d, int in, void *data, int len) {
    Pipes *k = d->host;
    Trb *t = &k->ring[in][k->n[in]++];
    t->param = (uint64_t)data; t->status = len;
    __asm__ volatile("" ::: "memory");
    t->control = 1 << 10 | 1 << 5 | 1 << 2 | k->cyc[in];
    if (k->n[in] == 255) {                      /* link back to the start */
        Trb *l = &k->ring[in][255];
        l->param = (uint64_t)k->ring[in]; l->status = 0;
        l->control = 6 << 10 | 1 << 1 | k->cyc[in];
        k->cyc[in] ^= 1; k->n[in] = 0;
    }
    x.db[k->slot] = k->dci[in];
    int code = event(32, 0);
    return code == 1 || code == 13;
}
static int command_io(Disk *k, const uint8_t *cmd, int cmdlen, void *data, int len, int out) {
    uint8_t *w = k->wrap;
    memset(w, 0, 64);
    w[0] = 'U'; w[1] = 'S'; w[2] = 'B'; w[3] = 'C'; w[4] = 1;
    w[8] = len; w[9] = len >> 8; w[10] = len >> 16; w[12] = out ? 0 : 0x80; w[14] = cmdlen;
    memcpy(w + 15, cmd, cmdlen);
    if (!k->bulk(k, 0, w, 31)) return 0;
    if (len && !k->bulk(k, !out, data, len)) return 0;
    memset(w, 0, 64);
    return k->bulk(k, 1, w, 13) && w[0] == 'U' && w[3] == 'S' && !w[12];
}
static int scsi(Disk *k, const uint8_t *cmd, int cmdlen, int len) { return command_io(k, cmd, cmdlen, k->buf, len, 0); }
static DiskHook disk_hook;
void usb_disk_hook(DiskHook fn) { disk_hook = fn; }
int usb_disk_rw(void *disk, int write, uint32_t lba, void *buf, int sectors) {
    uint8_t c[10] = { write ? 0x2a : 0x28, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, sectors >> 8, sectors, 0 };
    return command_io(disk, c, 10, buf, sectors * 512, write);
}
void usb_disk_flush(void *disk) { uint8_t c[10] = { 0x35 }; command_io(disk, c, 10, 0, 0, 1); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint64_t le(const uint8_t *p, int n) { uint64_t v = 0; while (n--) v = v << 8 | p[n]; return v; }
static int read_block(Disk *k, uint32_t lba, int size) {
    uint8_t c[10] = { 0x28, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, 0, 1, 0 };
    return scsi(k, c, 10, size);
}
void usb_read_disk(Disk *k, UsbDev *out) {
    uint8_t ready[6] = { 0 }, sense[6] = { 3, 0, 0, 0, 18, 0 }, cap[10] = { 0x25 };
    int up = 0;
    for (int i = 0; i < 20 && !(up = scsi(k, ready, 6, 0)); i++) { scsi(k, sense, 6, 18); wait_ms(200); }
    out->step = up ? 4 : 3;
    if (!scsi(k, cap, 10, 8)) return;
    uint32_t last = be32(k->buf), size = be32(k->buf + 4);
    if (size < 512 || size > 4096) return;
    out->bytes = ((uint64_t)last + 1) * size;
    out->step = 5;
    if (!read_block(k, 1, size)) return;
    const char *sig = "EFI PART";
    for (int i = 0; i < 8; i++) if (k->buf[i] != sig[i]) return;
    uint64_t table = le(k->buf + 72, 8), esize = le(k->buf + 84, 4);
    if (esize < 128 || esize > size || table > 0xffffffff || !read_block(k, table, size)) return;
    /* type GUID of the nekuro data partition */
    static const uint8_t mine[16] = { 0x75,0x6b,0x65,0x6e,0x6f,0x72,0x73,0x46,0xa0,0x01,0x6b,0x75,0x72,0x6f,0x66,0x73 };
    uint64_t save_first = 0, save_count = 0;
    for (uint64_t off = 0; off + esize <= size && out->nparts < 4; off += esize) {
        uint8_t *e = k->buf + off;
        if (!le(e, 8) && !le(e + 8, 8)) continue;       /* unused entry */
        out->part_bytes[out->nparts++] = (le(e + 40, 8) - le(e + 32, 8) + 1) * size;
        int same = 1; for (int i = 0; i < 16; i++) same &= e[i] == mine[i];
        uint64_t a = le(e + 32, 8), b = le(e + 40, 8);
        if (same && a > 33 && b >= a && b <= last && b <= 0xffffffff) save_first = a, save_count = b - a + 1;
    }
    if (disk_hook && save_count && size == 512) disk_hook(k, save_first, save_count);
}
/* select the configuration and open the two bulk pipes */
static void storage(Dev *d, int port, int speed, int config, const int *ep, const int *mps, UsbDev *out) {
    Pipes p = { .slot = d->slot, .cyc = { 1, 1 } };
    Disk k = { bulk, &p, page(), page() };
    uint32_t *in = page(); p.ring[0] = page(); p.ring[1] = page();
    if (!in || !p.ring[0] || !p.ring[1] || !k.buf || !k.wrap || d->n > 250) return;
    trb(d, 0x00 | 9 << 8 | (uint64_t)config << 16, 8, 2 << 10 | 1 << 6);
    trb(d, 0, 0, 4 << 10 | 1 << 16 | 1 << 5);
    x.db[d->slot] = 1;
    out->step = 1;
    if (event(32, 0) != 1) return;
    wait_ms(100);
    out->step = 2;
    int w = x.csz / 4, top = 1;
    for (int i = 0; i < 2; i++) {
        p.dci[i] = (ep[i] & 15) * 2 + i;
        if (p.dci[i] > top) top = p.dci[i];
        uint32_t *c = in + (p.dci[i] + 1) * w;
        c[1] = 3 << 1 | (i ? 6 : 2) << 3 | mps[i] << 16;
        c[2] = (uint32_t)(uint64_t)p.ring[i] | 1; c[3] = (uint64_t)p.ring[i] >> 32;
        c[4] = 3072;
        in[1] |= 1u << p.dci[i];
    }
    in[1] |= 1;
    in[w] = speed << 20 | (uint32_t)top << 27;
    in[w + 1] = port << 16;
    if (command((uint64_t)in, 12 << 10 | d->slot << 24, 0) != 1) return;
    usb_read_disk(&k, out);
}
int usb_parse_config(const uint8_t *d, int total, int *class_code, int ep[2], int mps[2]) {
    int ifaces = 0, drive = 0;
    for (int i = 0; i + 2 <= total && d[i] >= 2 && i + d[i] <= total; i += d[i]) {
        const uint8_t *p = d + i;
        if (p[1] == 4 && d[i] >= 9) {
            if (ifaces++) break;
            *class_code = p[5];
            drive = p[5] == 8 && p[6] == 6 && p[7] == 0x50;
        } else if (p[1] == 5 && d[i] >= 7 && (p[3] & 3) == 2) {     /* bulk endpoint */
            int in = p[2] >> 7;
            ep[in] = p[2]; mps[in] = p[4] | p[5] << 8;
        }
    }
    return drive && ep[0] && ep[1];
}
static void identify(int port, int speed, UsbDev *out) {
    Dev d = {0};
    uint32_t *in = page(), *ctx = page(); d.ring = page(); d.buf = page();
    if (!in || !ctx || !d.ring || !d.buf) return;
    if (command(0, 9 << 10, &d.slot) != 1) return;
    x.dcbaa[d.slot] = (uint64_t)ctx;
    int w = x.csz / 4, mps = speed >= 4 ? 512 : speed == 3 ? 64 : 8;
    in[1] = 3;                                          /* slot + endpoint 0 */
    in[w] = speed << 20 | 1u << 27;
    in[w + 1] = port << 16;
    in[2 * w + 1] = 3 << 1 | 4 << 3 | mps << 16;
    in[2 * w + 2] = (uint32_t)(uint64_t)d.ring | 1;
    in[2 * w + 3] = (uint64_t)d.ring >> 32;
    in[2 * w + 4] = 8;
    if (command((uint64_t)in, 11 << 10 | d.slot << 24, 0) != 1) return;
    wait_ms(10);
    if (!descriptor(&d, 1, 0, 0, 8)) return;
    if (speed == 1 && d.buf[7] != 8) {                  /* real packet size */
        in[1] = 2; in[2 * w + 1] = 3 << 1 | 4 << 3 | d.buf[7] << 16;
        if (command((uint64_t)in, 13 << 10 | d.slot << 24, 0) != 1) return;
    }
    if (!descriptor(&d, 1, 0, 0, 18)) return;
    out->vendor = d.buf[8] | d.buf[9] << 8;
    out->product = d.buf[10] | d.buf[11] << 8;
    out->class_code = d.buf[4];
    int name = d.buf[15], config = 0, bot = 0, ep[2] = {0}, bmps[2] = {0};
    if (!out->class_code && descriptor(&d, 2, 0, 0, 9)) {
        int total = d.buf[2] | d.buf[3] << 8; if (total > 512) total = 512;
        if (descriptor(&d, 2, 0, 0, total)) {
            config = d.buf[5];
            bot = usb_parse_config(d.buf, total, &out->class_code, ep, bmps);
        }
    }
    if (name && descriptor(&d, 3, name, 0x0409, 255))
        for (int i = 0; i < 31 && 2 + 2 * i < d.buf[0]; i++) {
            int c = d.buf[2 + 2 * i];
            out->name[i] = c >= 32 && c < 127 ? c : '?';
        }
    if (bot && ep[0] && ep[1]) { storage(&d, port, speed, config, ep, bmps, out); out->code = x.last; }
}
/* returns how many devices were found, or -1 if the controller failed */
int usb_scan(const PciDev *pd, UsbDev *list, int max) {
    if (pd->class_code == 0x0c0320) return ehci_scan(pd, list, max);
    if (pd->class_code != 0x0c0330) return 0;
    if (usb_start(pd) <= 0) return -1;
    volatile uint8_t *regs = (volatile uint8_t *)pd->base;
    Reg *r = (Reg *)regs;
    memset(&x, 0, sizeof x); nheld = 0;
    x.op = (Reg *)(regs + (r[0] & 0xff));
    x.ccs = 1;
    x.db = (Reg *)(regs + (r[5] & ~3u));
    x.ir = (Reg *)(regs + (r[6] & ~31u) + 0x20);
    x.csz = r[4] & 4 ? 64 : 32;
    int slots = r[1] & 0xff, ports = r[1] >> 24, pads = (r[2] >> 21 & 31) << 5 | r[2] >> 27, found = 0;
    x.dcbaa = page(); x.cmd = page(); x.ev = page();
    uint64_t *erst = page();
    if (!x.dcbaa || !x.cmd || !x.ev || !erst) goto done;
    if (pads) {
        uint64_t *arr = page(); if (!arr || pads > 512) goto done;
        for (int i = 0; i < pads; i++) if (!(arr[i] = (uint64_t)page())) goto done;
        x.dcbaa[0] = (uint64_t)arr;
    }
    erst[0] = (uint64_t)x.ev; erst[1] = 256;
    x.op[14] = slots;
    reg64(x.op + 12, x.dcbaa);
    reg64(x.op + 6, (void *)((uint64_t)x.cmd | 1));
    x.ir[2] = 1;
    reg64(x.ir + 6, x.ev);
    reg64(x.ir + 4, erst);
    x.op[0] |= 1;                                       /* run */
    wait_ms(200);
    for (int i = 0; i < ports && found < max; i++) {
        Reg *sc = x.op + 0x100 + 4 * i;
        if (!(*sc & 1)) continue;
        if (!(*sc & 2)) {                               /* USB 2 ports need a reset */
            *sc = (*sc & 0x0e00c3e0) | 1u << 4;
            for (int t = 0; t < 500 && !(*sc & 1u << 21); t++) wait_ms(1);
            wait_ms(20);
        }
        uint32_t v = *sc;
        *sc = (v & 0x0e00c3e0) | (v & 0x00fe0000);      /* acknowledge changes */
        UsbDev *u = &list[found++];
        memset(u, 0, sizeof *u);
        u->port = i + 1; u->speed = v >> 10 & 15;
        if (v & 2) identify(i + 1, u->speed, u);
    }
done:
    x.op[0] &= ~1u;
    for (int i = 0; i < 100 && !(x.op[1] & 1); i++) wait_ms(1);
    if (x.op[1] & 1) while (nheld) page_free(held[--nheld]);   /* only once halted */
    return found;
}
