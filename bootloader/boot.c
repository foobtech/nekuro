/* UEFI bootloader: grab the screen and firmware font, leave boot services. */
#include "../kernel/bootinfo.h"
typedef unsigned short c16;
typedef struct { uint32_t a; uint16_t b, c; uint8_t d[8]; } Guid;
typedef struct ConOut { void *reset; uint64_t (EFI *print)(struct ConOut *, const c16 *); } ConOut;
typedef struct {
    uint64_t hdr[3]; void *a[4];
    uint64_t (EFI *get_memory_map)(uint64_t *, void *, uint64_t *, uint64_t *, uint32_t *);
    void *b[21];
    uint64_t (EFI *exit_boot_services)(void *image, uint64_t key);
    void *c;
    uint64_t (EFI *stall)(uint64_t us);
    uint64_t (EFI *set_watchdog)(uint64_t, uint64_t, uint64_t, c16 *);
    void *d[7];
    uint64_t (EFI *locate_protocol)(Guid *, void *, void **);
} Boot;
typedef struct {
    uint64_t hdr[3]; c16 *vendor; uint32_t revision;
    void *h1, *in, *h2; ConOut *out; void *h3, *err;
    Runtime *rt; Boot *bs;
    uint64_t ntables; struct { Guid guid; void *table; } *tables;
} System;
typedef struct { uint32_t version, width, height, format, mask[4], pitch; } GopInfo;
typedef struct { uint32_t max, mode; GopInfo *info; uint64_t info_size, fb, fb_size; } GopMode;
typedef struct { void *query, *set, *blt; GopMode *mode; } Gop;
typedef struct { uint16_t width, height; uint32_t *pixels; } Image;
typedef struct Font {
    void *string_to_image, *id_to_image;
    uint64_t (EFI *get_glyph)(struct Font *, c16, void *, Image **, uint64_t *);
} Font;

static BootInfo info;
static uint8_t map[65536];
static Guid gop_guid = {0x9042a9de,0x23dc,0x4a38,{0x96,0xfb,0x7a,0xde,0xd0,0x80,0x51,0x6a}};
static Guid font_guid = {0xe9ca4775,0x8657,0x47fc,{0x97,0xe7,0x7e,0xd6,0x5a,0x08,0x43,0x24}};

static uint64_t fail(System *st, const c16 *msg) {
    st->out->print(st->out, msg);
    st->bs->stall(10000000);
    return 1;
}

EFI uint64_t efi_main(void *image, System *st) {
    Boot *bs = st->bs;
    bs->set_watchdog(0, 0, 0, 0);
    Gop *gop; Font *font;
    if (bs->locate_protocol(&gop_guid, 0, (void **)&gop) || gop->mode->info->format > 2)
        return fail(st, u"nekuro: no usable framebuffer\r\n");
    if (bs->locate_protocol(&font_guid, 0, (void **)&font))
        return fail(st, u"nekuro: firmware has no font protocol\r\n");
    info.fb = (volatile uint32_t *)gop->mode->fb;
    info.width = gop->mode->info->width;
    info.height = gop->mode->info->height;
    info.pitch = gop->mode->info->pitch;
    for (int ch = 33; ch < 127; ch++) {
        Image *img = 0; uint64_t base;
        font->get_glyph(font, ch, 0, &img, &base);
        if (!img || img->width > 16 || img->height > 32) return fail(st, u"nekuro: could not read the font\r\n");
        if (img->width > info.glyph_w) info.glyph_w = img->width;
        if (img->height > info.glyph_h) info.glyph_h = img->height;
        for (int y = 0; y < img->height; y++)
            for (int x = 0; x < img->width; x++)
                info.font[ch - 32][y][x] = (img->pixels[y * img->width + x] & 0xff) > 0x60;
    }
    uint64_t t0 = arch_ticks(); bs->stall(50000);
    info.tsc_per_ms = (arch_ticks() - t0) / 50;
    info.rt = st->rt;
    static const uint8_t acpi2[16] = { 0x71,0xe8,0x68,0x88,0xf1,0xe4,0xd3,0x11,0xbc,0x22,0x00,0x80,0xc7,0x3c,0x88,0x81 };
    for (uint64_t i = 0; i < st->ntables; i++) {
        const uint8_t *g = (const uint8_t *)&st->tables[i].guid; int same = 1;
        for (int j = 0; j < 16; j++) same &= g[j] == acpi2[j];
        if (same) info.rsdp = st->tables[i].table;
    }

    uint64_t size, key, dsize; uint32_t ver;
    for (int tries = 0;; tries++) {
        size = sizeof map;
        if (bs->get_memory_map(&size, map, &key, &dsize, &ver)) return fail(st, u"nekuro: memory map failed\r\n");
        if (!bs->exit_boot_services(image, key)) break;
        if (tries > 3) return 1;
    }
    for (uint64_t off = 0; off < size; off += dsize) {
        uint32_t type = *(uint32_t *)(map + off);
        uint64_t pages = *(uint64_t *)(map + off + 24);
        if (type >= 1 && type <= 7) info.ram_bytes += pages * 4096;   /* loader, boot and free memory */
    }
    info.map = map; info.map_size = size; info.desc_size = dsize;
    kernel_main(&info);
    return 0;
}
