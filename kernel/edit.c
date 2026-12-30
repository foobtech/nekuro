/* A small full-screen text editor. */
#include "sys.h"
#define EMAX 65536
static char text[EMAX];

/* what is on screen, so only changed cells are redrawn (drawing is slow) */
static uint16_t shown[100][256];
static void put(int x, int y, char c, int inv) {
    uint16_t v = (uint8_t)c | inv << 8;
    if (shown[y][x] != v) { shown[y][x] = v; con_at(x, y, c, inv); }
}
static void bar(int y, const char *s) {
    int x = 0, w = con_cols();
    for (; *s && x < w; s++) put(x++, y, *s, 1);
    while (x < w) put(x++, y, ' ', 1);
}
/* returns the new length, or -1 if nothing should be saved */
char *edit_buffer(void) { return text; }
int edit_run(const char *name, int len, int (*save)(int len)) {
    int pos = 0, top = 0, dirty = 0, asked = 0;
    const char *msg = "";
    con_clear();
    memset(shown, 0, sizeof shown);
    for (;;) {
        int w = con_cols(), h = con_rows() - 2;
        int line = 0, col = 0;
        for (int i = 0; i < pos; i++) if (text[i] == '\n') line++, col = 0; else col++;
        if (line < top) top = line;
        if (line >= top + h) top = line - h + 1;
        int left = col >= w ? col - w + 1 : 0;          /* sideways scroll */
        int i = 0;
        for (int l = 0; l < top; i++) if (text[i] == '\n') l++;
        int cur_x = col - left, cur_y = line - top + 1;
        for (int y = 0; y < h; y++) {
            int c = 0, x = 0;
            while (i < len && text[i] != '\n') { if (c >= left && x < w) { if (x != cur_x || y + 1 != cur_y) put(x, y + 1, text[i], 0); x++; } c++; i++; }
            while (x < w) { if (x != cur_x || y + 1 != cur_y) put(x, y + 1, ' ', 0); x++; }
            if (i < len) i++;
        }
        bar(0, name);
        bar(h + 1, *msg ? msg : dirty ? "modified   ^S save  ^X exit" : "^S save  ^X exit");
        put(cur_x, cur_y, pos < len && text[pos] != '\n' ? text[pos] : ' ', 1);
        int k;
        while ((k = arch_getchar()) < 0) __asm__ volatile("pause");
        msg = "";
        if (k == 24) {
            if (!dirty || asked) break;
            asked = 1; msg = "unsaved changes: ^S to save, ^X again to discard"; continue;
        }
        asked = 0;
        if (k == 19 || k == 15) {          /* text files end with a newline */
            if (len && text[len - 1] != '\n') text[len++] = '\n';
            if (save(len)) msg = "could not save (permission or space)"; else dirty = 0, msg = "saved";
        }
        else if (k == K_LEFT) { if (pos) pos--; }
        else if (k == K_RIGHT) { if (pos < len) pos++; }
        else if (k == K_HOME) { while (pos && text[pos - 1] != '\n') pos--; }
        else if (k == K_END) { while (pos < len && text[pos] != '\n') pos++; }
        else if (k == K_UP || k == K_DOWN) {
            int s = pos; while (s && text[s - 1] != '\n') s--;
            int to;
            if (k == K_UP) { if (!s) continue; to = s - 1; while (to && text[to - 1] != '\n') to--; }
            else { to = pos; while (to < len && text[to] != '\n') to++; if (to == len) continue; to++; }
            for (int c = 0; c < col && to < len && text[to] != '\n'; c++) to++;
            pos = to;
        } else if ((k == '\b' && pos) || (k == K_DEL && pos < len)) {
            if (k == '\b') pos--;
            for (int j = pos; j < len - 1; j++) text[j] = text[j + 1];
            len--; dirty = 1;
        } else if ((k == '\n' || k == '\t' || (k >= 32 && k < 127)) && len < EMAX - 4) {
            int n = k == '\t' ? 4 : 1;
            for (int j = len - 1; j >= pos; j--) text[j + n] = text[j];
            for (int j = 0; j < n; j++) text[pos++] = k == '\t' ? ' ' : k;
            len += n; dirty = 1;
        }
    }
    con_clear();
    return len;
}
