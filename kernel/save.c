/* Saving to the nekuro data partition on a USB drive. Two slots are used in
 * turn and the header is written last, so an interrupted save leaves the
 * previous one intact. Nothing outside that partition is ever written. */
#include "sys.h"
#define SLOT 16384u                     /* sectors per slot (8 MiB) */
#define CHUNK 64u                       /* sectors per transfer */
#define MAXBLOB (SLOT * 512u - 512u)
typedef struct { char magic[8]; uint64_t seq, len; uint8_t hash[32]; } Head;
static uint8_t blob[MAXBLOB], raw[65536];
static uint8_t *xbuf;                   /* 32 KiB aligned, for DMA */
static uint64_t known_seq;              /* newest save this session has seen */
static int writing, forced, result;

static int rw(void *disk, int write, uint32_t lba, int n) { return usb_disk_rw(disk, write, lba, xbuf, n); }
static int move(void *disk, int write, uint32_t lba, uint8_t *data, uint32_t len) {
    for (uint32_t done = 0; done < len; done += CHUNK * 512, lba += CHUNK) {
        uint32_t c = len - done < CHUNK * 512 ? len - done : CHUNK * 512;
        if (write) { memset(xbuf, 0, CHUNK * 512); memcpy(xbuf, data + done, c); }
        if (!rw(disk, write, lba, (c + 511) / 512)) return 0;
        if (!write) memcpy(data + done, xbuf, c);
    }
    return 1;
}
static void hook(void *disk, uint32_t first, uint64_t sectors) {
    if (sectors < 2 * SLOT || result != SAVE_NODRIVE) return;
    Head h[2]; int valid[2]; uint64_t newest = 0;
    for (int i = 0; i < 2; i++) {
        if (!rw(disk, 0, first + i * SLOT, 1)) { result = SAVE_IO; return; }
        memcpy(&h[i], xbuf, sizeof(Head));
        const char *m = "NEKSAVE1"; valid[i] = h[i].len > 0 && h[i].len <= MAXBLOB;
        for (int j = 0; j < 8; j++) valid[i] &= h[i].magic[j] == m[j];
        if (valid[i] && h[i].seq > newest) newest = h[i].seq;
    }
    if (!writing) {
        int first_try = valid[1] && (!valid[0] || h[1].seq > h[0].seq);
        for (int t = 0; t < 2; t++) {
            int i = t ? !first_try : first_try; uint8_t sum[32]; int ok = 1;
            if (!valid[i]) continue;
            if (!move(disk, 0, first + i * SLOT + 1, blob, h[i].len)) { result = SAVE_IO; return; }
            sha256(blob, h[i].len, sum);
            for (int j = 0; j < 32; j++) ok &= sum[j] == h[i].hash[j];
            if (ok && state_unpack(blob, h[i].len)) { known_seq = newest; result = SAVE_OK; return; }
        }
        result = valid[0] || valid[1] ? SAVE_BAD : SAVE_BLANK;
        return;
    }
    if (newest != known_seq && !forced) { result = SAVE_OTHER; return; }
    int slot = valid[0] && (!valid[1] || h[0].seq > h[1].seq) ? 1 : 0;   /* keep the newest */
    Head n = { "NEKSAVE1", newest + 1, 0, {0} };
    n.len = state_pack(blob, MAXBLOB);
    result = SAVE_IO;
    if (!n.len || !move(disk, 1, first + slot * SLOT + 1, blob, n.len)) return;
    usb_disk_flush(disk);
    sha256(blob, n.len, n.hash);
    memset(xbuf, 0, 512); memcpy(xbuf, &n, sizeof n);
    if (!rw(disk, 1, first + slot * SLOT, 1)) return;
    usb_disk_flush(disk);
    known_seq = n.seq; result = SAVE_OK;
}
static void each(const PciDev *d) {
    static UsbDev list[16];
    if (result == SAVE_NODRIVE) usb_scan(d, list, 16);
}
static int run(int w, int f) {
    xbuf = (uint8_t *)(((uint64_t)raw + 32767) & ~32767ull);
    writing = w; forced = f; result = SAVE_NODRIVE;
    usb_disk_hook(hook); pci_scan(each); usb_disk_hook(0);
    return result;
}
int save_load(void) {
    int r = run(0, 0);
    if (r == SAVE_BAD || r == SAVE_IO) known_seq = ~0ull;   /* do not overwrite blindly */
    return r;
}
int save_store(int force) { return run(1, force); }
