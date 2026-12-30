#!/usr/bin/env python3
"""Read and write the files on a nekuro drive from Linux.

  sudo python3 kurofs.py /dev/sdX ls [PATH]
  sudo python3 kurofs.py /dev/sdX cat PATH
  sudo python3 kurofs.py /dev/sdX get PATH [LOCAL]
  sudo python3 kurofs.py /dev/sdX put LOCAL PATH
  sudo python3 kurofs.py /dev/sdX mkdir PATH
  sudo python3 kurofs.py /dev/sdX rm PATH

DEVICE is the whole drive or an .img file. Use it while nekuro is not running.
"""
import hashlib, os, struct, sys, time, uuid

GUID = uuid.UUID("6e656b75-726f-4673-a001-6b75726f6673").bytes_le
SLOT = 16384 * 512                       # bytes per save slot
NBLK, NINO, BSZ, FMAX, END = 4096, 512, 1024, 256 * 1024, 0xFFFF
INO = struct.Struct("<B47sHHII64sHH")    # type name parent first size mtime note uid mode

def die(msg):
    sys.exit("kurofs: " + msg)

def partition(f):
    f.seek(512); h = f.read(92)
    if h[:8] != b"EFI PART": die("no GPT partition table (give the whole drive, not a partition)")
    table, count, size = struct.unpack_from("<Q", h, 72)[0], *struct.unpack_from("<II", h, 80)
    f.seek(table * 512); raw = f.read(count * size)
    for i in range(count):
        e = raw[i * size:(i + 1) * size]
        if e[:16] == GUID: return struct.unpack_from("<Q", e, 32)[0] * 512
    die("this drive has no nekuro data partition")

class Fs:
    def __init__(self, f):
        self.f, self.base, saves, self.newest = f, partition(f), [], 0
        for i in range(2):
            f.seek(self.base + i * SLOT)
            magic, seq, length, digest = struct.unpack("<8sQQ32s", f.read(56))
            if magic != b"NEKSAVE1" or not 0 < length <= SLOT - 512: continue
            self.newest = max(self.newest, seq)
            f.seek(self.base + i * SLOT + 512); blob = f.read(length)
            if hashlib.sha256(blob).digest() == digest: saves.append((seq, i, blob))
        if not saves: die("nothing saved yet (run sync in nekuro first)")
        _, self.slot, blob = max(saves)
        self.blob = bytearray(blob)
        self.at = self.blob.find(b"KUROFS1\0")   # found by magic, so extra settings don't matter
        if self.at < 0: die("unknown file system version")
        self.chain, self.ino, self.data = self.at + 8, self.at + 8 + 2 * NBLK, self.at + 8 + 2 * NBLK + INO.size * NINO

    def node(self, n):
        v = list(INO.unpack_from(self.blob, self.ino + n * INO.size))
        v[1] = v[1].split(b"\0")[0].decode("ascii", "replace")
        return dict(zip("type name parent first size mtime note uid mode".split(), v))

    def set(self, n, **kw):
        d = {**self.node(n), **kw}
        INO.pack_into(self.blob, self.ino + n * INO.size, d["type"], d["name"].encode("ascii"), d["parent"],
                      d["first"], d["size"], d["mtime"], d["note"], d["uid"], d["mode"])

    def link(self, b):
        return struct.unpack_from("<H", self.blob, self.chain + 2 * b)[0]

    def set_link(self, b, v):
        struct.pack_into("<H", self.blob, self.chain + 2 * b, v)

    def children(self, d):
        return {self.node(i)["name"]: i for i in range(1, NINO) if self.node(i)["type"] and self.node(i)["parent"] == d}

    def find(self, path):
        n = 0
        for part in path.split("/"):
            if part in ("", "."): continue
            n = self.node(n)["parent"] if part == ".." else self.children(n).get(part)
            if n is None: die(path + ": no such file or directory")
        return n

    def read(self, n):
        v, out, b = self.node(n), b"", self.node(n)["first"]
        while b != END and len(out) < v["size"]:
            out += self.blob[self.data + b * BSZ:self.data + (b + 1) * BSZ]; b = self.link(b)
        return bytes(out[:v["size"]])

    def free(self, n):
        b = self.node(n)["first"]
        while b != END:
            nxt = self.link(b); self.set_link(b, 0); b = nxt
        self.set(n, first=END, size=0)

    def stamp(self):
        t = time.localtime()
        return t.tm_mon * 1000000 + t.tm_mday * 10000 + t.tm_hour * 100 + t.tm_min

    def create(self, path, kind):
        head, _, name = path.rstrip("/").rpartition("/")
        d = self.find(head or "/")
        if self.node(d)["type"] != 2: die(head + ": not a directory")
        if not name or name in (".", "..") or len(name) > 46 or not name.isascii(): die("bad name (ASCII, up to 46 characters)")
        if name in self.children(d): return self.children(d)[name]
        for n in range(1, NINO):
            if not self.node(n)["type"]:
                self.set(n, type=kind, name=name, parent=d, first=END, size=0, mtime=self.stamp(), note=b"",
                         uid=self.node(d)["uid"], mode=0o755 if kind == 2 else 0o644)
                return n
        die("no free entries")

    def write(self, n, content):
        if len(content) > FMAX: die("file is larger than 256 KiB")
        self.free(n)
        need = (len(content) + BSZ - 1) // BSZ
        blocks = [b for b in range(1, NBLK) if not self.link(b)][:need]
        if len(blocks) < need: die("drive is full")
        for i, b in enumerate(blocks):
            self.set_link(b, blocks[i + 1] if i + 1 < need else END)
            chunk = content[i * BSZ:(i + 1) * BSZ]
            self.blob[self.data + b * BSZ:self.data + b * BSZ + len(chunk)] = chunk
        self.set(n, first=blocks[0] if blocks else END, size=len(content), mtime=self.stamp())

    def save(self):
        """Write the other slot, header last, so the old save stays valid until the end."""
        off = self.base + (1 - self.slot) * SLOT
        self.f.seek(off + 512); self.f.write(bytes(self.blob)); self.f.flush(); os.fsync(self.f.fileno())
        head = struct.pack("<8sQQ32s", b"NEKSAVE1", self.newest + 1, len(self.blob), hashlib.sha256(self.blob).digest())
        self.f.seek(off); self.f.write(head.ljust(512, b"\0")); self.f.flush(); os.fsync(self.f.fileno())

def main(a):
    if len(a) < 2 or a[1] not in ("ls", "cat", "get", "put", "mkdir", "rm"): sys.exit(__doc__)
    dev, cmd, args = a[0], a[1], a[2:]
    if cmd != "ls" and not args: sys.exit(__doc__)
    with open(dev, "r+b" if cmd in ("put", "mkdir", "rm") else "rb") as f:
        fs = Fs(f)
        if cmd == "ls":
            n = fs.find(args[0] if args else "/")
            items = sorted(fs.children(n).items()) if fs.node(n)["type"] == 2 else [(fs.node(n)["name"], n)]
            for name, i in items:
                v = fs.node(i)
                print(f"{'d' if v['type'] == 2 else '-'} {v['size']:7} {name}{'/' if v['type'] == 2 else ''}")
        elif cmd in ("cat", "get"):
            n = fs.find(args[0])
            if fs.node(n)["type"] != 1: die("not a file")
            if cmd == "cat": sys.stdout.buffer.write(fs.read(n))
            else:
                with open(args[1] if len(args) > 1 else fs.node(n)["name"], "wb") as o: o.write(fs.read(n))
        elif cmd == "put":
            if len(args) != 2: sys.exit(__doc__)
            with open(args[0], "rb") as i: content = i.read()
            path = args[1]
            if path.endswith("/"): path += os.path.basename(args[0])
            n = fs.create(path, 1)
            if fs.node(n)["type"] == 2: n = fs.create(path + "/" + os.path.basename(args[0]), 1)
            fs.write(n, content); fs.save()
        elif cmd == "mkdir":
            fs.create(args[0], 2); fs.save()
        else:
            n = fs.find(args[0])
            if not n or (fs.node(n)["type"] == 2 and fs.children(n)): die("cannot remove / or a directory that is not empty")
            fs.free(n); fs.set(n, type=0); fs.save()

main(sys.argv[1:])
