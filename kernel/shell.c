#include "sys.h"
#define VERSION "0.11.1"
#define CAP (FMAX)

static char buf_in[CAP], buf_out[CAP], file_buf[CAP];
static int in_len, out_len, capturing, status, cwd, oldcwd, home;
static char host[32] = "nekuro";
/* accounts: /etc/passwd is public, salted hashes go in /etc/shadow (root only) */
#define NUSER 8
typedef struct { char name[24]; int uid, admin, has_pw; uint8_t salt[16], hash[32]; } User;
static User users[NUSER];
static const char *user = "user";
static int nusers, me, stack_[8], depth;
static int can_unlink(int n);
static const char *user_name(int uid) {
    for (int i = 0; i < nusers; i++) if (users[i].uid == uid) return users[i].name;
    return "?";
}
static uint64_t start;
static int saver_lock, logged_out;
static int put_file(const char *path, const char *text, int len);

/* ---- small string and output helpers ---- */
static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int eq(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }
static void scopy(char *d, const char *s, int max) { int i = 0; for (; s[i] && i < max - 1; i++) d[i] = s[i]; d[i] = 0; }
static void outc(char c) { if (!capturing) con_putc(c); else if (out_len < CAP) buf_out[out_len++] = c; }
static void out(const char *s) { while (*s) outc(*s++); }
static void outn(uint64_t v, int width, char pad) {
    char b[24]; int n = 0;
    do { b[n++] = '0' + v % 10; v /= 10; } while (v);
    while (width-- > n) outc(pad);
    while (n) outc(b[--n]);
}
static void human(uint64_t v) {
    const char *u = "BKMG"; int i = 0;
    while (v >= 1024 && i < 3) { v /= 1024; i++; }
    outn(v, 0, ' '); outc(u[i]);
}
static void err(const char *cmd, const char *what, const char *why) {
    con_print(cmd); con_print(": ");
    if (what) { con_print(what); con_print(": "); }
    con_print(why); con_putc('\n'); status = 1;
}
static int atoi_(const char *s) { int v = 0; while (*s >= '0' && *s <= '9' && v < 100000000) v = v * 10 + *s++ - '0'; return v; }

/* ---- arguments ---- */
#define MAXA 128
typedef struct { int argc; char *argv[MAXA]; char flags[128]; int n; const char *name_pat; } Args;
#define F(c) (a->flags[(int)(c)])

/* * matches any run of characters, ? exactly one */
static int match(const char *p, const char *t) {
    const char *star = 0, *back = 0;
    while (*t) {
        if (*p == '*') star = p++, back = t;
        else if (*p == '?' || *p == *t) p++, t++;
        else if (star) p = star + 1, t = ++back;
        else return 0;
    }
    while (*p == '*') p++;
    return !*p;
}
/* text from a file, or from the pipe when no file is given */
static const char *input(const char *cmd, const char *path, int *len) {
    if (!path) { *len = in_len; return buf_in; }
    int n = fs_lookup(cwd, path);
    if (n < 0) { err(cmd, path, "No such file or directory"); return 0; }
    if (ino[n].type == 2) { err(cmd, path, "Is a directory"); return 0; }
    if (!fs_can(n, 4)) { err(cmd, path, "Permission denied"); return 0; }
    *len = fs_read(n, file_buf, CAP);
    return file_buf;
}
/* next line of a text; returns its length or -1 */
static int next_line(const char *t, int len, int *pos, const char **line) {
    if (*pos >= len) return -1;
    *line = t + *pos; int n = 0;
    while (*pos < len && t[*pos] != '\n') (*pos)++, n++;
    (*pos)++;
    return n;
}
static void outl(const char *s, int n) { while (n--) outc(*s++); outc('\n'); }

/* ---- files and directories ---- */
static void stamp(uint32_t t) {
    static const char *m[] = {"???","Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
    out(m[t / 1000000 <= 12 ? t / 1000000 : 0]); outc(' '); outn(t / 10000 % 100, 2, ' '); outc(' ');
    outn(t / 100 % 100, 2, '0'); outc(':'); outn(t % 100, 2, '0');
}
static void mode_str(int n) {
    outc(ino[n].type == 2 ? 'd' : '-');
    for (int i = 8; i >= 0; i--) outc(ino[n].mode >> i & 1 ? "xwr"[i % 3] : '-');
}
static void entry(Args *a, int n, const char *name) {
    if (F('l')) {
        mode_str(n); outc(' '); const char *o = user_name(ino[n].uid); out(o); for (int k = slen(o); k < 9; k++) outc(' ');
        if (F('h')) { outc(' '); human(ino[n].size); } else outn(ino[n].size, 7, ' ');
        outc(' '); stamp(ino[n].mtime); outc(' ');
    }
    if (!capturing && ino[n].type == 2) con_color(ACCENT2);
    out(name);
    if (F('F') && ino[n].type == 2) outc('/');
    if (!capturing) con_color(WHITE);
    out(F('l') || F('1') || capturing ? "\n" : "  ");
}
/* children in name order */
static int children(int dir, int *list) {
    int c = 0;
    for (int i = 1; i < NINO; i++) if (ino[i].type && ino[i].parent == dir) {
        int j = c++;
        while (j > 0) {
            const char *x = ino[list[j - 1]].name, *y = ino[i].name;
            while (*x && *x == *y) x++, y++;
            if ((uint8_t)*x < (uint8_t)*y) break;
            list[j] = list[j - 1]; j--;
        }
        list[j] = i;
    }
    return c;
}
static void list_dir(Args *a, int dir, int header) {
    int list[NINO], c = children(dir, list), shown = 0;
    if (!fs_can(dir, 4)) { err("ls", ino[dir].name, "Permission denied"); return; }
    if (header) { char p[256]; fs_path(dir, p); out(p); out(":\n"); }
    if (F('a')) { entry(a, dir, "."); entry(a, ino[dir].parent, ".."); shown = 2; }
    for (int i = 0; i < c; i++) if (F('a') || ino[list[i]].name[0] != '.') { entry(a, list[i], ino[list[i]].name); shown++; }
    if (shown && !F('l') && !F('1') && !capturing) outc('\n');
    if (F('R')) for (int i = 0; i < c; i++)
        if (ino[list[i]].type == 2 && (F('a') || ino[list[i]].name[0] != '.')) { outc('\n'); list_dir(a, list[i], 1); }
}
static void c_ls(Args *a) {
    if (a->argc == 1) { list_dir(a, cwd, F('R')); return; }
    for (int i = 1; i < a->argc; i++) {
        int n = fs_lookup(cwd, a->argv[i]);
        if (n < 0) err("ls", a->argv[i], "No such file or directory");
        else if (ino[n].type == 2 && !F('d')) list_dir(a, n, a->argc > 2 || F('R'));
        else { entry(a, n, a->argv[i]); if (!F('l') && !F('1') && !capturing) outc('\n'); }
    }
}
static void c_cd(Args *a) {
    int n = a->argc < 2 ? home : eq(a->argv[1], "-") ? oldcwd : fs_lookup(cwd, a->argv[1]);
    if (n < 0 || !ino[n].type) err("cd", a->argv[1], "No such file or directory");
    else if (ino[n].type != 2) err("cd", a->argv[1], "Not a directory");
    else if (!fs_can(n, 1)) err("cd", a->argv[1], "Permission denied");
    else { oldcwd = cwd; cwd = n; if (a->argc > 1 && eq(a->argv[1], "-")) { char p[256]; fs_path(n, p); out(p); outc('\n'); } }
}
static void c_pwd(Args *a) { (void)a; char p[256]; fs_path(cwd, p); out(p); outc('\n'); }
static void c_mkdir(Args *a) {
    for (int i = 1; i < a->argc; i++) {
        char *s = a->argv[i];
        if (F('p')) {
            for (char *q = s + 1;; q++) if (*q == '/' || !*q) {
                char keep = *q; *q = 0;
                int n = fs_lookup(cwd, s);
                if (n < 0) n = fs_create(cwd, s, 2);
                if (n < 0 || ino[n].type != 2) { err("mkdir", s, "cannot create directory"); *q = keep; break; }
                *q = keep; if (!keep) break;
            }
        } else if (fs_create(cwd, s, 2) < 0) err("mkdir", s, "cannot create directory");
    }
}
static void c_rmdir(Args *a) {
    for (int i = 1; i < a->argc; i++) {
        int n = fs_lookup(cwd, a->argv[i]);
        if (n <= 0 || ino[n].type != 2) err("rmdir", a->argv[i], "Not a directory");
        else if (!can_unlink(n) && fs_empty(n)) err("rmdir", a->argv[i], "Permission denied");
        else if (!fs_empty(n)) err("rmdir", a->argv[i], "Directory not empty");
        else if (n == cwd) err("rmdir", a->argv[i], "Directory is in use");
        else { if (oldcwd == n) oldcwd = cwd; fs_remove(n); }
    }
}
/* may the current user delete this entry (and, for a tree, what is in it)? */
static int can_unlink(int n) {
    int d = ino[n].parent;
    if (!fs_can(d, 3)) return 0;
    if (fs_uid && ino[d].mode & 01000 && ino[n].uid != fs_uid) return 0;
    for (int i = 1; i < NINO; i++) if (ino[i].type && ino[i].parent == n && !can_unlink(i)) return 0;
    return 1;
}
static int inside(int n, int dir) { for (; n; n = ino[n].parent) if (n == dir) return 1; return 0; }
static void c_rm(Args *a) {
    for (int i = 1; i < a->argc; i++) {
        int n = fs_lookup(cwd, a->argv[i]);
        if (n < 0) { if (!F('f')) err("rm", a->argv[i], "No such file or directory"); }
        else if (ino[n].type == 2 && !F('r') && !F('R')) err("rm", a->argv[i], "Is a directory");
        else if (!n || inside(cwd, n)) err("rm", a->argv[i], "refusing to remove a directory you are in");
        else if (!can_unlink(n)) err("rm", a->argv[i], "Permission denied");
        else { if (inside(oldcwd, n)) oldcwd = cwd; fs_remove(n); }
    }
}
static void c_touch(Args *a) {
    for (int i = 1; i < a->argc; i++) {
        int n = fs_lookup(cwd, a->argv[i]);
        if (n >= 0) { if (fs_can(n, 2)) ino[n].mtime = fs_now(); else err("touch", a->argv[i], "Permission denied"); }
        else if (!F('c') && fs_create(cwd, a->argv[i], 1) < 0) err("touch", a->argv[i], "cannot create file");
    }
}
static int copy_tree(int from, int dir, const char *name) {
    if (!fs_can(from, ino[from].type == 2 ? 5 : 4) || !fs_can(dir, 3)) return -1;
    int n = fs_child(dir, name);
    if (n < 0) n = fs_create(dir, name, ino[from].type);
    if (n < 0 || ino[n].type != ino[from].type || (ino[n].type == 1 && !fs_can(n, 2))) return -1;
    memcpy(ino[n].note, ino[from].note, sizeof ino[n].note);
    if (ino[from].type == 1) return fs_write(n, file_buf, fs_read(from, file_buf, CAP));
    for (int i = 1; i < NINO; i++) if (ino[i].type && ino[i].parent == from && copy_tree(i, n, ino[i].name)) return -1;
    return 0;
}
/* cp and mv share the "where does it go" rules */
static void transfer(Args *a, int move) {
    const char *cmd = move ? "mv" : "cp";
    if (a->argc < 3) { err(cmd, 0, "missing operand"); return; }
    char *dst = a->argv[a->argc - 1];
    int d = fs_lookup(cwd, dst), isdir = d >= 0 && ino[d].type == 2;
    if (a->argc > 3 && !isdir) { err(cmd, dst, "Not a directory"); return; }
    for (int i = 1; i < a->argc - 1; i++) {
        int s = fs_lookup(cwd, a->argv[i]);
        if (s < 0) { err(cmd, a->argv[i], "No such file or directory"); continue; }
        if (!move && ino[s].type == 2 && !F('r') && !F('R')) { err(cmd, a->argv[i], "-r not specified"); continue; }
        int dir = d; char name[47];
        if (isdir) scopy(name, ino[s].name, sizeof name);
        else {
            char parent[LINE]; scopy(parent, dst, LINE);
            int cut = slen(parent); while (cut > 0 && parent[cut - 1] != '/') cut--;
            scopy(name, parent + cut, sizeof name); parent[cut] = 0;
            dir = cut ? fs_lookup(cwd, parent) : cwd;
        }
        if (dir < 0 || ino[dir].type != 2 || !*name) { err(cmd, dst, "No such file or directory"); continue; }
        int old = fs_child(dir, name);
        if (old == s) { err(cmd, a->argv[i], "source and destination are the same"); continue; }
        if (old >= 0 && F('n')) continue;
        if (inside(dir, s)) { err(cmd, a->argv[i], "cannot put a directory inside itself"); continue; }
        if (old >= 0 && (ino[old].type != ino[s].type || inside(s, old))) { err(cmd, dst, "cannot overwrite"); continue; }
        if (move) {
            if (!can_unlink(s) || !fs_can(dir, 3) || (old >= 0 && !can_unlink(old))) { err(cmd, a->argv[i], "Permission denied"); continue; }
            if (old >= 0 && ino[old].type == 2 && !fs_empty(old)) { err(cmd, dst, "Directory not empty"); continue; }
            if (old >= 0) fs_remove(old);
            if (fs_move(s, dir, name)) err(cmd, a->argv[i], "cannot move");
        } else if (copy_tree(s, dir, name)) err(cmd, a->argv[i], "copy failed (permission or space)");
    }
}
static void c_cp(Args *a) { transfer(a, 0); }
static void c_mv(Args *a) { transfer(a, 1); }

/* ---- text ---- */
static void c_cat(Args *a) {
    int num = 1;
    for (int i = 1; i < (a->argc > 1 ? a->argc : 2); i++) {
        int len; const char *t = input("cat", a->argc > 1 ? a->argv[i] : 0, &len);
        if (!t) continue;
        for (int j = 0; j < len; j++) {
            if (F('n') && (!j || t[j - 1] == '\n')) { outn(num++, 6, ' '); out("  "); }
            outc(t[j]);
        }
    }
}
static void c_echo(Args *a) {
    for (int i = 1; i < a->argc; i++) { if (i > 1) outc(' '); out(a->argv[i]); }
    if (!F('n')) outc('\n');
}
static void headtail(Args *a, int tail) {
    int len; const char *t = input(tail ? "tail" : "head", a->argc > 1 ? a->argv[1] : 0, &len), *l;
    if (!t) return;
    int want = F('n') ? a->n : 10, total = 0, pos = 0, i = 0, n;
    while (next_line(t, len, &pos, &l) >= 0) total++;
    for (pos = 0; (n = next_line(t, len, &pos, &l)) >= 0; i++) if (tail ? i >= total - want : i < want) outl(l, n);
}
static void c_head(Args *a) { headtail(a, 0); }
static void c_tail(Args *a) { headtail(a, 1); }
static void c_wc(Args *a) {
    const char *path = a->argc > 1 ? a->argv[1] : 0;
    int len; const char *t = input("wc", path, &len);
    if (!t) return;
    int lines = 0, words = 0, in = 0, all = !F('l') && !F('w') && !F('c');
    for (int i = 0; i < len; i++) {
        lines += t[i] == '\n';
        int sp = t[i] == ' ' || t[i] == '\n' || t[i] == '\t';
        if (!sp && !in) words++;
        in = !sp;
    }
    if (all || F('l')) { outn(lines, 0, ' '); outc(' '); }
    if (all || F('w')) { outn(words, 0, ' '); outc(' '); }
    if (all || F('c')) { outn(len, 0, ' '); outc(' '); }
    if (path) out(path);
    outc('\n');
}
static int low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static void c_grep(Args *a) {
    if (a->argc < 2) { err("grep", 0, "usage: grep [-invc] PATTERN [FILE]"); return; }
    int len; const char *t = input("grep", a->argc > 2 ? a->argv[2] : 0, &len), *l;
    if (!t) return;
    const char *pat = a->argv[1];
    int pos = 0, n, no = 0, hits = 0, m = slen(pat);
    while ((n = next_line(t, len, &pos, &l)) >= 0) {
        int found = !m; no++;
        for (int i = 0; !found && i + m <= n; i++) {
            int j = 0;
            while (j < m && (F('i') ? low(l[i + j]) == low(pat[j]) : l[i + j] == pat[j])) j++;
            found = j == m;
        }
        if (found == !F('v')) {
            hits++;
            if (!F('c')) { if (F('n')) { outn(no, 0, ' '); outc(':'); } outl(l, n); }
        }
    }
    if (F('c')) { outn(hits, 0, ' '); outc('\n'); }
    if (!hits) status = 1;
}
static void c_sort(Args *a) {
    int len; const char *t = input("sort", a->argc > 1 ? a->argv[1] : 0, &len), *l;
    if (!t) return;
    static const char *at[4096]; static int ln[4096];
    int pos = 0, n, c = 0;
    while ((n = next_line(t, len, &pos, &l)) >= 0 && c < 4096) {
        int j = c++;
        while (j > 0) {
            int m = ln[j - 1] < n ? ln[j - 1] : n, k = 0;
            while (k < m && at[j - 1][k] == l[k]) k++;
            int cmp = k < m ? (uint8_t)at[j - 1][k] - (uint8_t)l[k] : ln[j - 1] - n;
            if (F('r') ? cmp >= 0 : cmp <= 0) break;
            at[j] = at[j - 1]; ln[j] = ln[j - 1]; j--;
        }
        at[j] = l; ln[j] = n;
    }
    for (int i = 0; i < c; i++) {
        if (F('u') && i && ln[i] == ln[i - 1]) {
            int k = 0; while (k < ln[i] && at[i][k] == at[i - 1][k]) k++;
            if (k == ln[i]) continue;
        }
        outl(at[i], ln[i]);
    }
}
static void c_uniq(Args *a) {
    int len; const char *t = input("uniq", a->argc > 1 ? a->argv[1] : 0, &len), *l, *prev = 0;
    if (!t) return;
    int pos = 0, n, pn = 0, count = 0;
    for (;;) {
        n = next_line(t, len, &pos, &l);
        int same = prev && n == pn;
        for (int i = 0; same && i < n; i++) same = l[i] == prev[i];
        if (prev && !same) { if (F('c')) { outn(count, 7, ' '); outc(' '); } outl(prev, pn); count = 0; }
        if (n < 0) break;
        prev = l; pn = n; count++;
    }
}
static void c_seq(Args *a) {
    int lo = a->argc > 2 ? atoi_(a->argv[1]) : 1, hi = a->argc > 1 ? atoi_(a->argv[a->argc - 1]) : 0;
    for (int i = lo; i <= hi && i - lo < 10000; i++) { outn(i, 0, ' '); outc('\n'); }
}

/* ---- searching and disk use ---- */
static void walk_print(int n, int depth, Args *a, int tree, char *path) {
    int list[NINO], c = children(n, list), end = slen(path);
    for (int i = 0; i < c; i++) {
        int k = list[i];
        if (end + slen(ino[k].name) + 2 > 256) continue;
        path[end] = '/'; scopy(path + end + (end && path[end - 1] == '/' ? 0 : 1), ino[k].name, 47);
        if (tree) {
            for (int d = 0; d < depth; d++) out("    ");
            out(i + 1 == c ? "`-- " : "|-- "); out(ino[k].name); outc('\n');
        } else if (!a->name_pat || match(a->name_pat, ino[k].name)) { out(path); outc('\n'); }
        if (ino[k].type == 2 && fs_can(k, 5)) walk_print(k, depth + 1, a, tree, path);
        path[end] = 0;
    }
}
static void c_find(Args *a) {
    const char *start_ = a->argc > 1 ? a->argv[1] : ".";
    int n = fs_lookup(cwd, start_); char path[256]; scopy(path, start_, sizeof path);
    if (n < 0) { err("find", start_, "No such file or directory"); return; }
    if (!a->name_pat || match(a->name_pat, ino[n].name)) { out(path); outc('\n'); }
    if (ino[n].type == 2) walk_print(n, 0, a, 0, path);
}
static void c_tree(Args *a) {
    const char *s = a->argc > 1 ? a->argv[1] : ".";
    int n = fs_lookup(cwd, s); char path[256] = ".";
    if (n < 0 || ino[n].type != 2) { err("tree", s, "Not a directory"); return; }
    out(s); outc('\n'); walk_print(n, 0, a, 1, path);
}
static uint64_t tree_size(int n) {
    uint64_t s = ino[n].size;
    for (int i = 1; i < NINO; i++) if (ino[i].type && ino[i].parent == n) s += tree_size(i);
    return s;
}
static void c_du(Args *a) {
    const char *s = a->argc > 1 ? a->argv[1] : ".";
    int n = fs_lookup(cwd, s);
    if (n < 0) { err("du", s, "No such file or directory"); return; }
    uint64_t v = tree_size(n);
    if (F('h')) {
        uint64_t s = v; while (s >= 1024) s /= 1024;
        for (int i = s > 999 ? 4 : s > 99 ? 3 : s > 9 ? 2 : 1; i < 11; i++) outc(' ');
        human(v);
    } else outn(F('b') ? v : (v + 1023) / 1024, 0, ' ');
    outc('\t'); out(s); outc('\n');
}
static void c_df(Args *a) {
    uint64_t total = (NBLK - 1), used = fs_used_blocks();
    out("Filesystem  Size  Used  Avail  Mounted on\nkurofs      ");
    if (F('h')) { human(total * BSZ); out("  "); human(used * BSZ); out("    "); human((total - used) * BSZ); }
    else { outn(total, 0, ' '); out("  "); outn(used, 0, ' '); out("     "); outn(total - used, 0, ' '); }
    out("    /\n");
}
static void c_stat(Args *a) {
    for (int i = 1; i < a->argc; i++) {
        int n = fs_lookup(cwd, a->argv[i]);
        if (n < 0) { err("stat", a->argv[i], "No such file or directory"); continue; }
        out("  File: "); out(a->argv[i]); out("\n  Size: "); outn(ino[n].size, 0, ' ');
        out(ino[n].type == 2 ? "   directory" : "   regular file"); out("\n Inode: "); outn(n, 0, ' ');
        out("\nModify: "); stamp(ino[n].mtime); out("\n  Note: "); out(ino[n].note); outc('\n');
    }
}
/* kurofs extra: every file can describe itself */
static void c_note(Args *a) {
    if (a->argc < 2) { err("note", 0, "usage: note FILE [TEXT]"); return; }
    int n = fs_lookup(cwd, a->argv[1]);
    if (n < 0) { err("note", a->argv[1], "No such file or directory"); return; }
    if (a->argc == 2) { out(ino[n].note); outc('\n'); return; }
    if (!fs_can(n, 2)) { err("note", a->argv[1], "Permission denied"); return; }
    int p = 0;
    for (int i = 2; i < a->argc; i++) {
        if (i > 2 && p < 63) ino[n].note[p++] = ' ';
        for (char *s = a->argv[i]; *s && p < 63; s++) ino[n].note[p++] = *s;
    }
    ino[n].note[p] = 0;
}

/* ---- system ---- */
static void c_uname(Args *a) {
    char cpu[49]; arch_cpu_name(cpu);
    const char *part[] = { "Nekuro", host, VERSION, "x86_64", "Nekuro" };
    const char fl[] = "snrmo";
    int any = 0;
    for (int i = 0; i < 5; i++) if (F(fl[i]) || F('a')) { if (any) outc(' '); out(part[i]); any = 1; }
    if (!any) out("Nekuro");
    outc('\n');
}
static void c_whoami(Args *a) { (void)a; out(user); outc('\n'); }
static int put_file(const char *path, const char *text, int len) {
    int old = fs_uid; fs_uid = 0;
    int n = fs_lookup(0, path);
    if (n < 0) n = fs_create(0, path, 1);
    int r = n < 0 ? -1 : fs_write(n, text, len);
    fs_uid = old;
    return r;
}
static void load_host(void) {
    int old = fs_uid; fs_uid = 0;
    int n = fs_lookup(0, "/etc/hostname"), len = n < 0 ? 0 : fs_read(n, host, sizeof host - 1);
    int i = 0; while (i < len && host[i] > ' ') i++;
    host[i] = 0; if (!i) scopy(host, "nekuro", sizeof host);
    fs_uid = old;
}
static int good_name(const char *s) {
    int n = 0;
    for (; s[n]; n++) if (!((s[n] >= 'a' && s[n] <= 'z') || (n && ((s[n] >= '0' && s[n] <= '9') || s[n] == '-')))) return 0;
    return n > 0 && n < 24;
}
static void c_hostname(Args *a) {
    load_host();
    if (a->argc < 2) { out(host); outc('\n'); return; }
    if (fs_uid) { err("hostname", 0, "Permission denied (try sudo)"); return; }
    if (!good_name(a->argv[1])) { err("hostname", a->argv[1], "use a-z, 0-9 and -"); return; }
    char t[32]; scopy(t, a->argv[1], 30); int n = slen(t); t[n++] = '\n';
    put_file("/etc/hostname", t, n); load_host();
}
/* accounts */
static int find_user(const char *name) { for (int i = 0; i < nusers; i++) if (eq(users[i].name, name)) return i; return -1; }
typedef struct { char *t; int n; } Text;
static void add_s(Text *t, const char *s) { while (*s && t->n < 2000) t->t[t->n++] = *s++; }
static void add_hex(Text *t, const uint8_t *p, int n) {
    for (int i = 0; i < n; i++) { char h[3] = { "0123456789abcdef"[p[i] >> 4], "0123456789abcdef"[p[i] & 15], 0 }; add_s(t, h); }
}
static void save_users(void) {
    static char pw[2048], sh[2048]; Text p = { pw, 0 }, q = { sh, 0 };
    for (int i = 0; i < nusers; i++) {
        User *u = &users[i];
        char id[12]; int n = 11, x = u->uid; id[n] = 0;
        do { id[--n] = '0' + x % 10; x /= 10; } while (x);
        add_s(&p, u->name); add_s(&p, ":x:"); add_s(&p, id + n); add_s(&p, u->uid ? ":/home/" : ":/root");
        if (u->uid) add_s(&p, u->name);
        add_s(&p, "\n");
        add_s(&q, u->name); add_s(&q, ":");
        if (u->has_pw) { add_s(&q, "sha256$50000$"); add_hex(&q, u->salt, 16); add_s(&q, "$"); add_hex(&q, u->hash, 32); }
        add_s(&q, "\n");
    }
    put_file("/etc/passwd", p.t, p.n);
    put_file("/etc/shadow", q.t, q.n);
    ino[fs_lookup(0, "/etc/shadow")].mode = 0600;
}
static void wipe(char *p, int n) { volatile char *v = p; while (n--) *v++ = 0; }
static int ask_password(int who) {
    if (!users[who].has_pw) return 1;
    char pw[64]; uint8_t h[32];
    con_print("Password: "); read_secret(pw, sizeof pw);
    password_hash(pw, users[who].salt, h); wipe(pw, sizeof pw);
    int diff = 0; for (int i = 0; i < 32; i++) diff |= h[i] ^ users[who].hash[i];
    if (diff) {                                   /* slow down guessing */
        uint64_t t0 = arch_ticks(); while (arch_ticks() - t0 < 2000 * B->tsc_per_ms) arch_getchar();
    }
    return !diff;
}
static void set_password(int who, const char *pw) {
    uint8_t seed[48]; uint64_t t = arch_ticks();
    memcpy(seed, &t, 8); memcpy(seed + 8, users[who].salt, 16);
    t = arch_ticks(); memcpy(seed + 24, &t, 8); memset(seed + 32, who, 16);
    uint8_t d[32]; sha256(seed, sizeof seed, d);
    memcpy(users[who].salt, d, 16);
    password_hash(pw, users[who].salt, users[who].hash);
    users[who].has_pw = 1;
}
static void become(int who) {
    me = who; fs_uid = users[who].uid; user = users[who].name; procs[0].uid = fs_uid;
    char p[64] = "/home/"; scopy(p + 6, user, 40);
    home = fs_lookup(0, fs_uid ? p : "/root");
    if (home < 0) home = 0;
}
static int add_user(const char *name, int uid, int admin) {
    User *u = &users[nusers++];
    scopy(u->name, name, sizeof u->name); u->uid = uid; u->admin = admin; u->has_pw = 0;
    char p[64] = "/home/"; scopy(p + 6, name, 40);
    int old = fs_uid; fs_uid = 0;
    int h = fs_lookup(0, p);
    if (h < 0) h = fs_create(0, p, 2);
    if (h >= 0) {
        static const char *folders[] = { "Desktop", "Documents", "Downloads", "Music", "Pictures", "Videos" };
        ino[h].uid = uid; ino[h].mode = 0700;
        for (int i = 0; i < 6; i++) {
            int d = fs_child(h, folders[i]);
            if (d < 0) d = fs_create(h, folders[i], 2);
            if (d >= 0) ino[d].uid = uid;
        }
    }
    fs_uid = old;
    return h;
}
static int next_uid = 1001;
static void c_useradd(Args *a) {
    if (fs_uid) { err("useradd", 0, "Permission denied (try sudo)"); return; }
    if (a->argc != 2 || !good_name(a->argv[1])) { err("useradd", 0, "usage: useradd NAME (a-z, 0-9, -)"); return; }
    if (find_user(a->argv[1]) >= 0) { err("useradd", a->argv[1], "already exists"); return; }
    if (nusers == NUSER) { err("useradd", 0, "user table full"); return; }
    if (add_user(a->argv[1], next_uid++, 0) < 0) err("useradd", a->argv[1], "could not create home");
    save_users();
}
static void c_userdel(Args *a) {
    if (fs_uid) { err("userdel", 0, "Permission denied (try sudo)"); return; }
    int u = a->argc > 1 ? find_user(a->argv[a->argc - 1]) : -1;
    if (u < 0) { err("userdel", 0, "no such user"); return; }
    int busy = u == me; for (int i = 0; i < depth; i++) busy |= stack_[i] == u;
    if (!users[u].uid || busy) { err("userdel", users[u].name, "user is root or logged in"); return; }
    if (F('r')) {
        char p[64] = "/home/"; scopy(p + 6, users[u].name, 40);
        int h = fs_lookup(0, p);
        if (h > 0 && !inside(cwd, h)) { if (inside(oldcwd, h)) oldcwd = cwd; fs_remove(h); }
    }
    for (int i = u; i < nusers - 1; i++) users[i] = users[i + 1];
    nusers--;
    if (me > u) me--;
    for (int i = 0; i < depth; i++) if (stack_[i] > u) stack_[i]--;
    user = users[me].name; save_users();
}
static void c_passwd(Args *a) {
    int u = a->argc > 1 ? find_user(a->argv[1]) : me;
    if (u < 0) { err("passwd", a->argv[1], "no such user"); return; }
    if (fs_uid && u != me) { err("passwd", 0, "Permission denied"); return; }
    if (fs_uid && !ask_password(u)) { err("passwd", 0, "wrong password"); return; }
    char x[64], y[64];
    con_print("New password: "); read_secret(x, sizeof x);
    con_print("Again: "); read_secret(y, sizeof y);
    if (!eq(x, y)) err("passwd", 0, "passwords do not match");
    else if (slen(x) < 4) err("passwd", 0, "use at least 4 characters");
    else { set_password(u, x); save_users(); out("password updated\n"); }
    wipe(x, sizeof x); wipe(y, sizeof y);
}
static void c_su(Args *a) {
    int u = find_user(a->argc > 1 ? a->argv[1] : "root");
    if (u < 0) { err("su", a->argv[1], "no such user"); return; }
    if (depth == 8) { err("su", 0, "too many nested logins"); return; }
    /* root has no password until one is set: only admins may walk in */
    if (fs_uid && !users[u].uid && !users[u].has_pw && !users[me].admin) { err("su", 0, "Permission denied"); return; }
    if (fs_uid && !ask_password(u)) { err("su", 0, "wrong password"); return; }
    stack_[depth++] = me; become(u);
}
static void c_exit(Args *a) {
    (void)a;
    if (!depth) { err("exit", 0, "this is the login shell; use poweroff"); return; }
    become(stack_[--depth]);
    if (!fs_can(cwd, 1)) cwd = home;
}
static void c_id(Args *a) {
    int u = a->argc > 1 ? find_user(a->argv[1]) : me;
    if (u < 0) { err("id", a->argv[1], "no such user"); return; }
    out("uid="); outn(users[u].uid, 0, ' '); outc('('); out(users[u].name); out(")");
    if (users[u].admin) out(" groups=admin");
    outc('\n');
}
static void c_users(Args *a) { (void)a; for (int i = 0; i < nusers; i++) { out(users[i].name); outc('\n'); } }
static void c_chmod(Args *a) {
    int mode = 0;
    const char *m = a->argc > 2 ? a->argv[1] : "";
    int ok = *m != 0;
    for (const char *s = m; *s; s++) { if (*s < '0' || *s > '7') ok = 0; else mode = (mode * 8 + *s - '0') & 01777; }
    if (!ok) { err("chmod", 0, "usage: chmod MODE FILE... (octal, like 644)"); return; }
    for (int i = 2; i < a->argc; i++) {
        int n = fs_lookup(cwd, a->argv[i]);
        if (n < 0) err("chmod", a->argv[i], "No such file or directory");
        else if (fs_uid && ino[n].uid != fs_uid) err("chmod", a->argv[i], "Operation not permitted");
        else ino[n].mode = mode;
    }
}
static void c_chown(Args *a) {
    if (fs_uid) { err("chown", 0, "Permission denied (try sudo)"); return; }
    int u = a->argc > 2 ? find_user(a->argv[1]) : -1;
    if (u < 0) { err("chown", 0, "usage: chown USER FILE..."); return; }
    for (int i = 2; i < a->argc; i++) {
        int n = fs_lookup(cwd, a->argv[i]);
        if (n < 0) err("chown", a->argv[i], "No such file or directory"); else ino[n].uid = users[u].uid;
    }
}
static void c_lock(Args *a) {
    (void)a;
    if (!users[me].has_pw) { err("lock", 0, "set a password first with passwd"); return; }
    do { con_clear(); con_print("Locked: "); con_print(user); con_putc('\n'); } while (!ask_password(me));
    con_clear();
}
void saver_unlock(void) { if (saver_lock && users[me].has_pw) c_lock(0); }
/* ask who is logging in; the name is only asked for when there is a choice */
static void login(int ask_name) {
    int regular = 0, only = 0;
    for (int i = 0; i < nusers; i++) if (users[i].uid) { regular++; only = i; }
    if (!ask_name && regular < 2 && !users[only].has_pw) { become(only); return; }
    for (;;) {
        int who = only;
        con_print("Login: ");
        if (ask_name || regular > 1) {
            char name[24]; read_name(name, sizeof name);
            if (!*name) continue;
            who = find_user(name);
            /* root only logs in here once it has a password */
            if (who < 0 || (!users[who].uid && !users[who].has_pw)) { con_print("Login incorrect\n"); continue; }
        } else { con_print(users[who].name); con_putc('\n'); }
        if (ask_password(who)) { become(who); return; }
        con_print("Login incorrect\n");
    }
}
static void c_logout(Args *a) {
    (void)a;
    if (capturing) { err("logout", 0, "cannot be piped or redirected"); return; }
    for (int i = 1; i < NPROC; i++) procs[i].state = 0;     /* end their processes */
    history_clear(); in_len = 0; depth = 0;
    con_clear(); login(1); con_clear();
    con_print("Welcome to Nekuro!\nType help for commands.\n\n");
    cwd = oldcwd = home; logged_out = 1;
}
/* network */
static void hex(uint32_t v, int n);
static void out_ip(uint32_t ip) { for (int i = 3; i >= 0; i--) { outn(ip >> (8 * i) & 255, 0, ' '); if (i) outc('.'); } }
static int online(const char *cmd) {
    int r = net_configure();
    if (r == NET_NOCARD) err(cmd, 0, "no supported network card");
    else if (r == NET_NOLINK) err(cmd, 0, "no link (is the cable in at both ends?)");
    else if (r == NET_NODHCP) err(cmd, 0, "no address received (DHCP timed out)");
    return r == NET_OK;
}
static void c_ifconfig(Args *a) {
    if (a->argc > 1 && eq(a->argv[1], "renew")) net_forget();
    else if (a->argc > 1) { err("ifconfig", 0, "usage: ifconfig [renew]"); return; }
    if (!online("ifconfig")) return;
    out("eth0  mac ");
    for (int i = 0; i < 6; i++) { hex(net.mac[i], 2); if (i < 5) outc(':'); }
    out("\n      inet "); out_ip(net.ip); out("  netmask "); out_ip(net.mask);
    out("\n      gateway "); out_ip(net.gateway); out("  dns "); out_ip(net.dns); outc('\n');
}
/* dotted address, or 0 if it is not one */
static uint32_t parse_ip(const char *s) {
    uint32_t ip = 0;
    for (int i = 0; i < 4; i++) {
        int v = 0, d = 0;
        while (*s >= '0' && *s <= '9' && d < 4) v = v * 10 + *s++ - '0', d++;
        if (!d || v > 255 || (i < 3 ? *s++ != '.' : *s)) return 0;
        ip = ip << 8 | v;
    }
    return ip;
}
static void c_ping(Args *a) {
    int count = 4, i = 1;
    if (F('c') && a->argc > 2) count = atoi_(a->argv[i++]);
    if (i != a->argc - 1 || count < 1) { err("ping", 0, "usage: ping [-c N] HOST"); return; }
    if (!online("ping")) return;
    const char *host_ = a->argv[i];
    uint32_t ip = parse_ip(host_);
    if (!ip) ip = net_lookup(host_);
    if (!ip) { err("ping", host_, "could not find that name"); return; }
    out("PING "); out(host_); out(" ("); out_ip(ip); out(")\n");
    int sent = 0, got = 0;
    for (int seq = 1; seq <= count; seq++) {
        int ttl, us = net_ping(ip, seq, &ttl);
        sent++;
        if (us < 0) out("request timed out\n");
        else {
            got++;
            out("reply from "); out_ip(ip); out(": seq="); outn(seq, 0, ' '); out(" ttl="); outn(ttl, 0, ' ');
            out(" time="); outn(us / 1000, 0, ' '); outc('.'); outn(us / 100 % 10, 0, ' '); out(" ms\n");
        }
        if (seq < count) {                          /* one a second; Ctrl+C stops */
            uint64_t t = arch_ticks(); int stop = 0;
            while (!stop && arch_ticks() - t < 1000 * B->tsc_per_ms) stop = arch_getchar() == 3;
            if (stop) break;
        }
    }
    outn(sent, 0, ' '); out(" sent, "); outn(got, 0, ' '); out(" received\n");
    if (!got) status = 1;
}
/* editor */
static char edit_path[LINE];
static int edit_save(int len) {
    int n = fs_lookup(cwd, edit_path);
    if (n < 0) n = fs_create(cwd, edit_path, 1);
    if (n < 0 || ino[n].type != 1 || !fs_can(n, 2)) return -1;
    return fs_write(n, edit_buffer(), len);
}
static void c_edit(Args *a) {
    if (a->argc != 2) { err("edit", 0, "usage: edit FILE"); return; }
    if (capturing) { err("edit", 0, "cannot be piped or redirected"); return; }
    scopy(edit_path, a->argv[1], LINE);
    int n = fs_lookup(cwd, edit_path), len = 0;
    if (n >= 0) {
        if (ino[n].type != 1) { err("edit", edit_path, "Is a directory"); return; }
        if (!fs_can(n, 4)) { err("edit", edit_path, "Permission denied"); return; }
        if (ino[n].size > 65000) { err("edit", edit_path, "file too large"); return; }
        len = fs_read(n, edit_buffer(), 65000);
    }
    edit_run(edit_path, len, edit_save);
}
/* hardware */
static void hex(uint32_t v, int n) { while (n--) outc("0123456789abcdef"[v >> (4 * n) & 15]); }
static const char *kind_of(int c) {
    if (c == 0x0c0330) return "USB 3 controller (xHCI)";
    if (c == 0x0c0320) return "USB 2 controller (EHCI)";
    static const char *k[] = { "device", "storage", "network", "display", "audio/video", "memory", "bridge", "communication", "system", "input", "dock", "processor", "serial bus" };
    return c >> 16 < 13 ? k[c >> 16] : "device";
}
static void pci_line(const PciDev *d) {
    hex(d->bus, 2); outc(':'); hex(d->dev, 2); outc('.'); hex(d->fn, 1); outc(' ');
    hex(d->vendor, 4); outc(':'); hex(d->device, 4); outc(' '); out(kind_of(d->class_code)); outc('\n');
}
static void usb_lines(const PciDev *d) {
    static UsbDev list[16];
    int n = usb_scan(d, list, 16);
    if (n < 0) { err("lsusb", 0, "controller did not start"); return; }
    for (int i = 0; i < n; i++) {
        UsbDev *u = &list[i];
        out(u->ehci ? "usb2 port " : "usb3 port ");
        if (u->ehci && u->port > 9) { outn(u->port / 10, 0, ' '); outc('.'); outn(u->port % 10, 0, ' '); } else outn(u->port, 0, ' ');
        out(": ");
        if (!u->vendor) { out("connected, but it did not answer\n"); continue; }
        hex(u->vendor, 4); outc(':'); hex(u->product, 4); outc(' ');
        int c = u->class_code;
        out(c == 8 ? "storage" : c == 3 ? "keyboard or mouse" : c == 9 ? "hub" : c == 14 ? "camera" :
            c == 0xe0 ? "bluetooth" : c == 1 ? "audio" : "device");
        if (u->name[0]) { out("  "); out(u->name); }
        outc('\n');
    }
}
static int x_code(const UsbDev *u) { return u->code; }
static int drives;
static void disk_lines(const PciDev *d) {
    static UsbDev list[16];
    int n = usb_scan(d, list, 16);
    if (n < 0) { err("lsblk", 0, "controller did not start"); return; }
    for (int i = 0; i < n; i++) {
        UsbDev *u = &list[i];
        if (u->class_code != 8) continue;
        out("usb"); outn(drives++, 0, ' '); out("      ");
        if (!u->bytes) { out("could not read  "); out(u->name);
            out("  (step "); outn(u->step, 0, ' '); out(", code ");
            if (x_code(u) < 0) out("timeout"); else outn(x_code(u), 0, ' ');
            out(")\n"); continue; }
        human(u->bytes); out("  "); out(u->name); outc('\n');
        for (int p = 0; p < u->nparts; p++) {
            out("  usb"); outn(drives - 1, 0, ' '); outc('p'); outn(p + 1, 0, ' '); out("  "); human(u->part_bytes[p]); outc('\n');
        }
    }
}
static void c_lsblk(Args *a) { (void)a; drives = 0; pci_scan(disk_lines); if (!drives) out("no USB drives found\n"); }
static void c_lspci(Args *a) { (void)a; pci_scan(pci_line); }
static void c_lsusb(Args *a) { (void)a; pci_scan(usb_lines); }
/* processes */
static void c_ps(Args *a) {
    (void)a;
    out("  PID USER      CPU(s)  NAME\n");
    for (int i = 0; i < NPROC; i++) if (procs[i].state) {
        outn(procs[i].pid, 5, ' '); outc(' '); const char *u = user_name(procs[i].uid); out(u);
        for (int n = slen(u); n < 10; n++) outc(' ');
        outn(procs[i].ticks / 100, 6, ' '); out("  "); out(procs[i].name); outc('\n');
    }
}
static void c_kill(Args *a) {
    if (a->argc < 2) { err("kill", 0, "usage: kill PID..."); return; }
    for (int i = 1; i < a->argc; i++) {
        int pid = atoi_(a->argv[i]), k = 0;
        while (k < NPROC && !(procs[k].state && procs[k].pid == pid)) k++;
        if (k == NPROC) err("kill", a->argv[i], "no such process");
        else if (!k) err("kill", a->argv[i], "cannot kill the shell");
        else if (fs_uid && procs[k].uid != fs_uid) err("kill", a->argv[i], "Operation not permitted");
        else procs[k].state = 0;
    }
}
static void c_spin(Args *a) { (void)a; err("spin", 0, "run it in the background: spin &"); }
static void c_date(Args *a) {
    (void)a; EfiTime t;
    if (arch_time(&t)) { err("date", 0, "clock unavailable"); return; }
    outn(t.year, 4, '0'); outc('-'); outn(t.month, 2, '0'); outc('-'); outn(t.day, 2, '0'); outc(' ');
    outn(t.hour, 2, '0'); outc(':'); outn(t.min, 2, '0'); outc(':'); outn(t.sec, 2, '0'); outc('\n');
}
static void c_uptime(Args *a) {
    uint64_t s = (arch_ticks() - start) / B->tsc_per_ms / 1000;
    if (F('p')) out("up "); else out(" up ");
    outn(s / 3600, 0, ' '); out("h "); outn(s / 60 % 60, 0, ' '); out("m "); outn(s % 60, 0, ' '); out("s\n");
}
static void amount(Args *a, uint64_t pages) {
    uint64_t v = pages * 4096;
    if (F('h')) human(v); else outn(F('b') ? v : F('m') ? v >> 20 : v >> 10, 12, ' ');
    outc(' ');
}
static void c_free(Args *a) {
    out("       total        used        free\n");
    amount(a, pages_total()); amount(a, pages_total() - pages_free()); amount(a, pages_free()); outc('\n');
}
/* take pages, fill them, check them, give them back */
static void c_memtest(Args *a) {
    int mib = a->argc > 1 ? atoi_(a->argv[1]) : 16;
    if (mib < 1 || (uint64_t)mib * 256 > pages_free()) { err("memtest", 0, "size out of range"); return; }
    uint64_t *head = 0, count = 0, bad = 0;
    for (; count < (uint64_t)mib * 256; count++) {
        uint64_t *p = page_alloc(); if (!p) break;
        p[0] = (uint64_t)head; head = p;
        for (int i = 1; i < 512; i++) p[i] = (uint64_t)&p[i] ^ 0x5a5a5a5a5a5a5a5aull;
    }
    while (head) {
        uint64_t *p = head; head = (uint64_t *)p[0];
        for (int i = 1; i < 512; i++) bad += p[i] != ((uint64_t)&p[i] ^ 0x5a5a5a5a5a5a5a5aull);
        page_free(p);
    }
    outn(count / 256, 0, ' '); out(" MiB tested, "); outn(bad, 0, ' '); out(" errors\n");
    if (bad) status = 1;
}
static void c_lscpu(Args *a) { (void)a; char n[49]; arch_cpu_name(n); out("Architecture: x86_64\nModel name:   "); out(n); outc('\n'); }
static void c_sleep(Args *a) {
    uint64_t ms = (a->argc > 1 ? atoi_(a->argv[1]) : 0) * 1000ull, t0 = arch_ticks();
    while (arch_ticks() - t0 < ms * B->tsc_per_ms) if (arch_getchar() == 3) break;
}
static void hist_line(int n, const char *l) { outn(n, 5, ' '); out("  "); out(l); outc('\n'); }
static void c_history(Args *a) { if (F('c')) history_clear(); else history_print(hist_line); }
static void c_screensaver(Args *a) {
    const char *what = a->argc > 1 ? a->argv[1] : "";
    if (a->argc == 1) { screensaver(); return; }
    if (a->argc == 2 && eq(what, "on")) saver_on = 1;
    else if (a->argc == 2 && eq(what, "off")) saver_on = 0;
    else if (a->argc == 3 && eq(what, "lock") && (eq(a->argv[2], "on") || eq(a->argv[2], "off"))) saver_lock = eq(a->argv[2], "on");
    else if (a->argc == 3 && eq(what, "time")) {        /* 5 or 5m = minutes, 30s = seconds */
        const char *t = a->argv[2]; int n = 0;
        while (*t >= '0' && *t <= '9' && n < 100000) n = n * 10 + *t++ - '0';
        int secs = eq(t, "s") ? n : (!*t || eq(t, "m")) ? n * 60 : 0;
        if (secs < 5 || secs > 86400) { err("screensaver", a->argv[2], "use 5s up to 24 hours, like 30s or 5"); return; }
        saver_secs = secs; saver_on = 1;
    } else if (!(a->argc == 2 && eq(what, "status"))) {
        err("screensaver", 0, "usage: screensaver [on|off|status|time N[s|m]|lock on|off]"); return;
    }
    out("automatic screensaver: "); out(saver_on ? "on, after " : "off (delay ");
    if (saver_secs % 60) { outn(saver_secs, 0, ' '); outc('s'); } else { outn(saver_secs / 60, 0, ' '); outc('m'); }
    out(saver_on ? "\n" : ")\n");
    out("lock when it ends: "); out(saver_lock ? "on\n" : "off\n");
    if (saver_lock && !users[me].has_pw) out("(set a password with passwd, or it cannot lock)\n");
}
static void c_clear(Args *a) { (void)a; con_clear(); }
static int store(Args *a) {
    int r = save_store(F('f'));
    if (r == SAVE_OK) return 1;
    if (r == SAVE_NODRIVE) { err("sync", 0, "no nekuro drive found; nothing saved"); return 2; }
    err("sync", 0, r == SAVE_OTHER ? "the drive holds a save this session never loaded; -f overwrites it"
                                   : "could not write to the drive");
    return 0;
}
static void c_sync(Args *a) { if (store(a) == 1) out("saved\n"); }
/* save first; if writing fails, stay on unless -f */
static void c_reboot(Args *a) { if (!store(a) && !F('f')) { out("not rebooting; reboot -f skips saving\n"); return; } arch_reset(0); }
static void c_poweroff(Args *a) {
    if (!store(a) && !F('f')) { out("not powering off; poweroff -f skips saving\n"); return; }
    arch_reset(2); err("poweroff", 0, "failed; hold the power button"); }
static void c_shutdown(Args *a) { if (F('r')) c_reboot(a); else c_poweroff(a); }
static void c_crash(Args *a) { (void)a; if (fs_uid) err("crash", 0, "Permission denied (try sudo)"); else arch_crash(); }
static void c_true(Args *a) { (void)a; }
static void c_false(Args *a) { (void)a; status = 1; }
static void c_help(Args *a);
static int before(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return (uint8_t)*a < (uint8_t)*b; }
static void c_which(Args *a);

typedef struct { const char *name, *flags, *usage; void (*run)(Args *); } Cmd;
static const Cmd cmds[] = {
    {"cat","n","[-n] [FILE...]  show files",c_cat}, {"cd","","[DIR|-]  change directory",c_cd},
    {"clear","","clear the screen",c_clear}, {"cp","rRn","[-rn] SRC... DEST  copy",c_cp},
    {"crash","","test the panic screen",c_crash}, {"date","","show the clock",c_date},
    {"df","h","[-h]  free disk space",c_df}, {"du","shb","[-shb] [PATH]  size of a tree",c_du},
    {"echo","n","[-n] TEXT  print text",c_echo}, {"false","","fail",c_false},
    {"find","","[PATH] [-name NAME]  search",c_find}, {"free","bkmh","[-bkmh]  show RAM",c_free},
    {"grep","invc","[-invc] TEXT [FILE]  search lines",c_grep}, {"head","n","[-n N] [FILE]  first lines",c_head},
    {"help","","[COMMAND]  this list",c_help}, {"history","c","[-c]  recent commands",c_history},
    {"hostname","","[NAME]  show or set",c_hostname}, {"ls","lahR1dF","[-lahR1dF] [PATH...]  list",c_ls},
    {"lscpu","","show the processor",c_lscpu}, {"man","","COMMAND  show help",c_help},
    {"chmod","","MODE FILE...  change permissions",c_chmod}, {"chown","","USER FILE...  change owner",c_chown},
    {"exit","","leave su",c_exit}, {"id","","[USER]  user id",c_id}, {"kill","","PID...  stop a process",c_kill},
    {"passwd","","[USER]  set a password",c_passwd}, {"ps","","list processes",c_ps},
    {"spin","","spin &  busy test process",c_spin}, {"su","","[USER]  switch user",c_su},
    {"useradd","","NAME  add a user",c_useradd}, {"userdel","r","[-r] NAME  remove a user",c_userdel},
    {"users","","list accounts",c_users}, {"sudo","","COMMAND  run as root",c_true},
    {"edit","","FILE  text editor (^S save, ^X exit)",c_edit}, {"logout","","end the session and log in again",c_logout}, {"lock","","lock the screen",c_lock},
    {"lspci","","list PCI devices",c_lspci}, {"ifconfig","","[renew]  network settings",c_ifconfig}, {"ping","c","[-c N] HOST  test a connection",c_ping},
    {"lsusb","","list USB devices",c_lsusb}, {"lsblk","","list drives and partitions",c_lsblk},
    {"screensaver","","[on|off|status|time N[s|m]|lock on|off]  no option starts it",c_screensaver},
    {"sync","f","[-f]  save files and accounts to the drive",c_sync},
    {"memtest","","[MiB]  test free memory",c_memtest},
    {"mkdir","p","[-p] DIR...  make directories",c_mkdir}, {"mv","fn","[-fn] SRC... DEST  move or rename",c_mv},
    {"note","","FILE [TEXT]  show or set a file note",c_note}, {"poweroff","f","[-f]  save and turn off",c_poweroff},
    {"pwd","","current directory",c_pwd}, {"reboot","f","[-f]  save and restart",c_reboot},
    {"rm","rRf","[-rf] PATH...  remove",c_rm}, {"rmdir","","DIR...  remove empty directories",c_rmdir},
    {"seq","","[FIRST] LAST  count",c_seq}, {"shutdown","hrf","[-h|-r] now",c_shutdown},
    {"sleep","","SECONDS  wait",c_sleep}, {"sort","ru","[-ru] [FILE]  sort lines",c_sort},
    {"stat","","PATH...  file details",c_stat}, {"tail","n","[-n N] [FILE]  last lines",c_tail},
    {"touch","c","[-c] FILE...  create or update",c_touch}, {"tree","","[DIR]  draw the tree",c_tree},
    {"true","","succeed",c_true}, {"uname","asnrmo","[-asnrmo]  system name",c_uname},
    {"uniq","c","[-c] [FILE]  drop repeated lines",c_uniq}, {"uptime","p","[-p]  time since boot",c_uptime},
    {"wc","lwc","[-lwc] [FILE]  count",c_wc}, {"which","","COMMAND  is it built in?",c_which},
    {"whoami","","current user",c_whoami},
};
#define NCMD ((int)(sizeof cmds / sizeof *cmds))
static const Cmd *find_cmd(const char *n) { for (int i = 0; i < NCMD; i++) if (eq(cmds[i].name, n)) return &cmds[i]; return 0; }
static void usage(const Cmd *c) { out(c->name); outc(' '); out(c->usage); outc('\n'); }
static void c_help(Args *a) {
    if (a->argc > 1) { const Cmd *c = find_cmd(a->argv[1]); if (c) usage(c); else err("help", a->argv[1], "no such command"); return; }
    const char *prev = "";
    for (int i = 0; i < NCMD; i++) {            /* alphabetical */
        const char *best = 0;
        for (int j = 0; j < NCMD; j++)
            if (before(prev, cmds[j].name) && (!best || before(cmds[j].name, best))) best = cmds[j].name;
        out(best); prev = best;
        for (int n = slen(best); n < 10; n++) outc(' ');
        if ((i + 1) % 6 == 0) outc('\n');
    }
    out("\n\nUse 'help COMMAND' or 'COMMAND --help' for options.\nRedirect with > and >>, pipe with |, chain with ; && ||\nWildcards: * and ?\n");
}
static void c_which(Args *a) {
    for (int i = 1; i < a->argc; i++) if (find_cmd(a->argv[i])) { out(a->argv[i]); out(": shell built-in\n"); } else status = 1;
}

/* ---- parsing: quotes, flags, > >> | ; ---- */
static char words[8192];
/* add the files matching a word; 0 = no match, -1 = too many */
static int expand(const char *word, char **argv, int *argc, int *w) {
    int cut = slen(word); while (cut && word[cut - 1] != '/') cut--;
    char dpath[LINE]; scopy(dpath, word, cut + 1);
    int dir = cut ? fs_lookup(cwd, dpath) : cwd;
    if (dir < 0 || ino[dir].type != 2 || !fs_can(dir, 4)) return 0;
    int list[NINO], c = children(dir, list), hits = 0;
    for (int i = 0; i < c; i++) {
        const char *n = ino[list[i]].name;
        if ((n[0] == '.' && word[cut] != '.') || !match(word + cut, n)) continue;
        if (*argc >= MAXA - 1 || *w + cut + slen(n) + 1 > (int)sizeof words - 1024) return -1;
        argv[(*argc)++] = words + *w;
        for (int k = 0; k < cut; k++) words[(*w)++] = word[k];
        for (int k = 0; n[k]; k++) words[(*w)++] = n[k];
        words[(*w)++] = 0; hits++;
    }
    return hits;
}
static void run_one(int argc, char **argv);
static void run_root(int argc, char **argv) {
    if (argc < 2) { err("sudo", 0, "usage: sudo COMMAND"); return; }
    if (fs_uid && !users[me].admin) { err("sudo", user, "not an admin"); return; }
    if (fs_uid && !ask_password(me)) { err("sudo", 0, "wrong password"); return; }
    if (eq(argv[1], "exit") || eq(argv[1], "logout") || eq(argv[1], "sudo")) { err("sudo", argv[1], "run it without sudo"); return; }
    if (eq(argv[1], "su")) {        /* the new identity must outlive this command */
        int d = depth, old = fs_uid; fs_uid = 0; run_one(argc - 1, argv + 1); if (depth == d) fs_uid = old; return;
    }
    int old = fs_uid; fs_uid = 0; run_one(argc - 1, argv + 1); fs_uid = old;
}
static void run_one(int argc, char **argv) {
    if (eq(argv[0], "sudo") && argc > 1 && !eq(argv[1], "--help")) { run_root(argc, argv); return; }
    Args args, *a = &args;
    memset(a, 0, sizeof *a);
    const Cmd *c = find_cmd(argv[0]);
    if (!c) { err(argv[0], 0, "command not found"); status = 127; return; }
    a->argv[a->argc++] = argv[0];
    int no_more = 0;
    for (int i = 1; i < argc; i++) {
        char *s = argv[i];
        if (!no_more && eq(s, "--help")) { usage(c); return; }
        if (!no_more && eq(s, "--")) { no_more = 1; continue; }
        if (!no_more && eq(c->name, "find") && eq(s, "-name") && i + 1 < argc) { a->name_pat = argv[++i]; continue; }
        if (!no_more && s[0] == '-' && s[1] && !eq(c->name, "note") && !(eq(c->name, "echo") && !eq(s, "-n"))) {
            /* head -5 and tail -n 5 */
            if ((c->run == c_head || c->run == c_tail) && s[1] >= '0' && s[1] <= '9') { F('n') = 1; a->n = atoi_(s + 1); continue; }
            for (char *f = s + 1; *f; f++) {
                const char *ok = c->flags; while (*ok && *ok != *f) ok++;
                if (!*ok) { err(c->name, s, "invalid option"); return; }
                F(*f & 127) = 1;
                if (*f == 'n' && (c->run == c_head || c->run == c_tail)) {
                    const char *v = f[1] ? f + 1 : i + 1 < argc ? argv[++i] : "10"; a->n = atoi_(v); break;
                }
            }
            continue;
        }
        a->argv[a->argc++] = s;
    }
    c->run(a);
}
static void run_line(const char *line) {
    const char *p = line; in_len = 0;
    int skip = 0;
    while (*p) {
        char *argv[MAXA]; int argc = 0, w = 0, append = 0, want_file = 0; char *target = 0, sep = 0;
        while (*p && !sep) {
            if (*p == ' ') { p++; continue; }
            if ((*p == '&' || *p == '|') && p[1] == *p) { sep = *p == '&' ? 'A' : 'O'; p += 2; break; }
            if (*p == ';' || *p == '|' || *p == '&') { sep = *p++; break; }
            if (*p == '>') { p++; append = *p == '>'; if (append) p++; want_file = 1; continue; }
            char *word = words + w; int quoted = 0, had_quote = 0;
            while (*p && (quoted || (*p != ' ' && *p != ';' && *p != '|' && *p != '>' && *p != '&'))) {
                if ((*p == '"' || *p == '\'') && (!quoted || quoted == *p)) { quoted = quoted ? 0 : *p; had_quote = 1; p++; continue; }
                if (*p == '~' && words + w == word && !quoted && (!p[1] || p[1] == '/' || p[1] == ' ')) {
                    char h[64]; fs_path(home, h); for (char *s = h; *s; s++) words[w++] = *s; p++; continue;
                }
                words[w++] = *p++;
            }
            words[w++] = 0;
            if (want_file) { target = word; want_file = 0; }
            else {
                int glob = 0; for (char *q = word; *q; q++) glob |= *q == '*' || *q == '?';
                int hits = 0;
                if (glob && !had_quote) {
                    int mark = w; hits = expand(word, argv, &argc, &mark); w = mark;
                }
                if (hits < 0 || (!hits && argc >= MAXA - 1)) { err("sh", 0, "too many arguments"); return; }
                if (!hits) argv[argc++] = word;
            }
        }
        if (want_file) { err("sh", 0, "syntax error near '>'"); return; }
        if (skip) {                 /* left out by && or ||; status is kept */
            skip = (sep == 'A' && status) || (sep == 'O' && !status) || sep == '|';
            in_len = 0; continue;
        }
        capturing = target || sep == '|'; out_len = 0; status = 0;
        if (sep == '&') {
            capturing = 0;
            int spin = argc == 1 && eq(argv[0], "spin"), nap = argc == 2 && eq(argv[0], "sleep") && atoi_(argv[1]) > 0;
            if (target || !(spin || nap)) { err("sh", 0, "only 'sleep N' and 'spin' can run in the background yet"); return; }
            int pid = proc_start(argv[0], nap ? atoi_(argv[1]) * 1000ull : 0, fs_uid);
            if (pid < 0) err("sh", 0, "too many processes"); else { outc('['); outn(pid, 0, ' '); out("]\n"); }
            continue;
        }
        if (argc) run_one(argc, argv);
        if (logged_out) { logged_out = 0; return; }     /* nothing else runs as the new user */
        capturing = 0;
        if (target) {
            int n = fs_lookup(cwd, target);
            if (n < 0) n = fs_create(cwd, target, 1);
            if (n < 0 || ino[n].type != 1 || !fs_can(n, 2)) err("sh", target, "cannot write (permission?)");
            else {
                int old = append ? fs_read(n, file_buf, CAP) : 0;
                if (old + out_len > CAP) err("sh", target, "file too large");
                else { memcpy(file_buf + old, buf_out, out_len); if (fs_write(n, file_buf, old + out_len)) err("sh", target, "no space left"); }
            }
            out_len = 0;
        }
        skip = (sep == 'A' && status) || (sep == 'O' && !status);
        if (sep == '|') { memcpy(buf_in, buf_out, out_len); in_len = out_len; } else in_len = 0;
    }
}
void print_prompt(void) {
    con_fresh_line();               /* output may not end with a newline */
    load_host();
    char p[256]; fs_path(cwd, p);
    char h[64]; fs_path(home, h);
    int hl = slen(h), k = 0; while (k < hl && p[k] == h[k]) k++;
    con_color(GREY(0x90)); con_print(user);
    con_color(GREY(0x60)); con_putc('@');
    con_color(GREY(0xb0)); con_print(host);
    con_color(GREY(0x60)); con_putc(':');
    con_color(GREY(0xc0));
    if (home && k == hl && (!p[hl] || p[hl] == '/')) { con_putc('~'); con_print(p + hl); } else con_print(p);
    con_color(GREY(0x78)); con_print(fs_uid ? "$ " : "# ");
    con_color(WHITE);
}
/* Tab: command names for the first word, file names afterwards */
int complete(const char *line, int pos, char *add) {
    add[0] = 0;
    int start_ = pos; while (start_ && line[start_ - 1] != ' ') start_--;
    int first = 1; for (int i = 0; i < start_; i++) if (line[i] != ' ') first = 0;
    char word[LINE]; scopy(word, line + start_, pos - start_ + 1);
    int slash = slen(word); while (slash && word[slash - 1] != '/') slash--;
    const char *stem = word + slash; int sl = slen(stem);
    int dir = cwd;
    if (slash) {
        char d[LINE]; scopy(d, word, slash + 1);
        if (d[0] == '~') { dir = d[1] == '/' && d[2] ? fs_lookup(home, d + 2) : home; }
        else dir = fs_lookup(cwd, d);
        first = 0;
    }
    if (!first && (dir < 0 || !fs_can(dir, 4))) return 0;
    static const char *m[NINO]; static char isdir[NINO]; int c = 0;
    for (int i = first ? 0 : 1; i < (first ? NCMD : NINO); i++) {
        const char *n = first ? cmds[i].name : ino[i].name;
        if (!first && (!ino[i].type || ino[i].parent != dir || (n[0] == '.' && stem[0] != '.'))) continue;
        int j = 0; while (j < sl && n[j] == stem[j]) j++;
        if (j == sl) { m[c] = n; isdir[c++] = !first && ino[i].type == 2; }
    }
    if (!c) return 0;
    int common = slen(m[0]);
    for (int i = 1; i < c; i++) { int j = 0; while (j < common && m[i][j] == m[0][j]) j++; common = j; }
    int n = 0; for (int j = sl; j < common && n < 60; j++) add[n++] = m[0][j];
    if (c == 1) add[n++] = isdir[0] ? '/' : ' ';
    add[n] = 0;
    if (n) return 0;
    for (int i = 0; i < c; i++) { con_print(m[i]); if (isdir[i]) con_putc('/'); con_print("  "); }
    con_putc('\n');
    return 1;
}
static void seed(const char *path, const char *text, const char *note) {
    if (put_file(path, text, slen(text))) return;
    scopy(ino[fs_lookup(0, path)].note, note, sizeof ino[0].note);
}
/* what gets saved: the file system, accounts and settings */
typedef struct { uint32_t magic, fs_len; int nusers, next_uid, saver_on, saver_secs; User users[NUSER]; } State;
uint32_t state_pack(uint8_t *out_, uint32_t max) {
    static State s; uint32_t n; void *fs = fs_image(&n);
    if (sizeof s + n > max) return 0;
    s = (State){ 0x4e4b5331, n, nusers, next_uid, saver_on | saver_lock << 1, saver_secs, {{{0}}} };
    memcpy(s.users, users, sizeof users);
    memcpy(out_, &s, sizeof s); memcpy(out_ + sizeof s, fs, n);
    return sizeof s + n;
}
int state_unpack(const uint8_t *in, uint32_t len) {
    static State s; uint32_t n; void *fs = fs_image(&n);
    if (len != sizeof s + n) return 0;
    memcpy(&s, in, sizeof s);
    if (s.magic != 0x4e4b5331 || s.fs_len != n || s.nusers < 1 || s.nusers > NUSER) return 0;
    memcpy(users, s.users, sizeof users); nusers = s.nusers; next_uid = s.next_uid;
    saver_on = s.saver_on & 1; saver_lock = s.saver_on >> 1 & 1; saver_secs = s.saver_secs;
    memcpy(fs, in + sizeof s, n);
    return 1;
}
/* bring back a saved system and log in */
static void restore(void) {
    int r = save_load();
    if (r == SAVE_BAD || r == SAVE_IO) con_print("Warning: saved data could not be loaded; starting fresh.\n\n");
    if (r != SAVE_OK) return;
    login(0);
    seed("/etc/os-release", "NAME=Nekuro\nID=nekuro\nVERSION=" VERSION "\n", "which system this is");
}
void shell_run(void) {
    static char line[LINE];
    start = arch_ticks();
    fs_format();
    const char *dirs[] = { "/etc", "/home", "/mnt", "/root", "/tmp", "/usr", "/var", "/var/log" };
    for (int i = 0; i < 8; i++) fs_create(0, dirs[i], 2);
    ino[fs_lookup(0, "/root")].mode = 0700;
    ino[fs_lookup(0, "/tmp")].mode = 01777;
    scopy(users[0].name, "root", 24); users[0].admin = 1; nusers = 1;
    add_user("user", 1000, 1);
    save_users();
    seed("/etc/hostname", "nekuro\n", "name of this machine");
    become(1);
    seed("/etc/os-release", "NAME=Nekuro\nID=nekuro\nVERSION=" VERSION "\n", "which system this is");
    restore();
    con_print("Welcome to Nekuro!\nType help for commands.\n\n");
    cwd = oldcwd = home;
    for (;;) {
        print_prompt();
        read_line(line);
        run_line(line);
    }
}
