/* Physical page allocator: one bit per 4 KiB page, 1 = taken.
 * Only memory the firmware calls "conventional" is handed out, so its page
 * tables, our image, the stack and runtime services are never touched. */
#include "sys.h"
#define PAGES (4u << 20)            /* tracks up to 16 GiB */
static uint8_t bits[PAGES / 8];
static uint64_t total, avail, hint;

static int taken(uint64_t p) { return bits[p / 8] >> (p % 8) & 1; }
void pmm_init(void) {
    memset(bits, 0xff, sizeof bits);
    for (uint64_t off = 0; off < B->map_size; off += B->desc_size) {
        const uint8_t *d = B->map + off;
        if (*(const uint32_t *)d != 7) continue;
        uint64_t first = *(const uint64_t *)(d + 8) / 4096, n = *(const uint64_t *)(d + 24);
        for (uint64_t p = first; p < first + n && p < PAGES; p++)
            if (p >= 256) { bits[p / 8] &= ~(1 << (p % 8)); total++; }   /* skip first MiB */
    }
    avail = total; hint = 256;
}
void *page_alloc(void) {
    for (uint64_t i = 0; i < PAGES; i++) {
        uint64_t p = (hint + i) % PAGES;
        if (!taken(p)) { bits[p / 8] |= 1 << (p % 8); avail--; hint = p + 1; return (void *)(p * 4096); }
    }
    return 0;
}
void page_free(void *a) {
    uint64_t p = (uint64_t)a / 4096;
    if (p < 256 || p >= PAGES || !taken(p)) return;
    bits[p / 8] &= ~(1 << (p % 8)); avail++;
}
uint64_t pages_total(void) { return total; }
uint64_t pages_free(void) { return avail; }
