#!/usr/bin/env python3
"""Checks dumps made by ps5-app-dumper against their checksum lists.

  verify-dumps.py FOLDER [FOLDER ...]        check (nothing is changed)
  verify-dumps.py --make FOLDER [...]        write lists for dumps without one

FOLDER is a dump, or a folder that holds dumps. The list of a dump is
"<dump>.sha256" next to its folder; copy it along with the dump.

Executables that are still encrypted are a problem, also when they match the
list: a backup with them does not run. Fake-signed ones are fine.

A dump without a list only gets a quick check: empty or still encrypted files,
and executables that are cut short. --make takes the files as they are now, so
it can only show what goes wrong after that, in a copy for example.
"""
import argparse, concurrent.futures as cf, hashlib, os, re, struct, sys, time

SELF = (b"\x4f\x15\x3d\x1d", b"\x54\x14\xf5\xee")
NAME = re.compile(r"^(PPSA|CUSA)\d{5}(-(app|patch)0)?(_.*)?$|^[A-Z]{2}\d{4}-(PPSA|CUSA)\d{5}_", re.I)
HEAD = "# ps5-app-dumper SHA-256 list 1"
BLOCK = 4 << 20


def kind(head):
    """"" for a plain file, "fake" for a fake-signed one, "locked" if encrypted."""
    if head[:4] not in SELF:
        return ""
    count = struct.unpack_from("<H", head, 24)[0] if len(head) >= 32 else 0
    if not count or 32 + 32 * count > len(head):
        return "locked"
    return "locked" if any(head[32 + 32 * i] & 2 for i in range(count)) else "fake"


def native(path):
    """Windows gives up on long paths unless they are spelled like this."""
    if os.name != "nt" or path.startswith("\\\\?\\"):
        return path
    path = os.path.abspath(path)
    return "\\\\?\\UNC\\" + path[2:] if path.startswith("\\\\") else "\\\\?\\" + path


def join(root, rel):
    return os.path.join(root, *rel.split("/"))


def walk(root):
    """Every file below root as {relative path: size}."""
    found, todo = {}, [("", root)]
    while todo:
        rel, path = todo.pop()
        with os.scandir(path) as it:
            for e in it:
                r = rel + e.name
                if e.is_dir(follow_symlinks=False):
                    todo.append((r + "/", e.path))
                else:
                    found[r] = e.stat(follow_symlinks=False).st_size
    return found


def read_list(path):
    sums, failed, absent, ended = {}, [], [], None
    with open(path, encoding="utf-8", errors="surrogateescape", newline="\n") as f:
        if f.readline().rstrip("\r\n") != HEAD:
            raise ValueError("not a list of ps5-app-dumper")
        for line in f:
            line = line.rstrip("\r\n")
            if line.startswith("# FAILED "):
                failed.append(line[9:])
            elif line.startswith("# NOT INSTALLED "):
                absent.append(line[16:])
            elif line.startswith("# end "):
                ended = [int(x) for x in line.split()[2:4]]
            elif not line.startswith("#"):
                digest, rel = line[:64], line[66:]
                if not re.fullmatch("[0-9a-f]{64}", digest) or line[64:66] != "  " or not rel:
                    raise ValueError("damaged line: " + line[:80])
                if rel.startswith("/") or ".." in rel.split("/") or "\\" in rel or ":" in rel:
                    raise ValueError("unsafe path: " + rel[:80])
                sums[rel] = digest
    if ended != [len(sums), len(failed)]:
        raise ValueError("the list itself is cut short")
    return sums, failed, absent


class Progress:
    def __init__(self, files, size):
        self.files, self.size, self.n, self.b = files, size, 0, 0
        self.start = self.shown = time.monotonic()
        self.tty = sys.stdout.isatty()

    def add(self, size=0, files=0):
        self.b += size
        self.n += files
        now = time.monotonic()
        if now - self.shown < (0.5 if self.tty else 15):
            return
        self.shown = now
        if not self.size:
            text = "  %d of %d files" % (self.n, self.files)
            print("\r" + text.ljust(90) if self.tty else text, end="" if self.tty else "\n", flush=True)
            return
        speed = self.b / max(now - self.start, 0.001)
        left = (self.size - self.b) / speed if speed else 0
        text = "  %3d%%  %d of %d files  %.1f of %.1f GB  %.0f MB/s  %d:%02d left" % (
            100 * self.b // max(self.size, 1), self.n, self.files, self.b / 1e9, self.size / 1e9,
            speed / 1e6, left // 60, left % 60)
        print("\r" + text.ljust(90) if self.tty else text, end="" if self.tty else "\n", flush=True)

    def done(self):
        if self.tty:
            print("\r" + " " * 90 + "\r", end="", flush=True)


def digest(path, progress=None):
    """(sha256, kind) of a file."""
    h, first = hashlib.sha256(), None
    with open(path, "rb", buffering=0) as f:
        while True:
            block = f.read(BLOCK)
            if not block:
                return h.hexdigest(), first or ""
            if first is None:
                first = kind(block)
            h.update(block)
            if progress:
                progress.add(len(block))


def digest_all(root, files, jobs):
    """{path: (sha256, kind) or an OSError}, with progress shown."""
    out, progress = {}, Progress(len(files), sum(files.values()))
    def one(rel):
        try:
            return rel, digest(join(root, rel), progress)
        except OSError as e:
            return rel, e
    with cf.ThreadPoolExecutor(jobs) as pool:
        try:
            for rel, result in pool.map(one, sorted(files)):
                out[rel] = result
                progress.add(files=1)
        except KeyboardInterrupt:
            pool.shutdown(wait=False, cancel_futures=True)
            raise
    progress.done()
    return out


def cut_short(path, size):
    """An ELF whose own table says it should be longer."""
    with open(path, "rb") as f:
        head = f.read(64)
        if len(head) < 64 or head[:5] != b"\x7fELF\x02":
            return head[:4] == b"\x7fELF"
        off, = struct.unpack_from("<Q", head, 32)
        each, count = struct.unpack_from("<HH", head, 54)
        f.seek(off)
        table = f.read(each * count)
    if each < 56 or len(table) < each * count:
        return True
    return any(sum(struct.unpack_from("<Q", table, i * each + o)[0] for o in (8, 32)) > size
               for i in range(count) if struct.unpack_from("<I", table, i * each)[0] in (1, 2, 0x61000010))


def show(title, items, limit=15):
    items = sorted(items)
    if items:
        print("  %s: %d" % (title, len(items)))
        for x in items[:limit]:
            print("    " + x.encode("utf-8", "replace").decode())
        if len(items) > limit:
            print("    ... and %d more" % (len(items) - limit))


def quick(root, files, jobs):
    empty = [r for r, s in files.items() if not s]
    locked, short, unread = [], [], []
    progress = Progress(len(files), 0)
    def one(item):
        rel, size = item
        try:
            with open(join(root, rel), "rb", buffering=0) as f:
                first = f.read(4096)
            return rel, first, first[:4] == b"\x7fELF" and cut_short(join(root, rel), size)
        except OSError as e:
            return rel, e, False
    with cf.ThreadPoolExecutor(jobs * 4) as pool:
        try:
            for rel, first, cut in pool.map(one, sorted(files.items())):
                if isinstance(first, OSError):
                    unread.append("%s (%s)" % (rel, first.strerror))
                elif kind(first) == "locked":
                    locked.append(rel)
                elif cut:
                    short.append(rel)
                progress.add(files=1)
        except KeyboardInterrupt:
            pool.shutdown(wait=False, cancel_futures=True)
            raise
    progress.done()
    show("EMPTY (some games do have empty files)", empty)
    show("STILL ENCRYPTED, dump this game again", locked)
    show("CUT SHORT", short)
    show("CANNOT BE READ", unread)
    print("  No checksum list: only a quick check was possible, damage inside a file would not show.")
    return not (locked or short or unread)


def check(root, jobs):
    """True: every file is what it should be. None: there is no list."""
    files = walk(root)
    print("  %d files, %.1f GB" % (len(files), sum(files.values()) / 1e9))
    if not os.path.exists(root + ".sha256"):
        return None if quick(root, files, jobs) else False
    try:
        sums, failed, absent = read_list(root + ".sha256")
    except (OSError, ValueError) as e:
        print("  The checksum list cannot be used: %s" % e)
        return False
    got = digest_all(root, {r: files[r] for r in sums if r in files}, jobs)
    differ, unread, signed, locked = [], [], [], []
    for rel, result in got.items():
        if isinstance(result, OSError):
            unread.append("%s (%s)" % (rel, result.strerror))
            continue
        if result[1] == "locked":
            locked.append(rel)
        if result[0] != sums[rel]:
            plain = "decrypted/" + rel      # what the dumper's FSELF conversion keeps
            if result[1] == "fake" and plain in files and digest(join(root, plain))[0] == sums[rel]:
                signed.append(rel)
            else:
                differ.append(rel)
    missing = [r for r in sums if r not in files]
    show("STILL ENCRYPTED, dump this game again", locked)
    show("DIFFERENT", differ)
    show("MISSING", missing)
    show("CANNOT BE READ", unread)
    show("THE DUMPER COULD NOT COPY", failed)
    show("Note, never installed on the PS5 and left out", absent)
    show("Note, fake-signed later and fine underneath", signed)
    show("Note, not in the list and not checked",
         [r for r in files if r not in sums and r not in failed and not r.startswith("decrypted/")])
    return not (locked or differ or missing or unread or failed)


def make(root, jobs):
    name = root + ".sha256"
    if os.path.exists(name):
        print("  Has a list already, left alone.")
        return True
    files = walk(root)
    print("  %d files, %.1f GB" % (len(files), sum(files.values()) / 1e9))
    got = digest_all(root, files, jobs)
    bad = [r for r, x in got.items() if isinstance(x, OSError)]
    if bad:
        show("CANNOT BE READ, no list written", bad)
        return False
    with open(name + ".tmp", "x", encoding="utf-8", errors="surrogateescape", newline="\n") as f:
        f.write(HEAD + "\n# made on a computer from the files as they were\n")
        for rel in sorted(got):
            f.write("%s  %s\n" % (got[rel][0], rel))
        f.write("# end %d 0\n" % len(got))
    os.rename(name + ".tmp", name)
    print("  List written.")
    return True


def dumps_in(path):
    base = os.path.basename(os.path.normpath(path))
    if NAME.match(base) or os.path.exists(os.path.normpath(path) + ".sha256"):
        return [os.path.normpath(path)], []
    names = sorted(os.listdir(path))
    found = [os.path.join(path, n) for n in names
             if os.path.isdir(os.path.join(path, n)) and (NAME.match(n) or n + ".sha256" in names)]
    lone = [n for n in names if n.endswith(".sha256") and not os.path.isdir(os.path.join(path, n[:-7]))]
    return found, lone


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder", nargs="+")
    ap.add_argument("--make", action="store_true", help="write lists for dumps that have none")
    ap.add_argument("--jobs", type=int, default=4, help="files read at the same time (4)")
    a = ap.parse_args()
    good, bad, unsure = [], [], []
    for path in a.folder:
        if not os.path.isdir(native(path)):
            print("Not a folder: " + path)
            bad.append(path)
            continue
        found, lone = dumps_in(native(path))
        if not found:
            print("No dumps in " + path)
            bad.append(path)
        for n in lone:
            print("%s: the list is here, its dump is not" % n)
            bad.append(n[:-7])
        for root in found:
            name = os.path.basename(root)
            print(name, flush=True)
            try:
                ok = make(root, max(1, a.jobs)) if a.make else check(root, max(1, a.jobs))
            except OSError as e:
                print("  STOPPED: %s" % e)
                ok = False
            (good if ok else unsure if ok is None else bad).append(name)
            print("  " + ("OK" if ok else "Nothing wrong found, but not verified" if ok is None else "PROBLEMS") + "\n")
    if a.make:
        print("%d with a list, %d failed" % (len(good), len(bad)))
    else:
        print("%d OK, %d without a list, %d with problems" % (len(good), len(unsure), len(bad)))
    for n in bad:
        print("  PROBLEMS: " + n)
    return 1 if bad else 2 if unsure else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        print("\nStopped, nothing was finished.")
        sys.exit(130)
