/* Kernel console and built-in shell. The shell moves to user space once
 * there are processes and syscalls. */
#include "sys.h"
#define MAXC 256
#define MAXR 100
#define HIST 16
#define FG WHITE
#define BG 0x000a0a0cu

void *memset(void *d, int c, size_t n) { uint8_t *p = d; while (n--) *p++ = c; return d; }
void *memcpy(void *d, const void *s, size_t n) { uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }

BootInfo *B;
static char cells[MAXR][MAXC];
static int cols, rows, cx, cy;
static uint32_t color = WHITE, colors[MAXR][MAXC];

static void draw(int x, int y, char ch, int inverse) {
    uint32_t fg = colors[y][x] ? colors[y][x] : FG, on = inverse ? BG : fg, off = inverse ? fg : BG;
    int g = ch > 32 && ch < 127 ? ch - 32 : 0;
    for (uint32_t j = 0; j < B->glyph_h; j++)
        for (uint32_t i = 0; i < B->glyph_w; i++)
            B->fb[(y * B->glyph_h + j) * B->pitch + x * B->glyph_w + i] = B->font[g][j][i] ? on : off;
}
static void put_cell(int x, int y, char c, uint32_t col) { cells[y][x] = c; colors[y][x] = col; draw(x, y, c, 0); }
void con_clear(void) {
    for (uint64_t i = 0; i < (uint64_t)B->pitch * B->height; i++) B->fb[i] = BG;
    memset(cells, ' ', sizeof cells); memset(colors, 0, sizeof colors); cx = cy = 0;
}
static void scroll(void) {
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++) {
            char c = y + 1 < rows ? cells[y + 1][x] : ' ';
            uint32_t col = y + 1 < rows ? colors[y + 1][x] : 0;
            if (c != cells[y][x] || col != colors[y][x]) put_cell(x, y, c, col);   /* only redraw what changed */
        }
    cy = rows - 1;
}
void con_putc(char c) {
    if (c == '\t') { do con_putc(' '); while (cx % 8); return; }
    if (c == '\n') { cx = 0; cy++; }
    else { put_cell(cx, cy, c, color); if (++cx == cols) { cx = 0; cy++; } }
    if (cy >= rows) scroll();
}
void con_print(const char *s) { while (*s) con_putc(*s++); }
void con_color(uint32_t c) { color = c; }
static void num(uint64_t v, int base, int width) {
    char b[24]; int n = 0;
    do { b[n++] = "0123456789abcdef"[v % base]; v /= base; } while (v);
    while (n < width) b[n++] = '0';
    while (n) con_putc(b[--n]);
}

static const char logo[] =
    "               __\n"
    "   ____  ___  / /____  ___________\n"
    "  / __ \\/ _ \\/ //_/ / / / ___/ __ \\\n"
    " / / / /  __/ ,< / /_/ / /  / /_/ /\n"
    "/_/ /_/\\___/_/|_|\\__,_/_/   \\____/\n"
;
void panic(const char *what, uint64_t rip, uint64_t code) {
    __asm__ volatile("cli");
    color = WHITE; con_clear();
    con_print("\n");     /* one shade per line, dark at the top to light at the bottom */
    static const uint8_t shade[] = { 0x50, 0x60, 0x70, 0x80, 0x90 };
    int line = 0; color = GREY(shade[0]);
    for (const char *s = logo; *s; s++) {
        con_putc(*s);
        if (*s == '\n' && line < 4) { line++; color = GREY(shade[line]); }
    }
    color = GREY(0xa0); con_print("\n  -.-  kernel panic: "); con_print(what);
    color = GREY(0xb0); con_print("\n       This one can wait a moment.\n\n");
    color = GREY(0xc0); con_print("  rip  0x"); num(rip, 16, 16);
    color = GREY(0xd0); con_print("\n  code 0x"); num(code, 16, 16);
    color = GREY(0xe0); con_print("\n\n  Hold the power button to turn off.\n");
    arch_halt();
}

int saver_on = 1, saver_secs = 180;

/* rows of the logo sliding in alternate directions until a key is pressed */
void screensaver(void) {
    static char art[5][48], prev[MAXR][MAXC];
    int n = 0, col = 0, width = 0;
    memset(art, ' ', sizeof art);
    for (const char *s = logo; *s && n < 5; s++) {
        if (*s == '\n') { n++; col = 0; }
        else if (col < 47) { art[n][col++] = *s; if (col > width) width = col; }
    }
    int period = width + 6;
    static const uint8_t shade[] = { 0x50, 0x60, 0x70, 0x80, 0x90 };
    con_clear();
    memset(prev, ' ', sizeof prev);
    for (int step = 0;; step++) {
        for (int y = 0; y < rows; y++) {
            int band = y / 6, line = y % 6;
            if (line == 5) continue;                    /* gap between rows */
            int shift = (band & 1 ? -step : step) % period;
            for (int x = 0; x < cols; x++) {
                int at = ((x - shift + band * 17) % period + period) % period;
                char c = at < width ? art[line][at] : ' ';
                if (c != prev[y][x]) { prev[y][x] = c; colors[y][x] = GREY(shade[line]); draw(x, y, c, 0); }
            }
        }
        uint64_t t = arch_ticks();
        while (arch_ticks() - t < 90 * B->tsc_per_ms) {
            if (arch_getchar() >= 0) { con_clear(); saver_unlock(); return; }
            __asm__ volatile("pause");
        }
    }
}
static void idle_screensaver(void) {
    static char keep[MAXR][MAXC];
    static uint32_t keepc[MAXR][MAXC];
    int x = cx, y = cy;
    memcpy(keep, cells, sizeof cells); memcpy(keepc, colors, sizeof colors);
    screensaver();
    memcpy(cells, keep, sizeof cells); memcpy(colors, keepc, sizeof colors);
    cx = x; cy = y;
    for (int j = 0; j < rows; j++) for (int i = 0; i < cols; i++) draw(i, j, cells[j][i], 0);
}

/* ---- line editor ---- */
static char hist[HIST][LINE];
static int nhist;

void con_fresh_line(void) { if (cx) con_putc('\n'); }
int con_cols(void) { return cols; }
int con_rows(void) { return rows; }
void con_at(int x, int y, char c, int inverse) {
    cells[y][x] = inverse ? 0 : c; colors[y][x] = 0; draw(x, y, c, inverse);
}

void read_line(char *buf) {
    int len = 0, pos = 0, shown = 0, h = nhist, blink = 1;
    buf[0] = 0;
    int px = cx, py = cy;
    uint64_t last = arch_ticks();
    for (;;) {
        /* redraw the line and cursor; scroll first if it runs off the bottom */
        int end = px + (len > shown ? len : shown);
        while (py + end / cols >= rows) { scroll(); py--; }
        int max = len > shown ? len : shown;
        for (int i = 0; i <= max; i++) {
            int at = px + i; char c = i < len ? buf[i] : ' ';
            cells[py + at / cols][at % cols] = c; colors[py + at / cols][at % cols] = 0;
            draw(at % cols, py + at / cols, c, i == pos && blink);
        }
        shown = len;
        int k;
        uint64_t idle = arch_ticks();
        while ((k = arch_getchar()) < 0) {
            if (saver_on && arch_ticks() - idle > saver_secs * 1000ull * B->tsc_per_ms) { idle_screensaver(); idle = arch_ticks(); }
            if (arch_ticks() - last > 500 * B->tsc_per_ms) {
                last = arch_ticks(); blink = !blink;
                int at = px + pos;
                draw(at % cols, py + at / cols, pos < len ? buf[pos] : ' ', blink);
            }
            __asm__ volatile("pause");
        }
        blink = 1; last = arch_ticks();
        if (k == '\n' || k == 3) {
            int at = px + pos; draw(at % cols, py + at / cols, pos < len ? buf[pos] : ' ', 0);
            cx = 0; cy = py + (px + len) / cols; con_putc('\n');
            if (k == 3) buf[0] = 0;
            break;
        }
        int recall = 0;
        if (k == 12) { con_clear(); print_prompt(); px = cx; py = cy; shown = 0; }
        else if (k == '\t') {
            char add[64]; int at = px + pos;
            draw(at % cols, py + at / cols, pos < len ? buf[pos] : ' ', 0);
            cx = 0; cy = py + (px + len) / cols; con_putc('\n');
            int listed = complete(buf, pos, add);
            if (listed) { print_prompt(); px = cx; py = cy; shown = 0; }
            else { cx = px % cols; cy--; if (cy < 0) cy = 0; }
            for (char *s = add; *s && len < LINE - 1; s++) {
                for (int i = len; i >= pos; i--) buf[i + 1] = buf[i];
                buf[pos++] = *s; len++;
            }
        }
        else if (k == K_LEFT) { if (pos) pos--; }
        else if (k == K_RIGHT) { if (pos < len) pos++; }
        else if (k == K_HOME) pos = 0;
        else if (k == K_END) pos = len;
        else if (k == K_UP) { if (h > 0 && h > nhist - HIST) { h--; recall = 1; } }
        else if (k == K_DOWN) { if (h < nhist) { h++; recall = 1; } }
        else if ((k == '\b' && pos) || (k == K_DEL && pos < len)) {
            if (k == '\b') pos--;
            for (int i = pos; i < len; i++) buf[i] = buf[i + 1];
            len--;
        } else if (k >= 32 && k < 127 && len < LINE - 1) {
            for (int i = len; i >= pos; i--) buf[i + 1] = buf[i];
            buf[pos++] = k; len++;
        }
        if (recall) {
            len = 0;
            if (h < nhist) while ((buf[len] = hist[h % HIST][len])) len++;
            buf[len] = 0; pos = len;
        }
    }
    if (buf[0]) { memcpy(hist[nhist % HIST], buf, LINE); nhist++; }
}

void read_name(char *buf, int max) {        /* like read_secret, but visible */
    int n = 0, k;
    for (;;) {
        draw(cx, cy, ' ', 1);
        while ((k = arch_getchar()) < 0) __asm__ volatile("pause");
        draw(cx, cy, ' ', 0);
        if (k == '\n' || k == 3) break;
        if (k == '\b' && n) { n--; if (cx) put_cell(--cx, cy, ' ', color); }
        else if (k > 32 && k < 127 && n < max - 1) { buf[n++] = k; con_putc(k); }
    }
    buf[k == 3 ? 0 : n] = 0; con_putc('\n');
}
void read_secret(char *buf, int max) {
    int n = 0, k;
    while ((k = arch_getchar()) != '\n' && k != 3) {
        if (k == '\b') { if (n) n--; }
        else if (k >= 32 && k < 127 && n < max - 1) buf[n++] = k;
    }
    buf[k == 3 ? 0 : n] = 0; con_putc('\n');
}
void history_print(void (*emit)(int, const char *)) {
    for (int i = nhist > HIST ? nhist - HIST : 0; i < nhist; i++) emit(i + 1, hist[i % HIST]);
}
void history_clear(void) { nhist = 0; }

void kernel_main(BootInfo *bi) {
    B = bi;
    arch_init();
    pmm_init();
    cols = B->width / B->glyph_w; if (cols > MAXC) cols = MAXC;
    rows = B->height / B->glyph_h; if (rows > MAXR) rows = MAXR;
    proc_init();
    arch_timer_start();
    con_clear();
    shell_run();
}
