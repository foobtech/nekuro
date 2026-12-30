/* Realtek RTL8111/8168 Ethernet (and the 8139C+ that QEMU emulates), polled,
 * plus just enough networking: DHCP, ARP, IPv4, DNS and ICMP echo. */
#include "sys.h"
typedef struct { volatile uint32_t opts, vlan; volatile uint64_t addr; } Desc;
#define NRX 32
static Desc rx[NRX] __attribute__((aligned(256))), tx[4] __attribute__((aligned(256)));
static uint8_t rxb[NRX][2048] __attribute__((aligned(8))), txb[2048] __attribute__((aligned(8)));
static uint16_t io; static int old, rxi, txi, up;
NetInfo net;

static void outb(int r, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"((uint16_t)(io + r))); }
static void outw(int r, uint16_t v) { __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"((uint16_t)(io + r))); }
static void outl(int r, uint32_t v) { __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"((uint16_t)(io + r))); }
static uint8_t inb(int r) { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"((uint16_t)(io + r))); return v; }
static uint32_t inl(int r) { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"((uint16_t)(io + r))); return v; }
static uint64_t ms(void) { return arch_ticks() / B->tsc_per_ms; }

static void find(const PciDev *d) {
    if (io || d->vendor != 0x10ec || (d->device != 0x8168 && d->device != 0x8139)) return;
    uint32_t bar = pci_read(d, 0x10);
    if (!(bar & 1)) return;
    io = bar & ~3u; old = d->device == 0x8139;
    pci_write(d, 4, (pci_read(d, 4) & 0xffff) | 5);       /* I/O space + DMA */
}
static int link_up(void) { return old ? !(inb(0x58) & 4) : inb(0x6c) & 2; }
int net_start(void) {
    if (!up) {
        if (!io) pci_scan(find);
        if (!io) return NET_NOCARD;
        outb(0x37, 0x10);                                   /* reset */
        for (uint64_t t = ms(); inb(0x37) & 0x10;) if (ms() - t > 500) return NET_NOCARD;
        for (int i = 0; i < 6; i++) net.mac[i] = inb(i);
        outw(0x3c, 0);                                      /* polled: no interrupts */
        for (int i = 0; i < NRX; i++) { rx[i].addr = (uint64_t)rxb[i]; rx[i].vlan = 0; rx[i].opts = 1u << 31 | (i == NRX - 1) << 30 | 2048; }
        memset(tx, 0, sizeof tx); rxi = txi = 0;
        outb(0x50, 0xc0);                                   /* unlock configuration */
        if (old) outw(0xe0, 3);                             /* C+ mode */
        else { outl(0xf0, inl(0xf0) & ~(1u << 19)); outw(0xda, 2048); outb(0xec, 0x3b); }   /* open the RX gate */
        outl(0x20, (uint64_t)tx); outl(0x24, (uint64_t)tx >> 32);
        outl(0xe4, (uint64_t)rx); outl(0xe8, (uint64_t)rx >> 32);
        outb(0x37, 0x0c);                                   /* receiver + transmitter */
        outl(0x40, 0x03000700);
        outl(0x44, 0x0000e70e);                             /* ours, broadcast, multicast */
        outl(0x08, 0xffffffff); outl(0x0c, 0xffffffff);
        outb(0x50, 0);
        up = 1;
    }
    for (uint64_t t = ms(); !link_up();) if (ms() - t > 6000) return NET_NOLINK;
    return NET_OK;
}
static void send(int len) {
    if (len < 60) { memset(txb + len, 0, 60 - len); len = 60; }
    Desc *d = &tx[txi];
    d->addr = (uint64_t)txb; d->vlan = 0;
    __asm__ volatile("" ::: "memory");
    d->opts = 1u << 31 | (txi == 3) << 30 | 3u << 28 | len;
    txi = (txi + 1) & 3;
    outb(old ? 0xd9 : 0x38, 0x40);
    for (uint64_t t = ms(); d->opts & 1u << 31;) if (ms() - t > 200) break;
}
/* ---- packets ---- */
static void w16(uint8_t *p, uint32_t v) { p[0] = v >> 8; p[1] = v; }
static void w32(uint8_t *p, uint32_t v) { w16(p, v >> 16); w16(p + 2, v); }
static uint32_t r16(const uint8_t *p) { return p[0] << 8 | p[1]; }
static uint32_t r32(const uint8_t *p) { return r16(p) << 16 | r16(p + 2); }
static uint16_t sum(const uint8_t *p, int n) {
    uint32_t s = 0;
    for (; n > 1; n -= 2, p += 2) s += r16(p);
    if (n) s += p[0] << 8;
    while (s >> 16) s = (s & 0xffff) + (s >> 16);
    return ~s;
}
static void ether(const uint8_t *to, int type) { memcpy(txb, to, 6); memcpy(txb + 6, net.mac, 6); w16(txb + 12, type); }
static const uint8_t everyone[6] = { 255, 255, 255, 255, 255, 255 };
static void arp(int op, const uint8_t *to, uint32_t ip) {
    ether(to, 0x806);
    uint8_t *a = txb + 14;
    w16(a, 1); w16(a + 2, 0x800); a[4] = 6; a[5] = 4; w16(a + 6, op);
    memcpy(a + 8, net.mac, 6); w32(a + 14, net.ip);
    if (op == 2) memcpy(a + 18, to, 6); else memset(a + 18, 0, 6);
    w32(a + 24, ip);
    send(42);
}
/* IPv4 header in front of len bytes already placed at txb + 34 */
static void ip_send(const uint8_t *mac, uint32_t dst, int proto, int len) {
    ether(mac, 0x800);
    uint8_t *h = txb + 14;
    memset(h, 0, 20);
    h[0] = 0x45; w16(h + 2, 20 + len); h[8] = 64; h[9] = proto;
    w32(h + 12, net.ip); w32(h + 16, dst);
    w16(h + 10, sum(h, 20));
    send(34 + len);
}
/* one received frame into out; 0 if nothing is waiting */
static int poll(uint8_t *out) {
    Desc *d = &rx[rxi];
    uint32_t o = d->opts;
    if (o & 1u << 31) return 0;
    int len = (o & 0x3fff) - 4;
    if (len > 14 && len <= 1600 && (o & 3u << 28) == 3u << 28) memcpy(out, rxb[rxi], len); else len = 0;
    d->opts = 1u << 31 | (rxi == NRX - 1) << 30 | 2048;
    rxi = (rxi + 1) % NRX;
    if (len && r16(out + 12) == 0x806 && net.ip && r16(out + 20) == 1 && r32(out + 38) == net.ip)
        arp(2, out + 22, r32(out + 28));                    /* "who has our address?" */
    return len;
}
static uint8_t in[2048];
static int stopped(void) { return arch_getchar() == 3; }     /* Ctrl+C */
static int resolve(uint32_t ip, uint8_t *mac) {
    for (int tries = 0; tries < 3; tries++) {
        arp(1, everyone, ip);
        for (uint64_t t = ms(); ms() - t < 800;) {
            if (poll(in) >= 42 && r16(in + 12) == 0x806 && r16(in + 20) == 2 && r32(in + 28) == ip) { memcpy(mac, in + 22, 6); return 1; }
            if (stopped()) return 0;
        }
    }
    return 0;
}
static int next_hop(uint32_t dst, uint8_t *mac) { return resolve((dst ^ net.ip) & net.mask ? net.gateway : dst, mac); }
static int udp_in(int port) {                               /* payload offset, or 0 */
    int n = poll(in);
    if (n < 42 || r16(in + 12) != 0x800 || in[23] != 17) return 0;
    int u = 14 + (in[14] & 15) * 4;
    return u + 8 < n && r16(in + u + 2) == port ? u + 8 : 0;
}
static void udp_out(int from, int to, int len) {            /* payload already at txb + 42 */
    w16(txb + 34, from); w16(txb + 36, to); w16(txb + 38, 8 + len); w16(txb + 40, 0);
}
/* ---- DHCP ---- */
static uint32_t xid, offered, server;
static void dhcp_send(int type) {
    uint8_t *p = txb + 42;
    memset(p, 0, 300);
    p[0] = 1; p[1] = 1; p[2] = 6; w32(p + 4, xid); w16(p + 10, 0x8000);   /* answer by broadcast */
    memcpy(p + 28, net.mac, 6); w32(p + 236, 0x63825363);
    uint8_t *o = p + 240;
    *o++ = 53; *o++ = 1; *o++ = type;
    if (type == 3) { *o++ = 50; *o++ = 4; w32(o, offered); o += 4; *o++ = 54; *o++ = 4; w32(o, server); o += 4; }
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6;       /* mask, router, DNS */
    *o++ = 255;
    udp_out(68, 67, 300);
    ip_send(everyone, 0xffffffff, 17, 308);
}
static int dhcp_wait(int want) {
    for (uint64_t t = ms(); ms() - t < 3000;) {
        if (stopped()) return 0;
        int at = udp_in(68);
        if (!at || r32(in + at + 4) != xid) continue;
        int type = 0; uint32_t mask = 0, gw = 0, dns = 0, id = 0;
        for (int i = at + 240; i + 2 < (int)sizeof in && in[i] != 255;) {
            int code = in[i], len = in[i + 1];
            if (!code) { i++; continue; }
            if (i + 2 + len > (int)sizeof in) break;
            if (code == 53) type = in[i + 2];
            if (len >= 4 && code == 1) mask = r32(in + i + 2);
            if (len >= 4 && code == 3) gw = r32(in + i + 2);
            if (len >= 4 && code == 6) dns = r32(in + i + 2);
            if (len >= 4 && code == 54) id = r32(in + i + 2);
            i += 2 + len;
        }
        if (type != want) continue;
        offered = r32(in + at + 16); server = id;
        if (want == 5) { net.ip = offered; net.mask = mask; net.gateway = gw; net.dns = dns; }
        return 1;
    }
    return 0;
}
int net_configure(void) {
    int r = net_start();
    if (r != NET_OK || net.ip) return r;
    xid = (uint32_t)arch_ticks();
    for (int tries = 0; tries < 3; tries++) {
        dhcp_send(1);
        if (dhcp_wait(2)) { dhcp_send(3); if (dhcp_wait(5)) return NET_OK; }
    }
    return NET_NODHCP;
}
void net_forget(void) { net.ip = 0; }
/* ---- DNS: first IPv4 address for a name ---- */
uint32_t net_lookup(const char *name) {
    uint8_t mac[6];
    if (!net.dns || !next_hop(net.dns, mac)) return 0;
    for (int tries = 0; tries < 3; tries++) {
        uint8_t *p = txb + 42; int n = 12;
        memset(p, 0, 300); w16(p, 0x4e4b); w16(p + 2, 0x100); w16(p + 4, 1);
        for (const char *s = name; *s && n < 260;) {
            int l = 0; while (s[l] && s[l] != '.') l++;
            if (l > 63 || n + l > 260) return 0;
            p[n++] = l; memcpy(p + n, s, l); n += l; s += l; if (*s) s++;
        }
        n++; w16(p + n, 1); w16(p + n + 2, 1); n += 4;
        udp_out(40000, 53, n);
        ip_send(mac, net.dns, 17, 8 + n);
        for (uint64_t t = ms(); ms() - t < 2000;) {
            if (stopped()) return 0;
            int at = udp_in(40000);
            if (!at || r16(in + at) != 0x4e4b) continue;
            int i = at + n, count = r16(in + at + 6);       /* answers follow the question */
            while (count-- > 0 && i + 12 < 1600) {
                while (i < 1600 && in[i] && in[i] < 192) i += in[i] + 1;
                i += in[i] >= 192 ? 2 : 1;
                if (i + 10 > 1600) break;
                int type = r16(in + i), len = r16(in + i + 8);
                if (type == 1 && len == 4) return r32(in + i + 10);
                i += 10 + len;
            }
            return 0;
        }
    }
    return 0;
}
/* ---- ping: microseconds for one echo, or -1 ---- */
int net_ping(uint32_t dst, int seq, int *ttl) {
    uint8_t mac[6];
    if (!next_hop(dst, mac)) return -1;
    uint8_t *p = txb + 34;
    p[0] = 8; p[1] = 0; w16(p + 2, 0); w16(p + 4, 0x4e4b); w16(p + 6, seq);
    for (int i = 0; i < 56; i++) p[8 + i] = i;
    w16(p + 2, sum(p, 64));
    uint64_t t = arch_ticks();
    ip_send(mac, dst, 1, 64);
    while (arch_ticks() - t < 2000 * B->tsc_per_ms) {
        int n = poll(in);
        if (n < 42 || r16(in + 12) != 0x800 || in[23] != 1 || r32(in + 26) != dst) continue;
        int u = 14 + (in[14] & 15) * 4;
        if (u + 8 <= n && in[u] == 0 && r16(in + u + 4) == 0x4e4b && r16(in + u + 6) == (uint32_t)seq) {
            *ttl = in[22];
            return (arch_ticks() - t) * 1000 / B->tsc_per_ms;
        }
    }
    return -1;
}
