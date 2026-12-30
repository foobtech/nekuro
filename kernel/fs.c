/* kurofs v1: one flat image holding a superblock, a block chain table,
 * inodes (which carry their own names) and 1 KiB data blocks.
 * It lives in RAM until there is a disk driver. */
#include "sys.h"
#define END 0xffff
static struct {
    char magic[8];
    uint16_t next[NBLK];            /* 0 = free; block 0 is never handed out */
    Inode inodes[NINO];
    uint8_t data[NBLK][BSZ];
} disk;
Inode *ino = disk.inodes;
int fs_uid;
int fs_can(int n, int want) {
    if (!fs_uid) return 1;
    int bits = ino[n].uid == fs_uid ? ino[n].mode >> 6 : ino[n].mode;
    return (bits & want) == want;
}

void *fs_image(uint32_t *len) { *len = sizeof disk; return &disk; }
static int len_(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int same(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }

uint32_t fs_now(void) {
    EfiTime t;
    if (arch_time(&t)) return 0;
    return t.month * 1000000u + t.day * 10000u + t.hour * 100u + t.min;
}
static void set_name(int n, const char *s) {
    int i = 0; for (; s[i] && i < 46; i++) ino[n].name[i] = s[i]; ino[n].name[i] = 0;
}
void fs_format(void) {
    memcpy(disk.magic, "KUROFS1", 8);
    ino[0].type = 2; ino[0].mode = 0755; ino[0].first = END; ino[0].mtime = fs_now();
}
int fs_child(int dir, const char *name) {
    for (int i = 1; i < NINO; i++) if (ino[i].type && ino[i].parent == dir && same(ino[i].name, name)) return i;
    return -1;
}
/* walk one path component at a time */
static int step(int at, const char *part) {
    if (ino[at].type != 2 || !fs_can(at, 1)) return -1;
    if (!*part || same(part, ".")) return at;
    if (same(part, "..")) return ino[at].parent;
    return fs_child(at, part);
}
static int walk(int cwd, const char *path, char *last) {
    int at = *path == '/' ? 0 : cwd;
    char part[47];
    for (;;) {
        while (*path == '/') path++;
        int n = 0; while (*path && *path != '/') { if (n >= 46) return -1; part[n++] = *path++; }
        part[n] = 0;
        const char *rest = path; while (*rest == '/') rest++;
        if (last && !*rest) { memcpy(last, part, n + 1); return at; }
        if (!n) return at;
        at = step(at, part);
        if (at < 0) return -1;
    }
}
int fs_lookup(int cwd, const char *path) { return *path ? walk(cwd, path, 0) : -1; }
int fs_create(int cwd, const char *path, int type) {
    char name[47]; int dir = walk(cwd, path, name);
    if (dir < 0 || ino[dir].type != 2 || !fs_can(dir, 3) || !*name || same(name, ".") || same(name, "..") || fs_child(dir, name) >= 0) return -1;
    for (int i = 1; i < NINO; i++) if (!ino[i].type) {
        memset(&ino[i], 0, sizeof ino[i]);
        ino[i].type = type; ino[i].parent = dir; ino[i].first = END; ino[i].mtime = fs_now();
        ino[i].uid = fs_uid; ino[i].mode = type == 2 ? 0755 : 0644;
        set_name(i, name);
        return i;
    }
    return -1;
}
int fs_used_blocks(void) { int u = 0; for (int i = 1; i < NBLK; i++) u += disk.next[i] != 0; return u; }
static void drop_blocks(int n) {
    for (uint16_t b = ino[n].first; b != END;) { uint16_t nx = disk.next[b]; disk.next[b] = 0; b = nx; }
    ino[n].first = END; ino[n].size = 0;
}
int fs_read(int n, char *out, int max) {
    int left = ino[n].size < (uint32_t)max ? (int)ino[n].size : max, done = 0;
    for (uint16_t b = ino[n].first; b != END && done < left; b = disk.next[b]) {
        int c = left - done < BSZ ? left - done : BSZ;
        memcpy(out + done, disk.data[b], c); done += c;
    }
    return done;
}
int fs_write(int n, const char *data, int len) {
    int have = (ino[n].size + BSZ - 1) / BSZ, need = (len + BSZ - 1) / BSZ;
    if (len > FMAX || need - have > NBLK - 1 - fs_used_blocks()) return -1;
    drop_blocks(n);
    uint16_t *link = &ino[n].first; int b = 1;
    for (int done = 0; done < len; done += BSZ) {
        while (disk.next[b]) b++;
        *link = b; disk.next[b] = END; link = &disk.next[b];
        memcpy(disk.data[b], data + done, len - done < BSZ ? len - done : BSZ);
    }
    ino[n].size = len; ino[n].mtime = fs_now();
    return 0;
}
int fs_empty(int dir) { for (int i = 1; i < NINO; i++) if (ino[i].type && ino[i].parent == dir) return 0; return 1; }
void fs_remove(int n) {
    for (int i = 1; i < NINO; i++) if (ino[i].type && ino[i].parent == n) fs_remove(i);
    drop_blocks(n); ino[n].type = 0;
}
int fs_move(int n, int dir, const char *name) {
    for (int d = dir; d; d = ino[d].parent) if (d == n) return -1;   /* into itself */
    if (!n || !*name || len_(name) > 46) return -1;
    ino[n].parent = dir; set_name(n, name);
    return 0;
}
void fs_path(int n, char *out) {
    int chain[64], d = 0, p = 0;
    for (; n && d < 64; n = ino[n].parent) chain[d++] = n;
    if (!d) out[p++] = '/';
    while (d--) {
        out[p++] = '/';
        for (const char *s = ino[chain[d]].name; *s && p < 250; s++) out[p++] = *s;
    }
    out[p] = 0;
}
