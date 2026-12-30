#pragma once
#include <stdint.h>
#include <stddef.h>
#define EFI __attribute__((ms_abi))
typedef struct {
    uint16_t year; uint8_t month, day, hour, min, sec, pad1;
    uint32_t nano; int16_t tz; uint8_t dst, pad2;
} EfiTime;
typedef struct {
    uint64_t hdr[3];
    uint64_t (EFI *get_time)(EfiTime *, void *);
    void *fn[9];
    void (EFI *reset_system)(int type, uint64_t status, uint64_t size, void *data);
} Runtime;
typedef struct {
    volatile uint32_t *fb;
    uint32_t width, height, pitch;
    uint32_t glyph_w, glyph_h;
    uint8_t font[95][32][16];   /* printable ASCII, 0/1 per pixel */
    uint64_t ram_bytes, tsc_per_ms;
    Runtime *rt;
    const uint8_t *map;
    uint64_t map_size, desc_size;
    const uint8_t *rsdp;            /* ACPI root pointer */
} BootInfo;
void kernel_main(BootInfo *bi);
void arch_init(void);
int arch_getchar(void);             /* -1 if no key waiting */
uint64_t arch_ticks(void);
void arch_cpu_name(char out[49]);
void arch_crash(void);
void arch_halt(void);
void panic(const char *what, uint64_t rip, uint64_t code);
enum { K_UP = 256, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_DEL };
