#!/usr/bin/env python3
# CP/M Disk Wrangler - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
# torch_check.py <image> <outdir>: an independent reader of Torch CP/N discs, written from the format notes alone
# (not from this program's code). Extracts every file into <outdir>/<user>/<name in lower case>, and checks the disc:
# every index chain sound, no sector used twice, the allocation map marking exactly the sectors in use (and the first
# two tracks), the record flags. Prints "ok" or the problems; exit status 1 on problems.
#
# The notes: 80 cylinders x 2 sides x 10 x 256 bytes, the image cylinder by cylinder (cyl 0 side 0, cyl 0 side 1, ...).
# A sector address is a 16-bit word: cylinder (11 bits), side (1 bit), sector (4 bits). The directory is cylinder 0
# side 0 sectors 0-9 and side 1 sectors 0-5: 16-byte entries, little-endian words - bytes 0-1 the address of the
# file's L2 or L3 index sector (bit 15 set: L2), bytes 2-3 the highest record number, byte 4 the user, bytes 5-12
# the name and 13-15 the extension (7 bits each; bit 7 attributes). Side 1 sectors 6-7: the allocation map, 256
# words. What the real discs showed besides (and this reader assumes): an L3 sector lists data sectors, an L2
# lists L3 sectors; data pointers carry 0x4000 / 0x8000 for the first / second 128-byte record; map word
# (cyl * 2 + side), bit (sector); empty entries are all zero; words 160-255 FC00 or
# FFFF; an entry with address FFFF is a deleted file (its
# sectors free in the map; noted, not extracted).
#
# torch_check.py <image> <outdir> --undeleted <before> (series undelete): <image> is <before> with deleted files
# restored. Besides the checks above: only the directory and the map changed; each changed entry was a deleted one
# (FFFF) and now names an index sector, its record count and attribute bits the same; that index sector is, by this
# reader's own search, the only free sector of <before> that leads (as an L3, or an L2 past 128 data sectors) to a
# whole file of that record count over free sectors, no other deleted entry has that record count, and the map
# gained exactly the sectors it reaches. Prints "undeleted: USER:NAME from index sector (c, h, s)" for each.
#
# torch_check.py <image> <outdir> --map <map.json> (series map-cpm): also every sector of `cpmdw map --json` against
# this reader's own: the directory (D), the map (M), side 1 sectors 8-9 (B, the formatter's), each file's index and
# data sectors (#, owner "USER:NAME"), sectors the map frees (. blank, o holding data, by its own look at the bytes)
# and those it holds that no file reaches (!). A deleted file's data (x) may only be where the map is free, owned by
# a deleted file whose label names deleted entries of this directory, and only as many sectors as their records need.
import json, os, sys

img = open(sys.argv[1], 'rb').read()
out = sys.argv[2]
mapjson = sys.argv[4] if len(sys.argv) > 4 and sys.argv[3] == '--map' else None
before = open(sys.argv[4], 'rb').read() if len(sys.argv) > 4 and sys.argv[3] == '--undeleted' else None
problems = []
notes = []
deleted = {}                                # "USER:NAME" -> records

def sector(cyl, side, sec):
    o = ((cyl * 2 + side) * 10 + sec) * 256
    return img[o:o + 256]

def addr(w):
    w &= 0x3FFF
    return (w >> 5, (w >> 4) & 1, w & 15)

def words(b):
    return [b[i] | b[i + 1] << 8 for i in range(0, len(b), 2)]

directory = b''.join(sector(0, 0, s) for s in range(10)) + b''.join(sector(0, 1, s) for s in range(6))
used = {}
for s in range(10): used[(0, 0, s)] = 'directory'
for s in range(10): used[(0, 1, s)] = 'directory/map'

def claim(a, who):
    if a in used: problems.append(f"{who}: sector {a} is also used by {used[a]}")
    used[a] = who

def ok(a, who, what):
    c, h, s = a
    if c >= 80 or s >= 10: problems.append(f"{who}: {what} {a} is off the disc"); return False
    if c == 0: problems.append(f"{who}: {what} {a} is in the directory cylinder"); return False
    return True

count = 0
for i in range(256):
    e = directory[i * 16:(i + 1) * 16]
    if e == bytes(16): continue
    first = e[0] | e[1] << 8
    high = e[2] | e[3] << 8
    user = e[4]
    name = bytes((c & 0x7F) or 0x20 for c in e[5:13]).decode('latin1').strip()
    ext = bytes((c & 0x7F) or 0x20 for c in e[13:16]).decode('latin1').strip()
    full = name + ('.' + ext if ext else '')
    who = f"{user}:{full}"
    if first == 0xFFFF:                     # a deleted file: its sectors are free
        notes.append(f"{who}: deleted ({high + 1} records)")
        deleted[who] = high + 1
        continue
    if user > 31 or not name or any(ch < ' ' for ch in full):
        problems.append(f"directory entry {i} is not a file entry: {e.hex(' ')}"); continue
    count += 1
    data = b''
    records = high + 1
    top = addr(first)
    if not ok(top, who, "index sector"): continue
    claim(top, who)
    l3s = [top]
    if first & 0x8000:
        l3s = []
        for p in words(sector(*top)):
            if not p: break
            if p & 0xC000: problems.append(f"{who}: an L2 pointer has flag bits")
            a = addr(p)
            if not ok(a, who, "L3 sector"): continue
            claim(a, who)
            l3s.append(a)
    ptrs = []
    for l3 in l3s:
        for p in words(sector(*l3)):
            if not p: break
            ptrs.append(p)
    if len(ptrs) != (records + 1) // 2:
        problems.append(f"{who}: {len(ptrs)} data sectors for {records} records")
    for k, p in enumerate(ptrs):
        want = 0x4000 if k == len(ptrs) - 1 and records % 2 else 0xC000
        if p & 0xC000 != want: problems.append(f"{who}: data pointer {k} has flags {p & 0xC000:04x}, expected {want:04x}")
        a = addr(p)
        if not ok(a, who, "data sector"): continue
        claim(a, who)
        data += sector(*a)
    data = data[:records * 128]
    os.makedirs(os.path.join(out, str(user)), exist_ok=True)
    open(os.path.join(out, str(user), full.lower()), 'wb').write(data)

mapb = sector(0, 1, 6) + sector(0, 1, 7)
mw = words(mapb)
for t in range(256):
    if mw[t] & 0xFC00 != 0xFC00 or (t >= 160 and mw[t] not in (0xFC00, 0xFFFF)):
        problems.append(f"map word {t} is {mw[t]:04x}")
        continue
    if t >= 160: continue
    for s in range(10):
        a = (t >> 1, t & 1, s)
        marked = bool(mw[t] >> s & 1)
        if marked != (a in used):
            problems.append(f"map: sector {a} is {'marked' if marked else 'not marked'} but {'in use' if a in used else 'free'}")

if mapjson:
    r = json.load(open(mapjson))['result']
    want = {}
    for cyl in range(80):
        for side in range(2):
            for s in range(10):
                a = (cyl, side, s)
                if cyl == 0:
                    want[a] = ('D', None) if side == 0 or s < 6 else ('M', None) if s < 8 else ('B', None)
                elif a in used: want[a] = ('#', used[a])
                elif mw[cyl * 2 + side] >> s & 1: want[a] = ('!', None)
                else:
                    b = sector(*a)
                    want[a] = ('.' if b.count(b[:1]) == len(b) else 'o', None)
    seen, xs = set(), {}
    for t in r['tracks']:
        for i, letter in enumerate(t['use']):
            a = (t['cyl'], t['head'], i)
            seen.add(a)
            o = t['owner'][i]
            got = (letter, r['owners'][o]['path'] if o >= 0 else None)
            if letter == 'x' and want.get(a, ('-',))[0] in '.o':
                w = r['owners'][o] if o >= 0 else {}
                names = w.get('label', '').replace(' (deleted)', '').split(' or ')
                if not w.get('deleted') or not all(n in deleted for n in names):
                    problems.append(f"map: sector {a} is a deleted file's, owned by {w}, not a deleted entry here")
                xs.setdefault(o, [0, names])[0] += 1
                continue
            if got != want.get(a, ('-', None)): problems.append(f"map: sector {a} is {got}, expected {want.get(a)}")
    for a in want:
        if a not in seen: problems.append(f"map: sector {a} is missing")
    def sectors(records):                       # data sectors, and the L3 (or the L2 and its L3s) indexing them
        d = (records + 1) // 2
        return d + (1 if d <= 128 else 1 + (d + 127) // 128)
    for o, (n, names) in xs.items():
        need = sum(sectors(deleted[x]) for x in names if x in deleted)
        if n != need: problems.append(f"map: {' or '.join(names)}: {n} sectors shown as deleted, their records need {need}")
    if r['conflicts']: problems.append(f"map: {r['conflicts']} conflicts")
    print(f"map: {len(seen)} sectors, {sum(n for n, _ in xs.values())} of them deleted files' ({len(xs)} owners)")

if before is not None:
    def bsector(a):
        o = ((a[0] * 2 + a[1]) * 10 + a[2]) * 256
        return before[o:o + 256]
    if len(before) != len(img): problems.append("undeleted: the image changed size")
    for k in range(0, len(img), 256):
        c, h, s = k // 256 // 20, k // 256 // 10 % 2, k // 256 % 10
        if img[k:k + 256] != before[k:k + 256] and c != 0:
            problems.append(f"undeleted: sector {(c, h, s)} changed (only the directory and the map may)")
    bdir = b''.join(bsector((0, 0, s)) for s in range(10)) + b''.join(bsector((0, 1, s)) for s in range(6))
    bmap = words(bsector((0, 1, 6)) + bsector((0, 1, 7)))
    # what is free in <before>: not reached by its live files, not marked in its map
    reached = set()
    def chain(rd, first, records):           # (index sectors, data sectors) or None if not a whole sound file
        top = addr(first)
        if top[0] == 0 or top[0] >= 80 or top[2] >= 10: return None
        l3s, idx = [top], [top]
        if first & 0x8000:
            l3s = []
            for p in words(rd(top)):
                if not p: break
                a = addr(p)
                if p & 0xC000 or a[0] == 0 or a[0] >= 80 or a[2] >= 10: return None
                l3s.append(a); idx.append(a)
        ptrs = []
        for l3 in l3s:
            for p in words(rd(l3)):
                if not p: break
                ptrs.append(p)
        if len(ptrs) != (records + 1) // 2: return None
        data = []
        for k, p in enumerate(ptrs):
            want = 0x4000 if k == len(ptrs) - 1 and records % 2 else 0xC000
            a = addr(p)
            if p & 0xC000 != want or a[0] == 0 or a[0] >= 80 or a[2] >= 10: return None
            data.append(a)
        return idx, data
    bdel = {}
    for i in range(256):
        e = bdir[i * 16:(i + 1) * 16]
        first = e[0] | e[1] << 8
        if e == bytes(16): continue
        if first == 0xFFFF: bdel[i] = (e[2] | e[3] << 8) + 1; continue
        c = chain(bsector, first, (e[2] | e[3] << 8) + 1)
        if c: reached.update(c[0] + c[1])
    free = lambda a: a[0] > 0 and a not in reached and not (bmap[a[0] * 2 + a[1]] >> a[2] & 1)
    gained = set()
    for i in range(256):
        e0, e1 = bdir[i * 16:(i + 1) * 16], directory[i * 16:(i + 1) * 16]
        if e0 == e1: continue
        w = e1[0] | e1[1] << 8
        if i not in bdel or w == 0xFFFF:
            problems.append(f"undeleted: directory entry {i} changed and was not a deleted file's"); continue
        records = bdel[i]
        if e1[2:4] != e0[2:4] or any((x ^ y) & 0x80 for x, y in zip(e0[5:16], e1[5:16])):
            problems.append(f"undeleted: entry {i}: record count or attribute bits changed"); continue
        cands = []
        for c in range(1, 80):
            for h in range(2):
                for s in range(10):
                    a = (c, h, s)
                    if not free(a): continue
                    for l2 in (0, 0x8000):
                        if l2 and (records + 1) // 2 <= 128: continue
                        r = chain(bsector, (c << 5 | h << 4 | s) | l2, records)
                        if not r: continue
                        secs = r[0] + r[1]
                        if len(set(secs)) == len(secs) and all(free(x) for x in secs): cands.append(((c << 5 | h << 4 | s) | l2, secs))
        others = sum(1 for j, n in bdel.items() if n == records and j != i)
        if len(cands) != 1 or others:
            problems.append(f"undeleted: entry {i}: {len(cands)} candidate index sectors and {others} other deleted entries of {records} records: it should not have been restored")
            continue
        if w != cands[0][0]: problems.append(f"undeleted: entry {i} names {w:04x}, the candidate is {cands[0][0]:04x}"); continue
        gained.update(cands[0][1])
        name = bytes(x & 0x7F for x in e1[5:13]).decode('latin1').strip()
        ext = bytes(x & 0x7F for x in e1[13:16]).decode('latin1').strip()
        print(f"undeleted: {e1[4]}:{name}{'.' + ext if ext else ''} from index sector {addr(w)}")
    for t in range(160):
        for s in range(10):
            a = (t >> 1, t & 1, s)
            if (mw[t] >> s & 1) != ((bmap[t] >> s & 1) or a in gained):
                problems.append(f"undeleted: map bit for {a} is not as before plus the restored files' sectors")

for n in notes: print('note:', n)
for p in problems[:30]: print(p)
print("ok" if not problems else f"{len(problems)} problems", f"({count} files)")
sys.exit(1 if problems else 0)
