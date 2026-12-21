# CP/M Disk Wrangler - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
# rm_ids.py <cpmdw> <work dir> <real two-sided Research Machines .IMD>...
# An independent check (its own ImageDisk reader, no code shared with the program) of the sector IDs of Research
# Machines discs, against real ones (issue #11: side 1 was written with H = 1). For each real disc:
#   1. the real disc itself: every side-1 track has the head byte 0x41 and a head map of zeros (H = 0), as the IDC
#      and RM's FORMAT write it;
#   2. a new disc of its format (cpmdw new --separate-sides, ImageDisk) has the same tracks, each with the same head
#      byte, sector size and set of IDs (C, H, R) as the real one (the order around the track and the data rate are
#      not compared: they belong to the drive the disc was read in);
#   3. the real disc saved as a raw image and back to ImageDisk (cpmdw convert twice) has those IDs again, and every
#      sector holds the real disc's bytes.
# Prints one line per disc; exit status 0 only if every check passed.
import os, re, subprocess, sys


def read_imd(path):
    """{(cyl, head): (head byte, size code, [(C, H, R)...] in recorded order, {R: data or None})}"""
    b = open(path, 'rb').read()
    if not b.startswith(b'IMD '):
        raise ValueError('not an ImageDisk file')
    i = b.index(0x1a) + 1
    tracks = {}
    while i < len(b):
        mode, cyl, head, ns, sz = b[i:i + 5]; i += 5
        rs = list(b[i:i + ns]); i += ns
        cs = list(b[i:i + ns]) if head & 0x80 else [cyl] * ns
        if head & 0x80: i += ns
        hs = list(b[i:i + ns]) if head & 0x40 else [head & 0x3f] * ns
        if head & 0x40: i += ns
        if sz == 0xff:
            sizes = [b[i + 2 * k] | b[i + 2 * k + 1] << 8 for k in range(ns)]; i += 2 * ns
        else:
            sizes = [128 << sz] * ns
        data = {}
        for k in range(ns):
            ty = b[i]; i += 1
            if ty == 0:
                data[rs[k]] = None                       # no data recorded
            elif ty % 2 == 0:
                data[rs[k]] = bytes([b[i]]) * sizes[k]; i += 1
            else:
                data[rs[k]] = b[i:i + sizes[k]]; i += sizes[k]
        tracks[(cyl, head & 0x3f)] = (head, sz, list(zip(cs, hs, rs)), data)
    return tracks


def ids_of(t):
    return {k: (v[0], v[1], sorted(v[2])) for k, v in t.items()}


def run(*args):
    return subprocess.run(args, capture_output=True, text=True, timeout=120)


def main():
    cpmdw, work, discs = sys.argv[1], sys.argv[2], sys.argv[3:]
    os.makedirs(work, exist_ok=True)
    bad = 0
    for real in discs:
        name = os.path.basename(real)
        problems = []
        t = read_imd(real)
        side1 = [k for k in t if k[1] == 1]
        if not side1:
            problems.append('no side 1')
        odd = [k for k in side1 if t[k][0] != 0x41 or any(h != 0 for _, h, _ in t[k][2])]
        if odd:
            problems.append('the real disc: %d side-1 tracks not 0x41 with H = 0' % len(odd))
        info = run(cpmdw, 'info', real)
        m = re.search(r'^format: (\S+)', info.stdout, re.M)
        fmt = m.group(1) if m else None
        if fmt not in ('rm-sd', 'rm-dd', 'rm-qd'):
            problems.append('read as %s, not a Research Machines format' % fmt)
        else:
            new = os.path.join(work, name + '.new.IMD')
            r = run(cpmdw, 'new', new, '--format=' + fmt, '--separate-sides', '--container=imd')
            if r.returncode != 0:
                problems.append('new: ' + r.stderr.strip())
            else:
                a, n = ids_of(t), ids_of(read_imd(new))
                diff = sorted(k for k in set(a) | set(n) if a.get(k) != n.get(k))
                if diff:
                    c, h = diff[0]
                    problems.append('new %s: %d tracks differ, first cylinder %d head %d: real %s, new %s'
                                    % (fmt, len(diff), c, h, a.get(diff[0]), n.get(diff[0])))
            raw, back = os.path.join(work, name + '.img'), os.path.join(work, name + '.back.IMD')
            r1 = run(cpmdw, 'convert', real, raw, '--container=raw', '--format=' + fmt)
            r2 = run(cpmdw, 'convert', raw, back, '--container=imd', '--format=' + fmt) if r1.returncode == 0 else r1
            if r2.returncode != 0:
                problems.append('convert: ' + r2.stderr.strip())
            else:
                bk = read_imd(back)
                a, k2 = ids_of(t), ids_of(bk)
                diff = sorted(k for k in set(a) | set(k2) if a.get(k) != k2.get(k))
                if diff:
                    problems.append('raw and back: %d tracks differ, first %s' % (len(diff), diff[0]))
                lost = [(k, r) for k in t for r, d in t[k][3].items()
                        if d is not None and k in bk and bk[k][3].get(r) != d]
                if lost:
                    problems.append('raw and back: %d sectors hold other bytes, first %s' % (len(lost), lost[0]))
        if problems:
            bad += 1
            print('FAIL %s: %s' % (name, '; '.join(problems)))
        else:
            print('ok   %s: %s, %d tracks; side 1 H = 0 (0x41, head map of zeros) on the real disc, a new one and its raw round trip'
                  % (name, fmt, len(t)))
    sys.exit(1 if bad else 0)


main()
