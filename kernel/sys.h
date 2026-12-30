#pragma once
#include "bootinfo.h"
/* console (kernel.c) */
extern BootInfo *B;
void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
void con_putc(char c);
void con_print(const char *s);
void con_color(uint32_t rgb);
void con_clear(void);
void read_line(char *buf);          /* prompt must already be printed */
void history_print(void (*emit)(int n, const char *line));
void history_clear(void);
#define LINE 200
#define WHITE 0x00d0d0d0u
#define GREY(v) ((uint32_t)(v) << 16 | (v) << 8 | ((v) + 6))
#define ACCENT 0x00808088u          /* dark grey: user@host */
#define ACCENT2 0x00a0a0a8u         /* lighter grey: directories */

/* kurofs (fs.c): functions return an inode number or -1 */
#define NINO 512
#define NBLK 4096
#define BSZ 1024
#define FMAX (256 * 1024)
typedef struct {
    uint8_t type;                   /* 0 free, 1 file, 2 directory */
    char name[47];
    uint16_t parent, first;
    uint32_t size, mtime;           /* mtime: MMDDhhmm */
    char note[64];                  /* plain-text description of the file */
    uint16_t uid, mode;             /* owner and rwx bits; 01000 = sticky */
} Inode;
extern Inode *ino;
void fs_format(void);
int fs_child(int dir, const char *name);
int fs_lookup(int cwd, const char *path);
int fs_create(int cwd, const char *path, int type);
int fs_read(int n, char *out, int max);
int fs_write(int n, const char *data, int len);
void fs_remove(int n);              /* removes a whole tree */
int fs_empty(int dir);
int fs_move(int n, int dir, const char *name);
void fs_path(int n, char *out);
int fs_used_blocks(void);
uint32_t fs_now(void);

void pmm_init(void);
void *page_alloc(void);
void page_free(void *page);
uint64_t pages_total(void), pages_free(void);

#define NPROC 8
typedef struct { int pid, state, uid; char name[16]; uint64_t sp, ticks, ms; volatile uint64_t work; } Proc;
extern Proc procs[NPROC];
void proc_init(void);
int proc_start(const char *name, uint64_t ms, int uid);
uint64_t arch_new_stack(void *top, void (*fn)(Proc *), Proc *arg);
void arch_timer_start(void);
int arch_time(EfiTime *t);
void arch_reset(int type);
void acpi_poweroff(void), acpi_reset(void);
void read_secret(char *buf, int max);
void read_name(char *buf, int max);
void saver_unlock(void);             /* called when the screensaver ends */
extern int fs_uid;                  /* 0 is root */
int fs_can(int n, int want);        /* want: 4 read, 2 write, 1 enter */

void sha256(const uint8_t *d, size_t n, uint8_t out[32]);
void password_hash(const char *pw, const uint8_t salt[16], uint8_t out[32]);
int con_cols(void), con_rows(void);
void con_at(int x, int y, char c, int inverse);
char *edit_buffer(void);
int edit_run(const char *name, int len, int (*save)(int len));
void print_prompt(void);
/* adds text at the cursor; returns 1 if it printed a list of choices */
int complete(const char *line, int pos, char *add);

void con_fresh_line(void);
typedef struct { int bus, dev, fn, vendor, device, class_code; uint64_t base; int mem_on; } PciDev;
void pci_scan(void (*found)(const PciDev *));
int usb_start(const PciDev *d);
typedef struct {
    int port, speed, vendor, product, class_code; char name[32];
    uint64_t bytes, part_bytes[4]; int nparts, step, code, ehci;   /* storage only; step/code say where reading failed */
} UsbDev;
void usb_takeover_ehci(const PciDev *d, int cap_offset);
int usb_scan(const PciDev *d, UsbDev *list, int max);

void screensaver(void);
extern int saver_on, saver_secs;     /* automatic start and its delay */
typedef void (*DiskHook)(void *disk, uint32_t first_lba, uint64_t sectors);
void usb_disk_hook(DiskHook fn);
int usb_disk_rw(void *disk, int write, uint32_t lba, void *buf, int sectors);
void usb_disk_flush(void *disk);
enum { SAVE_OK, SAVE_NODRIVE, SAVE_BLANK, SAVE_BAD, SAVE_IO, SAVE_OTHER };
int save_load(void);
int save_store(int force);
void *fs_image(uint32_t *len);
uint32_t state_pack(uint8_t *out, uint32_t max);
int state_unpack(const uint8_t *in, uint32_t len);
uint32_t pci_read(const PciDev *d, int off);
void pci_write(const PciDev *d, int off, uint32_t v);
typedef struct { uint8_t mac[6]; uint32_t ip, mask, gateway, dns; } NetInfo;
extern NetInfo net;
enum { NET_OK, NET_NOCARD, NET_NOLINK, NET_NODHCP };
int net_start(void), net_configure(void);
void net_forget(void);
uint32_t net_lookup(const char *name);
int net_ping(uint32_t ip, int seq, int *ttl);
void shell_run(void);
