#!/usr/bin/env python3
# CP/M Disk Wrangler - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
# cpm_map_check.py: an independent check of the disc map and of clearing unused space on CP/M discs (series map-cpm).
# Written from the CP/M rules and cpmtools' diskdef keys, sharing no code with the program.
#
#   cpm_map_check.py map IMAGE MAP.json DISKDEF          (MAP.json: `cpmdw map --tracks --json`, a hard disc too)
#       every sector's kind and owner in `cpmdw map --json` against this reader's own: the reserved tracks (B), the
#       directory's blocks (D), each file's blocks (#, owner "USER:NAME"), free blocks (. blank, o holding data: its own
#       look at the bytes), the free blocks a deleted extent (E5 in byte 0, the rest kept) still names, as far as its
#       record count reaches (x, owner "?:NAME"), the rest outside (-).
#   cpm_map_check.py wipe BEFORE AFTER MAP-BEFORE.json DISKDEF FILL [--keep-deleted]
#       what `cpmdw wipe` changed: only sectors the map called free (. o x), and directory entries that were deleted
#       (and their CP/M 3 time stamp slots); every such sector is FILL afterwards; every file reads the same; without
#       --keep-deleted every deleted entry is E5 throughout, with it the directory is unchanged.
#   cpm_map_check.py deleted IMAGE DISKDEF
#       (series undelete) this reader's own list of deleted files, one per line, "NAME yes" or "NAME no": deleted
#       extents put together by name; restorable when their extents run from the first without repeat or gap and every
#       block they name is in the data area, used by no live file and named by no other deleted file. Several deleted
#       one-extent files of one name are each their own.
#   cpm_map_check.py undelete BEFORE AFTER DISKDEF NAME USER NEWNAME [ORIGINAL]
#       what `cpmdw undelete` changed: only the deleted extents of NAME (this reader's restorable file), and in them
#       only byte 0 (now USER) and the name (now NEWNAME, attribute bits kept); every other file reads the same; the
#       restored file reads as ORIGINAL (to its last record, the rest of which may be anything).
#
# DISKDEF: a file holding one cpmtools diskdef (as `cpmdw info --json` gives it). Raw images only, sides alternating
# (cylinder by cylinder); a format with a track 0 of its own shape, separate sides or inverted data is not checked
# (exit status 2). Prints "ok ..." or the problems; exit status 1 on problems.
import json, sys


def diskdef(path):
    d = {}
    for line in open(path):
        w = line.split()
        if len(w) >= 2 and w[0] != 'diskdef':
            d[w[0].lower()] = w[1] if len(w) == 2 else w[1:]
    return d


class Disc:
    # heads: how many sides the map's tracks have (for a raw file whose sides alternate the bytes are the same
    # either way; only the names of the tracks differ: a hard disc of 255 tracks is one side of 255)
    def __init__(self, image, dd, heads=None):
        self.b = open(image, 'rb').read()
        g = lambda k, v: int(dd.get(k, v))
        self.seclen, self.sectrk, self.tracks = g('seclen', 128), g('sectrk', 26), g('tracks', 77)
        for k in ('track0', 'separatesides', 'complement', 'torchcpn'):
            if k in dd and (k == 'track0' or str(dd[k]).lower().startswith('y')):
                print('not checked: %s' % k); sys.exit(2)
        self.heads = heads or self.heads_of(dd)
        if dd.get('sides', 'alt') not in ('alt',) and self.heads > 1:
            print('not checked: sides %s' % dd['sides']); sys.exit(2)
        self.bs, self.maxdir = g('blocksize', 1024), g('maxdir', 64)
        self.boottrk, self.bootsec, self.offset = g('boottrk', 0), g('bootsec', -1), g('offset', 0)
        if str(dd.get('offset', '0')).lower().endswith('trk'):
            self.offset = int(dd['offset'][:-3]) * self.sectrk
        reserved = self.bootsec if self.bootsec >= 0 else self.boottrk * self.sectrk
        self.data_start = self.offset + reserved
        self.dsm = (self.tracks * self.sectrk - reserved) * self.seclen // self.bs - 1
        self.ptr16 = self.dsm > 255 or str(dd.get('ptr16', 'no')).lower().startswith('y')
        self.exm = self.bs // (2048 if self.ptr16 else 1024) - 1
        self.dirblks = g('dirblks', 0) or -(-self.maxdir * 32 // self.bs)
        self.os = dd.get('os', '2.2')
        # the skew table, as cpmtools builds it
        if 'skewtab' in dd:
            t = dd['skewtab'] if isinstance(dd['skewtab'], list) else [dd['skewtab']]
            self.xlat = [int(x) for x in ','.join(t).split(',') if x]
        else:
            skew = g('skew', 0)
            if skew <= 1:
                self.xlat = list(range(self.sectrk))
            else:
                self.xlat, j = [], 0
                for i in range(self.sectrk):
                    while j in self.xlat: j = (j + 1) % self.sectrk
                    self.xlat.append(j)
                    j = (j + skew) % self.sectrk

    @staticmethod
    def heads_of(dd):
        if 'heads' in dd: return int(dd['heads'])
        return 2 if int(dd.get('tracks', 77)) > 86 else 1

    def place(self, lsec):                       # logical sector (absolute) -> (cylinder, head, index by ID)
        t, s = divmod(lsec, self.sectrk)
        return t // self.heads, t % self.heads, self.xlat[s]

    def sector(self, cyl, head, idx):
        o = ((cyl * self.heads + head) * self.sectrk + idx) * self.seclen
        return self.b[o:o + self.seclen]

    def logical(self, off, n):                   # bytes from the start of block 0
        out = b''
        while n > 0:
            lsec, within = divmod(self.data_start * self.seclen + off, self.seclen)
            s = self.sector(*self.place(lsec))[within:within + n]
            out += s; off += len(s); n -= len(s)
        return out

    def block_secs(self, b):                     # the data sectors (absolute logical) block b covers
        first = b * self.bs // self.seclen
        last = ((b + 1) * self.bs - 1) // self.seclen
        return [self.data_start + s for s in range(first, last + 1)]

    def directory(self):
        d = self.logical(0, self.maxdir * 32)
        return [d[i:i + 32] for i in range(0, len(d), 32)]

    def pointers(self, e):
        if self.ptr16: return [e[16 + 2 * k] | e[17 + 2 * k] << 8 for k in range(8)]
        return list(e[16:32])

    def is_file(self, st):
        return st <= 15 or (st <= 31 and self.os != '3')

    @staticmethod
    def name(e):
        n = bytes(c & 0x7F for c in e[1:12])
        base, ext = n[:8].decode('latin-1').rstrip(), n[8:].decode('latin-1').rstrip()
        return base + ('.' + ext if ext else '')

    def files(self):
        """live files: (user, name) -> [(logical extent, entry)]"""
        out = {}
        for i, e in enumerate(self.directory()):
            if not self.is_file(e[0]): continue
            if any((c & 0x7F) < 0x20 for c in e[1:12]) and not any(e[15:32]): continue   # inert: no name, no data
            out.setdefault((e[0], self.name(e)), []).append(((e[14] & 0x3F) * 32 + (e[12] & 0x1F), i))
        for v in out.values(): v.sort()
        return out

    def records(self, e):
        return (e[12] & self.exm) * 128 + min(e[15], 128)

    def read_file(self, ents):
        d = self.directory()
        data = bytearray()
        size = 0
        for ext, i in ents:
            e = d[i]
            base = (ext & ~self.exm) * 16384
            n = self.records(e) * 128
            size = max(size, base + n)
            for k, b in enumerate(self.pointers(e)):
                pos = k * self.bs
                if pos >= n or not b: continue
                chunk = self.logical(b * self.bs, min(self.bs, n - pos))
                if len(data) < base + pos + len(chunk): data.extend(bytes(base + pos + len(chunk) - len(data)))
                data[base + pos:base + pos + len(chunk)] = chunk
        return bytes(data[:size]).ljust(size, b'\0')

    def deleted(self, e):
        if e[0] != 0xE5 or e == b'\xe5' * 32 or e[15] > 0x80: return False
        n = bytes(c & 0x7F for c in e[1:12])
        return all(0x20 <= c < 0x7F for c in n) and n.strip() != b''

    def expected(self):
        """(cyl, head, idx) -> (letter, owner path or None)"""
        want = {}
        reserved_tracks = set()
        for lsec in range(self.offset, self.data_start):
            c, h, i = self.place(lsec)
            if self.bootsec >= 0: want[(c, h, i)] = ('B', None)
            else: reserved_tracks.add((c, h))
        for c, h in reserved_tracks:
            for i in range(self.sectrk): want[(c, h, i)] = ('B', None)
        used = [False] * (self.dsm + 1)
        for b in range(min(self.dirblks, self.dsm + 1)):
            used[b] = True
            for s in self.block_secs(b): want[self.place(s)] = ('D', None)
        d = self.directory()
        for (u, n), ents in self.files().items():
            for _, i in ents:
                for b in self.pointers(d[i]):
                    if self.dirblks <= b <= self.dsm:
                        used[b] = True
                        for s in self.block_secs(b): want[self.place(s)] = ('#', '%d:%s' % (u, n))
        sec_free = {}
        for b in range(self.dsm + 1):
            for s in self.block_secs(b): sec_free[s] = sec_free.get(s, True) and not used[b]
        for s, free in sec_free.items():
            if not free: continue
            data = self.sector(*self.place(s))
            want[self.place(s)] = ('.' if data.count(data[:1]) == len(data) else 'o', None)
        dels = {}
        for i, e in enumerate(d):
            if self.deleted(e): dels.setdefault(self.name(e), []).append(((e[14] & 0x3F) * 32 + (e[12] & 0x1F), i))
        for n, ents in sorted(dels.items()):
            for _, i in sorted(ents):
                e = d[i]
                need = -(-self.records(e) * 128 // self.bs)
                for b in self.pointers(e)[:need]:
                    if self.dirblks <= b <= self.dsm and not used[b]:
                        for s in self.block_secs(b):
                            if sec_free.get(s) and want[self.place(s)][0] != 'x': want[self.place(s)] = ('x', '?:' + n)
        return want


def deleted_files(disc):
    """[(name, [entries], restorable, why)] as this reader decides"""
    d = disc.directory()
    used = [False] * (disc.dsm + 1)
    for b in range(min(disc.dirblks, disc.dsm + 1)): used[b] = True
    for ents in disc.files().values():
        for _, i in ents:
            for b in disc.pointers(d[i]):
                if 0 < b <= disc.dsm: used[b] = True
    groups = {}
    for i, e in enumerate(d):
        if disc.deleted(e): groups.setdefault(disc.name(e), []).append(((e[14] & 0x3F) * 32 + (e[12] & 0x1F), i))
    cands = []
    for n, l in sorted(groups.items()):
        l.sort()
        nums = [x // (disc.exm + 1) for x, _ in l]
        if len(set(nums)) != len(nums) and set(nums) == {0}:
            cands += [(n, [i], '') for _, i in l]
        elif len(set(nums)) != len(nums):
            cands.append((n, [i for _, i in l], 'repeated extents'))
        else:
            cands.append((n, [i for _, i in l], '' if nums == list(range(len(nums))) else 'an extent is gone'))
    claims = {}
    for k, (n, ents, _) in enumerate(cands):
        for b in {b for i in ents for b in disc.pointers(d[i]) if b}: claims.setdefault(b, set()).add(k)
    out = []
    for k, (n, ents, why) in enumerate(cands):
        if not why:
            for i in ents:
                for b in disc.pointers(d[i]):
                    if not b: continue
                    if b < disc.dirblks or b > disc.dsm or used[b] or len(claims[b]) > 1: why = 'block %d' % b
        out.append((n, ents, not why, why))
    return out


def list_deleted(image, dd):
    for n, _, ok, why in deleted_files(Disc(image, diskdef(dd))):
        print(n, 'yes' if ok else 'no')
    return 0


def check_undelete(before, after, dd, name, user, newname, original=None):
    d = diskdef(dd)
    a, b = Disc(before, d), Disc(after, d)
    bad = []
    mine = [x for x in deleted_files(a) if x[0] == name.upper()]
    if len(mine) != 1 or not mine[0][2]:
        print('%s: this reader finds %d deleted files of that name, restorable: %s' % (name, len(mine), [x[2] for x in mine]))
        return 1
    ents = set(mine[0][1])
    if len(a.b) != len(b.b): bad.append('the image changed size')
    da, db = a.directory(), b.directory()
    dir_bytes = a.dirblks * a.bs
    for k in range(0, len(a.b), a.seclen):
        if a.b[k:k + a.seclen] == b.b[k:k + a.seclen]: continue
        lsec = None
        for s in range(dir_bytes // a.seclen):
            c, h, i = a.place(a.data_start + s)
            if ((c * a.heads + h) * a.sectrk + i) * a.seclen == k: lsec = s
        if lsec is None: bad.append('byte %d: a sector outside the directory changed' % k)
    n11 = (newname.split('.')[0].upper().ljust(8) + (newname.split('.')[1].upper() if '.' in newname else '').ljust(3)).encode('latin-1')
    for i in range(len(da)):
        if da[i] == db[i]: continue
        if i not in ents: bad.append('directory entry %d changed and is not one of %s\'s' % (i, name)); continue
        want = bytes([user]) + bytes((da[i][1 + k] & 0x80) | n11[k] for k in range(11)) + da[i][12:]
        if db[i] != want: bad.append('entry %d: %s, expected %s' % (i, db[i].hex(), want.hex()))
    for i in ents:
        if da[i] == db[i]: bad.append('entry %d did not change' % i)
    fa, fb = a.files(), b.files()
    key = (user, Disc.name(bytes([0]) + n11))
    if set(fb) != set(fa) | {key}: bad.append('the files after: %s' % sorted(set(fb) ^ set(fa)))
    for k in fa:
        if k in fb and a.read_file(fa[k]) != b.read_file(fb[k]): bad.append('%d:%s reads differently' % k)
    if original and key in fb:
        want, got = open(original, 'rb').read(), b.read_file(fb[key])
        if got[:len(want)] != want or len(got) != -(-len(want) // 128) * 128:
            bad.append('%d:%s does not read as %s (%d bytes, %d)' % (key + (original, len(got), len(want))))
    if bad:
        print('\n'.join(bad[:20])); print('%d problems' % len(bad)); return 1
    print('ok undelete: %s restored as %d:%s (%d entries)%s' % (name, user, key[1], len(ents), ', reads as the original' if original else ''))
    return 0


def cells(mapjson):
    r = json.load(open(mapjson))['result']
    out = {}
    for t in r['tracks']:
        for i, letter in enumerate(t['use']):
            o = t['owner'][i]
            out[(t['cyl'], t['head'], i)] = (letter, r['owners'][o]['path'] if o >= 0 else None)
    return out, r


def heads_in(r):
    return len({t['head'] for t in r['tracks']})


def check_map(image, mapjson, dd):
    got, r = cells(mapjson)
    disc = Disc(image, diskdef(dd), heads_in(r))
    want = disc.expected()
    bad = []
    for k, g in sorted(got.items()):
        w = want.get(k, ('-', None))
        if g != w: bad.append('cyl %d head %d sector %d: map %s, expected %s' % (k + (g, w)))
    for k in want:
        if k not in got: bad.append('cyl %d head %d sector %d is not on the map' % k)
    if r['conflicts']: bad.append('%d conflicts' % r['conflicts'])
    if bad:
        print('\n'.join(bad[:20])); print('%d of %d sectors differ' % (len(bad), len(got))); return 1
    kinds = {}
    for g in got.values(): kinds[g[0]] = kinds.get(g[0], 0) + 1
    print('ok map: all %d sectors as expected (%s)' % (len(got), ' '.join('%s %d' % kv for kv in sorted(kinds.items()))))
    return 0


def check_wipe(before, after, mapjson, dd, fill, keep):
    d = diskdef(dd)
    got, r = cells(mapjson)
    a, b = Disc(before, d, heads_in(r)), Disc(after, d, heads_in(r))
    bad = []
    if len(a.b) != len(b.b): bad.append('the image changed size')
    dir_secs = {}
    for s in range(a.dirblks * a.bs // a.seclen):
        dir_secs[a.place(a.data_start + s)] = s
    da, db = a.directory(), b.directory()
    stamps = any(da[i][0] == 0x21 for i in range(3, len(da), 4))
    for k, (letter, _) in got.items():
        sa, sb = a.sector(*k), b.sector(*k)
        if letter in '.ox':
            if sb != bytes([fill]) * len(sb): bad.append('cyl %d head %d sector %d: free, but not all %02X after' % (k + (fill,)))
            continue
        if sa == sb: continue
        if k not in dir_secs: bad.append('cyl %d head %d sector %d (%s) changed' % (k + (letter,))); continue
        first = dir_secs[k] * a.seclen // 32
        for i in range(first, first + a.seclen // 32):
            if i >= len(da) or da[i] == db[i]: continue
            ok = a.deleted(da[i]) or da[i][0] == 0xE5
            if stamps and i % 4 == 3 and da[i][0] == 0x21:      # a stamp entry: only the slots of deleted entries
                ok = all(da[i][1 + 10 * j:11 + 10 * j] == db[i][1 + 10 * j:11 + 10 * j] or da[(i & ~3) + j][0] == 0xE5 for j in range(3))
            if not ok or keep: bad.append('directory entry %d changed: %s -> %s' % (i, da[i].hex(), db[i].hex()))
    if not keep:
        left = [i for i, e in enumerate(db) if e[0] == 0xE5 and e != b'\xe5' * 32]
        if left: bad.append('deleted entries left: %s' % left)
    fa, fb = a.files(), b.files()
    if fa.keys() != fb.keys(): bad.append('the files differ: %s' % sorted(set(fa) ^ set(fb)))
    for k in fa:
        if k in fb and a.read_file(fa[k]) != b.read_file(fb[k]): bad.append('%d:%s reads differently' % k)
    if bad:
        print('\n'.join(bad[:20])); print('%d problems' % len(bad)); return 1
    print('ok wipe: only free sectors and deleted entries changed; free sectors %02X; %d files the same' % (fill, len(fa)))
    return 0


if __name__ == '__main__':
    a = sys.argv[1:]
    if a[:1] == ['map'] and len(a) == 4: sys.exit(check_map(*a[1:]))
    if a[:1] == ['wipe'] and len(a) in (6, 7):
        sys.exit(check_wipe(a[1], a[2], a[3], a[4], int(a[5], 16), a[6:] == ['--keep-deleted']))
    if a[:1] == ['deleted'] and len(a) == 3: sys.exit(list_deleted(a[1], a[2]))
    if a[:1] == ['undelete'] and len(a) in (7, 8): sys.exit(check_undelete(a[1], a[2], a[3], a[4], int(a[5]), a[6], *a[7:]))
    print(__doc__ if __doc__ else 'usage: see the head of this file'); sys.exit(2)
