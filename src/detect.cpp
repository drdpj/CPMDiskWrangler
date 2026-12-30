/*
 * CP/M Disk Wrangler - view and edit CP/M disc images (raw, ImageDisk, CPCEMU DSK, TeleDisk)
 * Copyright (C) 2026 Daniel Jameson
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "cpmfs.h"
#include "detect_p.h"
#include "torchfs.h"

#include <QHash>
#include <QMap>
#include <QSet>
#include <algorithm>

namespace Detect {

namespace {

// The Amstrad PCW / +3 boot sector spec: the first sector of track 0 describes the disc.
bool pcwSpec(const dw::device::Container &img, Cpm::Format *out) {
    QByteArray s;
    if (!img.read(0, 0, 0, &s) || s.size() < 16) return false;
    const unsigned char *b = reinterpret_cast<const unsigned char *>(s.constData());
    if (b[0] != 0 && b[0] != 3) return false;
    int sides = b[1] & 3, tracks = b[2], spt = b[3], psh = b[4], res = b[5], bsh = b[6], dirb = b[7];
    if (sides > 2 || (tracks != 40 && tracks != 80) || spt < 8 || spt > 18 || psh > 3 || res > 5 || bsh < 3 || bsh > 6 ||
        dirb < 1 || dirb > 16)
        return false;
    for (int k = 10; k < 15; ++k) if (b[k] != 0) return false;
    Cpm::Format f;
    f.name = "pcw-spec";
    f.desc = "from the Amstrad boot sector spec";
    f.seclen = 128 << psh;
    f.sectrk = spt;
    f.heads = sides ? 2 : 1;
    f.sides = sides == 2 ? Cpm::SideOrder::OutOut : Cpm::SideOrder::Alt;
    f.tracks = tracks * f.heads;
    f.boottrk = res;
    f.blocksize = 128 << bsh;
    f.maxdir = dirb * f.blocksize / 32;
    f.os = Cpm::Os::V3;
    f.origin = "detected";
    QString e;
    if (!f.derive(&e)) return false;
    *out = f;
    return true;
}

// Whether a raw layout with tracks of their own sizes gives cylinder 0 side 0 the shape this format does, if the format
// has such tracks.
static bool track0Fits(const Cpm::Format &f, const dw::device::RawLayout &l) {
    if (!f.hasOwnTracks() || l.everyTrackAlike()) return true;
    Cpm::SysTracks t;
    const bool own = f.ownTrack(0, 0, &t);
    int n = 0, size = 0;
    l.shapeOf(0, 0, &n, &size);
    return n == (own ? t.sectrk : f.sectrk) && size == (own ? t.seclen : f.seclen);
}

bool physicallyFits(const Cpm::Format &f, const dw::device::Container &img, const dw::device::Shape &sh) {
    if (img.kind() == dw::device::Kind::Raw) {
        const dw::device::RawLayout &l = img.rawLayout();
        if (!track0Fits(f, l)) return false;
        // side after side, every track alike: where side 1 starts was worked out from a format's cylinders, so f has as
        // many. A separate disc on each side only if its track 0 is padded to a full track or, a format that exists with
        // a disc on each side, has no shape of its own (rm-sd).
        if (l.sideBySide && l.heads == 2 && l.everyTrackAlike() &&
            (f.cylinders != l.cyls || (f.separateSides && f.t0sectrk == 0 && !f.twoSidedOk))) return false;
        if (f.separateSides) return f.seclen == l.seclen && f.sectrk == l.sectrk && l.heads == 2 && f.cylinders <= l.cyls;
        return f.seclen == l.seclen && f.sectrk == l.sectrk && f.physHeads == l.heads && f.cylinders <= l.cyls &&
               qint64(f.tracks) * f.sectrk + f.offsetSectors <= qint64(l.cyls) * l.heads * l.sectrk;
    }
    if (f.seclen != sh.seclen || f.sectrk != sh.sectrk) return false;
    if (f.physHeads != sh.heads) return false;
    if (f.offsetSectors) return false;
    return Cpm::cylindersFit(img, sh.cyls, f);        // (those that hold sectors: new files need them)
}

// ------------------------------------------------------------------------------------------- not CP/M at all

// An empty CP/M directory says nothing about the format, so every layout of the right shape reads one on a blank
// disc - and on any disc whose directory area happens to be E5 (an Acorn DFS disc formatted by Acorn's FORM, for
// one). Two checks stop such a disc being read as an empty CP/M disc: the data area must not hold data that no
// directory entry accounts for, and the disc must not carry another filesystem's own structures.

// An Acorn DFS catalogue in the first two 256-byte sectors (the same tests as Acorn Disk Wrangler's, a little
// stricter: unused bits clear, a printable or NUL title, and a standard disc size when there are no files).
bool dfsCatalogue(const QByteArray &b) {
    if (b.size() < 512) return false;
    const unsigned char *s0 = reinterpret_cast<const unsigned char *>(b.constData()), *s1 = s0 + 256;
    int cnt = s1[5];
    if (cnt % 8 || cnt > 31 * 8 || (s1[6] & 0xCC)) return false;
    int sec = (s1[6] & 3) << 8 | s1[7];
    if (sec < 2 || sec > 800 || (cnt == 0 && sec != 400 && sec != 800)) return false;
    for (int k = 0; k < 12; ++k) {
        int c = (k < 8 ? s0[k] : s1[k - 8]) & 0x7F;
        if (c && (c < 0x20 || c > 0x7E)) return false;
    }
    for (int i = 1; i <= cnt / 8; ++i) {
        for (int k = 0; k < 8; ++k) {
            int c = s0[i * 8 + k] & 0x7F;
            if (c < 0x20 || c > 0x7E) return false;
        }
        int hi = s1[i * 8 + 6];
        int start = (hi & 3) << 8 | s1[i * 8 + 7];
        int len = s1[i * 8 + 4] | s1[i * 8 + 5] << 8 | ((hi >> 4) & 3) << 16;
        if (start < 2 || start + (len + 255) / 256 > sec) return false;
    }
    return true;
}

// Another filesystem the disc plainly carries, in words, or empty.
QString foreignFilesystem(const dw::device::Container &img) {
    int seclen = 0;
    QByteArray b = discStart(img, 4096, &seclen);
    auto at = [&](int off, const char *magic) { return b.size() >= off + 4 && b.mid(off, 4) == magic; };
    auto hugo = [&](int off) { return at(off, "Hugo") || at(off, "Nick"); };
    const qint64 size = img.kind() == dw::device::Kind::Raw ? img.rawFileSize() : 0;
    // ADFS old map: the root directory (sector 2, five sectors) starts and ends with Hugo / Nick
    if ((seclen == 0 || seclen == 256) && hugo(0x201) && hugo(0x6FB))
        return "an Acorn ADFS disc (its root directory is where ADFS keeps it)";
    // ADFS new map (D/E floppies): recognised by the root directory's name
    if ((seclen == 0 || seclen == 1024) && (size == 0 || size == 819200 || size == 1638400) && (hugo(0x401) || hugo(0x801)))
        return "an Acorn ADFS D/E disc";
    // PC FAT: a boot record with a BPB, or (DOS 1.x, Acorn DOS Plus 800K) a FAT starting with its media byte
    auto u8 = [&](int i) { return i < b.size() ? quint8(b[i]) : 0; };
    if (b.size() >= 512 && (u8(11) | u8(12) << 8) == 512 && u8(21) >= 0xF0 && u8(13) && !(u8(13) & (u8(13) - 1)))
        return "an MS-DOS (FAT) disc (its first sector holds a FAT boot record)";
    auto fatSig = [&](int off) { int m = u8(off); return (m == 0xF0 || m >= 0xF8) && u8(off + 1) == 0xFF && u8(off + 2) == 0xFF; };
    if (b.size() >= 515 && (fatSig(0) || fatSig(512)))
        return "an MS-DOS (FAT) disc (it starts with a FAT)";
    // Acorn DFS: a catalogue in the first two sectors - unless it is the one Acorn's CP/M writes ($.CPMDISC)
    if ((seclen == 0 || seclen == 256) && dfsCatalogue(b) && !Cpm::isAcornDfsCatalogue(b))
        return "an Acorn DFS disc (a DFS catalogue fills its first two sectors)";
    return QString();
}

} // namespace

QString otherFilesystem(const dw::device::Container &img) { return foreignFilesystem(img); }

// Some Sharp formats (sds400) hold every byte inverted: where a CP/M disc is filled with E5, theirs is filled with 1A. Lots of 1A and
// hardly any E5 means "try it inverted" (a disc of ^Z-padded text has 1A too, but also E5 somewhere).
static bool looksInverted(const dw::device::Container &img) {
    qint64 n1a = 0, ne5 = 0;
    QByteArray s;
    for (int c = 0; c < img.cylinders(); ++c)
        for (int h = 0; h < img.heads(); ++h)
            for (int i = 0; i < img.sectorCount(c, h); ++i) {
                if (!img.read(c, h, i, &s)) continue;
                n1a += s.count(char(0x1A));
                ne5 += s.count(char(0xE5));
            }
    return n1a >= 4096 && n1a > 4 * ne5;
}

// A track of another shape (a boot track on the wrong side, say) that falls inside the data area can't be read as data. At the
// end of the volume it costs nothing; with data after it, the reading breaks the volume in two. The penalty is the share of
// the data that comes after such a track (up to 3 points), which is how outback is told from outout when a disc's odd track
// is cylinder 0, side 1: outback puts it last, outout puts it in the middle.
static double oddTrackPenalty(const dw::device::Container &img, const Cpm::Format &f, QString *note) {
    if (!f.derived || f.separateSides || f.torch || f.sectrk <= 0) return 0;
    const int reserved = f.dataStart / f.sectrk;
    const int dataTracks = f.tracks - reserved;
    if (dataTracks < 4) return 0;
    const Cpm::Numbering numbers = Cpm::numberingOn(img, f);
    double p = 0;
    for (int t = reserved; t < f.tracks; ++t) {
        int c, h, i;
        if (!f.locate(t * f.sectrk, &c, &h, &i)) continue;
        const dw::device::Track *tr = img.track(c, h);
        const auto holdsAll = [&] { return int(tr->secs.size()) == f.sectrk || numbers.heldBy(*tr) == f.sectrk; };
        if (tr && !tr->secs.isEmpty() && tr->secs[0].size == f.seclen && holdsAll()) continue;
        const double after = double(f.tracks - 1 - t) / dataTracks;
        if (after > 0) {
            p += 3.0 * after;
            if (note && note->isEmpty()) *note = QString("a track of another shape (cylinder %1, side %2) falls in the middle of the data, at logical track %3 of %4").arg(c).arg(h).arg(t).arg(f.tracks);
        }
    }
    return qMin(p, 3.0);
}

// A raw file says nothing of how the disc was laid out, and the same bytes read the same as 32 x 128 on one side, 16 x 256
// on two sides or 8 x 512: each gets the same score. This tells them apart by what real discs are like (a drive has 35, 40,
// 77 or 80 tracks a side, and a few sector layouts are common) - less than a point, so it never outweighs the directory.
static double plausibleGeometry(const dw::device::RawLayout &l) {
    if (!l.valid()) return 0;
    double b = 0;
    if (l.cyls == 35 || l.cyls == 40 || l.cyls == 77 || l.cyls == 80) b += 0.5;
    static const int common[][2] = {{128, 26}, {256, 16}, {256, 18}, {256, 10}, {256, 26}, {512, 9}, {512, 10}, {512, 8},
                                    {512, 15}, {512, 18}, {1024, 8}, {1024, 5}};
    for (const auto &c : common) if (l.seclen == c[0] && l.sectrk == c[1]) { b += 0.25; break; }
    return b;
}

// What a reading of a raw image comes to as bytes: layouts with the same signature reach the same bytes in the same order,
// so they give the same files whatever the sectors and sides are called. (Skewed readings are not compared.)
static QString readingSignature(const Candidate &c) {
    const Cpm::Format &f = c.fmt;
    for (int i = 0; i < f.xlat.size(); ++i) if (f.xlat[i] != i) return QString();
    if (c.fromLibrary || c.fmt.torch || !c.raw.everyTrackAlike()) return QString();
    return QString("%1|%2|%3|%4|%5|%6").arg(qint64(f.dataStart) * f.seclen).arg(qint64(f.tracks) * f.sectrk * f.seclen).arg(f.blocksize)
        .arg(f.maxdir).arg(f.physHeads == 2 ? int(f.sides) : 0).arg(c.evidence.isEmpty() ? QString() : c.evidence.first());
}

// ------------------------------------------------------------- detection, stage 1: the physical layouts to try

using dw::device::RawLayout;

static void addLayout(QVector<RawLayout> *layouts, const RawLayout &l) {
    for (const RawLayout &o : std::as_const(*layouts))
        if (o.sameShape(l)) return;
    layouts->append(l);
}

// One side, or two sides (side after side, or cylinder by cylinder), where the size is right for it.
static void addSidedLayouts(QVector<RawLayout> *layouts, RawLayout l, bool oneSideOk, qint64 size) {
    l.heads = 1;
    if (oneSideOk && size == l.bytes()) addLayout(layouts, l);
    l.heads = 2;
    if (size != l.bytes()) return;
    l.sideBySide = true;
    addLayout(layouts, l);
    l.sideBySide = false;
    addLayout(layouts, l);
}

// A format with a track 0, or more system tracks, of their own size: one side, or two sides, each side with its own
// track 0 (a disc with a filesystem per side, or one over both sides), or side 0 only; and as the format says.
static void addOwnTrackLayouts(QVector<RawLayout> *layouts, const Cpm::Format &f, qint64 size) {
    RawLayout l;
    l.seclen = f.seclen; l.sectrk = f.sectrk;
    l.cyls = f.physHeads == 1 ? f.tracks : f.cylinders;
    Cpm::SysTracks t0;
    if (f.ownTrack(0, 0, &t0)) {
        l.t0sectrk = t0.sectrk;
        l.t0seclen = t0.seclen;
        addSidedLayouts(layouts, l, f.physHeads == 1, size);
    }
    if (f.physHeads == 2 && !f.separateSides) {
        if (!f.sysTracks.isEmpty()) addSidedLayouts(layouts, f.rawLayout(), false, size);
        RawLayout side0 = l;
        side0.t0sectrk = side0.t0seclen = 0;
        side0.own.append({0, 0, t0.sectrk, t0.seclen});
        if (t0.sectrk > 0) addSidedLayouts(layouts, side0, false, size);
    }
    // track 0 padded to a full track (cpmdw --track0=padded, and other tools'): every track alike
    l.t0sectrk = l.t0seclen = 0;
    addSidedLayouts(layouts, l, f.physHeads == 1, size);
}

// A format whose tracks are all alike.
static void addEvenLayouts(QVector<RawLayout> *layouts, const Cpm::Format &f, qint64 size) {
    const qint64 full = (qint64(f.tracks) * f.sectrk + f.offsetSectors) * f.seclen;
    const qint64 trackBytes = qint64(f.sectrk) * f.seclen;
    // a disc with a separate filesystem on each side whose tracks are all alike (Research Machines single
    // density, rm-sd): all of side 0, then all of side 1, twice one side's size
    if (f.twoSidedOk && f.physHeads == 1 && !f.offsetSectors && size == 2 * full) {
        RawLayout d;
        d.seclen = f.seclen; d.sectrk = f.sectrk; d.heads = 2; d.cyls = f.cylinders; d.sideBySide = true;
        addLayout(layouts, d);
    }
    const bool fits = size == full || (size < full && size % trackBytes == 0 && size > qint64(f.dataStart + 4) * f.seclen &&
                                       size * 10 >= full * 6);
    if (!fits) return;
    RawLayout l;
    l.seclen = f.seclen; l.sectrk = f.sectrk; l.heads = f.physHeads;
    l.cyls = int((qint64(f.tracks) * f.sectrk + f.offsetSectors + qint64(f.sectrk) * f.physHeads - 1) / (qint64(f.sectrk) * f.physHeads));
    addLayout(layouts, l);
    // A two-sided disc is sometimes kept as all of side 0, then all of side 1 (some Acorn Z80 discs, for one), so the
    // whole-size image is tried side after side as well (issue #13).
    if (f.physHeads == 2 && !f.offsetSectors && size == full) {
        l.sideBySide = true;
        addLayout(layouts, l);
    }
}

// The common sector sizes and counts, on one side or two.
static void addCommonLayouts(QVector<RawLayout> *layouts, qint64 size) {
    static const int seclens[] = {128, 256, 512, 1024};
    static const int spts[] = {5, 8, 9, 10, 11, 15, 16, 17, 18, 26, 32};
    for (int sl : seclens)
        for (int st : spts)
            for (int h = 1; h <= 2; ++h) {
                const qint64 tb = qint64(sl) * st * h;
                if (size % tb) continue;
                const qint64 cyl = size / tb;
                if (cyl < (h == 2 ? 35 : 30) || cyl > 86) continue;
                RawLayout l;
                l.seclen = sl; l.sectrk = st; l.heads = h; l.cyls = int(cyl);
                addLayout(layouts, l);
            }
}

// A first track of its own, single density (IBM 3740 and 8-inch double density discs, Osborne, Vector Graphic: 26 x 128
// FM; Research Machines: 16 x 128), then the rest in the disc's usual sectors, one side.
static void addShortTrack0Layouts(QVector<RawLayout> *layouts, qint64 size) {
    static const int t0shapes[][2] = {{26, 128}, {16, 128}};
    for (const auto &t0 : t0shapes)
        for (int sl : {256, 512, 1024})
            for (int st : {8, 9, 10, 15, 16, 26}) {
                const qint64 tb = qint64(sl) * st, t0b = qint64(t0[0]) * t0[1];
                if (size <= t0b || (size - t0b) % tb) continue;
                const qint64 cyl = (size - t0b) / tb + 1;
                if (cyl < 30 || cyl > 86) continue;
                RawLayout l;
                l.seclen = sl; l.sectrk = st; l.heads = 1; l.cyls = int(cyl);
                l.t0sectrk = t0[0]; l.t0seclen = t0[1];
                addLayout(layouts, l);
            }
}

// Every layout a raw image of this size may have: the library's formats first, then the common ones.
static QVector<RawLayout> rawLayouts(qint64 size) {
    QVector<RawLayout> layouts;
    for (const Cpm::Format &f : Cpm::library()) {
        if (f.hasOwnTracks() && !f.offsetSectors) addOwnTrackLayouts(&layouts, f, size);
        else addEvenLayouts(&layouts, f, size);
    }
    addCommonLayouts(&layouts, size);
    addShortTrack0Layouts(&layouts, size);
    return layouts;
}

// The layouts with the sides in the order the user gave, if any: the disc has two, so those of one side are left out where
// the size allows it.
static QVector<RawLayout> withSides(const QVector<RawLayout> &layouts, Cpm::RawSides sides) {
    if (sides == Cpm::RawSides::Auto) return layouts;
    QVector<RawLayout> given;
    for (RawLayout l : layouts) {
        if (l.heads != 2) continue;
        l.sideBySide = sides == Cpm::RawSides::Sequential;
        addLayout(&given, l);
    }
    return given.isEmpty() ? layouts : given;
}

// ------------------------------------------------------------- detection, stage 2: the known formats

// Reads a raw image with this layout, its sector IDs from firstId.
static bool useLayout(dw::device::Container &img, RawLayout l, int firstId = 1) {
    QString e;
    l.firstId = firstId;
    return img.setRawLayout(l, &e);
}

// A definition that doesn't say how many sides the disc has, with the other number than it is taken to have. False: it says.
static bool otherSides(const Cpm::Format &f, Cpm::Format *out) {
    if (f.heads != 0 || f.tracks % 2 != 0) return false;
    Cpm::Format o = f;
    o.heads = f.physHeads == 1 ? 2 : 1;
    o.derived = false;
    QString e;
    if (!o.derive(&e)) return false;
    *out = o;
    return true;
}

// A raw image read with its sides in the other order than is usual for the format.
static bool ranksBefore(const Candidate &a, const Candidate &b);
static bool unusualSides(const Candidate &c) { return c.raw.heads == 2 && c.raw.sideBySide != c.fmt.rawSideAfterSide(); }

bool evaluateChosen(dw::device::Container &img, const Cpm::Format &f, Candidate *out, QString *err, Cpm::RawSides sides) {
    if (f.physHeads == 1 && Cpm::sidesApart(img)) {              // the side it reads best on
        bool any = false;
        for (int head = 0; head < 2; ++head) {
            const dw::device::Container side = img.oneSide(head);
            if (!Cpm::tracksFit(side, f)) continue;
            Candidate c = evaluate(side, f, true);
            if (c.directory < -1e8 || (any && !ranksBefore(c, *out))) continue;
            c.fmt.fixedHead = head;
            *out = c;
            any = true;
        }
        if (!any) *err = "neither side can be read with this format";
        return any;
    }
    if (img.kind() != dw::device::Kind::Raw) {
        *out = evaluate(img, f, true);
        if (out->directory < -1e8) *err = out->evidence.join("; ");
        return out->directory >= -1e8;
    }
    RawLayout best;
    QString why;
    const auto tryLayouts = [&](const Cpm::Format &g) {
        // the usual layout first (kept when another reads no better), then the ones detection tries for a known format
        QVector<RawLayout> layouts = {Cpm::rawLayoutFor(g, img.rawFileSize())};
        if (g.hasOwnTracks() && !g.offsetSectors) addOwnTrackLayouts(&layouts, g, img.rawFileSize());
        else addEvenLayouts(&layouts, g, img.rawFileSize());
        layouts = withSides(layouts, sides);
        for (const RawLayout &l : std::as_const(layouts)) {
            QString e;
            if (!img.setRawLayout(l, &e)) { if (why.isEmpty()) why = e; continue; }
            const Candidate c = evaluate(img, g, true);
            if (c.directory < -1e8) { if (why.isEmpty()) why = c.evidence.join("; "); continue; }
            if (best.valid() && !ranksBefore(c, *out)) continue;
            *out = c;
            out->sides = sides;
            best = l;
        }
    };
    // a definition that doesn't say how many sides there are is read both ways, or with two when their order is given
    Cpm::Format other;
    const bool eitherWay = otherSides(f, &other);
    if (!eitherWay || sides == Cpm::RawSides::Auto || f.physHeads == 2) tryLayouts(f);
    if (eitherWay && (sides == Cpm::RawSides::Auto || other.physHeads == 2)) tryLayouts(other);
    if (!best.valid()) { *err = why; return false; }
    return img.setRawLayout(best, err);
}

namespace {
// The image as one physical layout reads it: a raw image's layout being tried, or the container's own shape, with every
// sector or (numbers) with only some of them.
struct Attempt {
    Attempt(const dw::device::Container &image, const RawLayout &l, bool given, const Cpm::Numbering &n = Cpm::Numbering())
        : img(image), numbers(n), shape(shapeWith(image, n)),
          raw(image.kind() == dw::device::Kind::Raw), heads(raw ? l.heads : shape.heads),
          cyls(raw ? l.cyls : shape.cyls), seclen(raw ? l.seclen : shape.seclen), sectrk(raw ? l.sectrk : shape.sectrk),
          sideAfterSide(raw && l.sideBySide && l.heads == 2 && l.everyTrackAlike()), sidesGiven(given) {}
    bool fits(const Cpm::Format &f) const { return physicallyFits(f, img, shape); }

    static dw::device::Shape shapeWith(const dw::device::Container &img, const Cpm::Numbering &n) {
        const dw::device::Shape sh = img.shape();
        Cpm::Format f;
        f.seclen = sh.seclen;
        f.sectrk = n.known() ? n.count : sh.sectrk;
        f.secbase = n.firstOn(0);
        return Cpm::shapeFor(img, f);
    }

    const dw::device::Container &img;
    const Cpm::Numbering numbers;
    const dw::device::Shape shape;
    const bool raw;
    const int heads, cyls, seclen, sectrk;
    // a raw file read side after side, every track alike (addEvenLayouts): only the known formats are tried on it
    // unless the user says that is its order (sidesGiven)
    const bool sideAfterSide, sidesGiven;
};
} // namespace

static void noteSideAfterSide(const Attempt &a, Candidate *c) {
    if (a.sideAfterSide) c->evidence << "the image file holds all of side 0, then all of side 1";
}

// Whether track 0 of both sides has the shape this format gives it.
static bool track0OnBothSides(const dw::device::Container &img, const Cpm::Format &f) {
    const dw::device::Track *t0 = img.track(0, 0), *t1 = img.track(0, 1);
    return t0 && t1 && t0->secs.size() == f.t0sectrk && t1->secs.size() == f.t0sectrk && t0->secs[0].size == f.t0seclen &&
           (t0->mode < 0 || (t0->mode <= 2) == f.t0fm);
}

// What speaks for or against a separate disc on each side: whether side 1 reads as one too, and track 0's shape.
static void scoreSeparateSides(Candidate *c, const Candidate &side1, const Cpm::Format &lib, const dw::device::Container &img) {
    c->fromLibrary = true;
    c->evidence << "a known format (" + lib.origin + "), a separate disc on each side";
    if (!readsAsNonsense(side1)) {
        if (side1.files > 0) ++c->agrees;                        // (an empty side says nothing)
        c->side1 = qMax(0, side1.score());
        c->evidence << QString("side 1: %1 files, %2").arg(side1.files).arg(side1.badEntries ? "with nonsense entries" : "a sensible directory");
    } else {
        --c->agrees;
        c->evidence << "side 1 doesn't read as a disc of this format";
    }
    if (lib.t0sectrk > 0 && track0OnBothSides(img, lib)) {
        ++c->agrees;
        c->evidence << QString("track 0 of each side is %1 x %2, as this format's is").arg(lib.t0sectrk).arg(lib.t0seclen);
    }
}

// A single-sided format on a two-sided disc: perhaps a separate disc on each side.
static void trySeparateSides(const Attempt &a, const Cpm::Format &lib, QVector<Candidate> *all) {
    // (side after side with every track alike: only one whose track 0 is padded to a full track, or one that
    // exists with a disc on each side and has no track 0 of its own: rm-sd)
    if (a.sideAfterSide && lib.t0sectrk <= 0 && !lib.twoSidedOk) return;
    if (lib.physHeads != 1 || a.heads != 2) return;
    Cpm::Format s = lib;
    s.separateSides = true;
    s.heads = 2;
    QString e;
    if (!s.derive(&e) || !a.fits(s)) return;
    Candidate c = evaluate(a.img, s, true);
    if (c.directory <= -1e8) return;
    Cpm::Format s1 = c.fmt;
    s1.fixedHead = 1;
    s1.derived = false;
    scoreSeparateSides(&c, evaluate(a.img, s1, true), lib, a.img);
    all->append(c);
}

// A library format as this disc could have it: a definition that doesn't say how many sides is tried both ways.
static bool fitToDisc(const Attempt &a, Cpm::Format *f) {
    if (a.fits(*f)) return true;
    return otherSides(*f, f) && a.fits(*f);
}

static void tryKnownFormats(const Attempt &a, QVector<Candidate> *all) {
    for (const Cpm::Format &lib : Cpm::library()) {
        trySeparateSides(a, lib, all);
        Cpm::Format f = lib;
        if (!fitToDisc(a, &f)) continue;
        Candidate c = evaluate(a.img, f, true);
        if (c.directory < -1e8) continue;
        scoreKnownFormat(&c, f, a.img);
        noteSideAfterSide(a, &c);
        all->append(c);
    }
}

static void tryBootSectorSpec(const Attempt &a, QVector<Candidate> *all) {
    Cpm::Format spec;
    if (!pcwSpec(a.img, &spec) || !a.fits(spec)) return;
    Candidate c = evaluate(a.img, spec, true);
    if (c.directory <= -1e8) return;
    c.described = true;
    c.evidence << "described by the Amstrad boot sector spec";
    all->append(c);
}

// The format the user chose for this image before.
static void tryRememberedFormat(const Attempt &a, const Cpm::Format &f, QVector<Candidate> *all) {
    if (!a.fits(f)) return;
    Candidate c = evaluate(a.img, f, true);
    if (c.directory <= -1e8) return;
    c.remembered = true;
    c.evidence << "the format chosen for this image before";
    noteSideAfterSide(a, &c);
    all->append(c);
}

// ------------------------------------------------------------- detection, stage 3: the search
//
// Reserved tracks x skew x side order (each a "locator": where the directory would start), then block size x directory size.

static QVector<Cpm::SideOrder> ordersToTry(const Attempt &a) {
    // none side after side: in side order outout that is the same bytes as alt cylinder by cylinder, and the
    // other orders are no layout a disc was ever kept in
    if (a.sideAfterSide && !a.sidesGiven) return {};
    if (a.heads != 2) return {Cpm::SideOrder::Alt};
    return {Cpm::SideOrder::Alt, Cpm::SideOrder::OutBack, Cpm::SideOrder::OutOut, Cpm::SideOrder::AltRev};
}

static QVector<int> skewsToTry(int sectrk) {
    QVector<int> skews = {1};
    if (sectrk <= 32)                         // hard disc tracks (and their images) are never skewed
        for (int s = 2; s < sectrk; ++s) skews << s;
    return skews;
}

// A format that only says where the directory is.
static Cpm::Format directoryLocator(const Attempt &a, Cpm::SideOrder order, bool complement, int boot, int skew) {
    Cpm::Format f;
    f.complement = complement;
    f.name = "detected";
    f.origin = "detected";
    f.seclen = a.seclen; f.sectrk = a.sectrk; f.tracks = a.cyls * a.heads; f.heads = a.heads;
    f.sides = order; f.boottrk = boot; f.skew = skew;
    f.blocksize = 16384; f.maxdir = 32;
    if (a.numbers.firstOn(0) != 1) f.secbase = a.numbers.firstOn(0);       // (1 needs no saying; -1 is the default)
    return f;
}

// Nothing but blank entries and junk at the start: not a directory under this locator.
static bool startsWithJunk(const QByteArray &dir) {
    int firstBad = -1, filesSeen = 0;
    const QVector<EInfo> start = classifyAll(dir.left(16 * 32));
    for (int i = 0; i < start.size(); ++i) {
        if (start[i].k == KBad && firstBad < 0) firstBad = i;
        if (start[i].k == KFile) filesSeen++;
    }
    return firstBad == 0 && filesSeen == 0;
}

// Every block size and directory size for the directory dir, found by the locator base, scored on its entries alone.
static void scoreDirectorySizes(const Cpm::Format &base, const QByteArray &dir, const RawLayout &layout, QVector<Candidate> *found) {
    static const int blss[] = {1024, 2048, 4096, 8192, 16384};
    const QVector<EInfo> ent = classifyAll(dir);
    // directory sizes that fill whole blocks (DRM+1 = blocks * BLS / 32), as real formats do
    for (int bls : blss)
        for (int nb = 1; nb <= 16; nb = nb < 4 ? nb + 1 : nb * 2) {
            const int md = nb * bls / 32;
            if (md * 32 > dir.size() || md > 2048) break;
            Cpm::Format f = base;
            f.blocksize = bls;
            f.maxdir = md;
            QString e;
            if (!f.derive(&e)) continue;
            DirScore d = scoreDir(f, ent);
            if (d.fileEntries == 0 && d.labels == 0) {
                // an empty directory: keep only the plain readings (no skew); everything fits
                if (base.skew != 1 || d.bad) continue;
                d.score = -2;
            }
            Candidate c;
            c.fmt = f;
            c.directory = d.score;
            c.raw = layout;
            found->append(c);
        }
}

// What one locator finds.
static void searchFrom(const Attempt &a, Cpm::Format base, const RawLayout &layout, QVector<Candidate> *found) {
    QString e;
    if (!base.derive(&e)) return;
    const qint64 dataBytes = qint64(base.tracks - base.boottrk) * base.sectrk * base.seclen;
    const int window = int(qMin<qint64>(2048 * 32, dataBytes / 4));
    QByteArray dir;
    if (!readLogical(a.img, base, 0, window, &dir) || startsWithJunk(dir)) return;
    scoreDirectorySizes(base, dir, layout, found);
}

// Every layout found by searching, best first, by its directory alone. layout: the raw image's, recorded in each.
static QVector<Candidate> searchLayouts(const Attempt &a, const RawLayout &layout) {
    QVector<Candidate> found;
    const int maxBoot = qMin(6, a.cyls * a.heads / 4);
    const QVector<Cpm::SideOrder> orders = ordersToTry(a);
    const QVector<int> skews = skewsToTry(a.sectrk);
    QVector<bool> complements = {false};
    if (looksInverted(a.img)) complements << true;
    for (Cpm::SideOrder order : orders)
        for (bool complement : std::as_const(complements))
            for (int boot = 0; boot <= maxBoot; ++boot)
                for (int skew : skews) searchFrom(a, directoryLocator(a, order, complement, boot, skew), layout, &found);
    std::sort(found.begin(), found.end(),
              [](const Candidate &x, const Candidate &y) { return x.directory > y.directory; });
    return found;
}

// The best 16 found by searching, and any whose directory reads as well as the last of them, scored on the files too; one
// whose layout a known format has is given its name. (A short directory reads the same with every skew, so there can be
// far more than 16 equals, and only the files can tell which is right.)
static void addBestFound(const Attempt &a, const QVector<Candidate> &found, QVector<Candidate> *all) {
    for (int i = 0; i < found.size() && (i < 16 || found[i].directory == found[15].directory); ++i) {
        Candidate c = evaluate(a.img, found[i].fmt, true);
        const Cpm::Format *known = libraryMatch(c.fmt, a.shape.firstId, !a.raw);
        if (known && (!a.raw || track0Fits(*known, a.img.rawLayout()))) {
            Cpm::Format named = *known;
            QString e;
            named.derive(&e);
            c.fmt = named;
            if (c.evidence.join(' ').contains("time stamp") && c.fmt.os == Cpm::Os::V22) c.fmt.os = Cpm::Os::V3;
            c.fromLibrary = true;
            c.evidence << "found by searching; the same layout as " + known->name;
        } else {
            c.evidence << "found by searching (not a known format)";
        }
        all->append(c);
    }
}

// ------------------------------------------------------------- detection, stage 4: ranking, one reading per layout

// A reading of a disc whose track 0 has a shape of its own records that shape in its format, as the library's
// track0 formats do (Tools > Disc format's form shows it; Save As gives it back): a raw layout's short track 0 (FM,
// as such tracks are - a raw file can't say), or an ImageDisk or DSK file's own track 0 (its sectors all one size).
// Any reading, a library format's too: amp1's layout read with a single-density track 0 is that disc's. Only when
// track 0 lies in the boot area, where the filesystem never reads.
static void recordOwnTrack0(const dw::device::Container &img, Candidate *c) {
    Cpm::Format &f = c->fmt;
    if (f.torch || f.hasOwnTracks() || f.offsetSectors || f.separateSides || f.boottrk < 1) return;
    int n = 0, len = 0;
    bool fm = true;
    if (img.kind() == dw::device::Kind::Raw) {
        c->raw.shapeOf(0, 0, &n, &len);
        if (n == c->raw.sectrk && len == c->raw.seclen) n = 0;
    } else if (const dw::device::Track *t0 = img.track(0, 0)) {
        const dw::device::Shape sh = Cpm::shapeFor(img, f);
        bool oneSize = !t0->secs.isEmpty();
        for (const auto &x : t0->secs) oneSize = oneSize && x.size == t0->secs[0].size;
        const Cpm::Numbering numbers = Cpm::numberingOn(img, f);
        const int sectors = numbers.covers(*t0) ? numbers.heldBy(*t0) : int(t0->secs.size());
        if (oneSize && (sectors != sh.sectrk || t0->secs[0].size != sh.seclen)) {
            n = t0->secs.size();
            len = t0->secs[0].size;
            fm = t0->mode >= 0 && t0->mode <= 2;
        }
    }
    if (n <= 0) return;
    Cpm::Format g = f;
    g.t0sectrk = n;
    g.t0seclen = len;
    g.t0fm = fm;
    g.derived = false;
    QString e;
    if (g.derive(&e)) f = g;
}

namespace {
// The readings dropEmptyButUsed took out.
struct Dropped {
    int count = 0;
    RawLayout layout;            // the best one's, to describe the disc if nothing is left
};
} // namespace

// Takes out the empty readings of a disc that holds data: not this format (see emptyButUsed). A raw image is left
// with the last layout looked at.
static Dropped dropEmptyButUsed(dw::device::Container &img, QVector<Candidate> *all) {
    const bool raw = img.kind() == dw::device::Kind::Raw;
    auto usedButEmpty = [&](const Candidate &c) {
        if (c.files != 0 || c.remembered || c.directory < -1e8 || c.fmt.torch) return false;   // Torch: its map says
        if (raw && !img.rawLayout().sameShape(c.raw) && !useLayout(img, c.raw)) return false;
        return emptyButUsed(img, c.fmt);
    };
    Dropped dropped;
    double bestScore = -1e9;
    QVector<Candidate> kept;
    for (const Candidate &c : std::as_const(*all)) {
        if (!usedButEmpty(c)) { kept.append(c); continue; }
        if (c.directory > bestScore) { bestScore = c.directory; dropped.layout = c.raw; }
        ++dropped.count;
    }
    *all = kept;
    return dropped;
}

// What tells apart readings that the directory and files score alike.
static void adjustScore(const dw::device::Container &img, Candidate *c) {
    // (a raw image has no shape of its own, and is left with that of the last reading tried)
    const int cyls = img.kind() == dw::device::Kind::Raw ? c->raw.cyls : Cpm::shapeFor(img, c->fmt).cyls;
    c->cylindersOver = qMax(0, cyls - c->fmt.cylinders);
    if (img.kind() == dw::device::Kind::Raw) {
        c->oddness = -plausibleGeometry(c->raw);      // only breaks ties between readings that are the same bytes
        if (c->raw.bytes() > img.rawFileSize()) {
            --c->agrees;
            c->evidence << QString("needs the image to be %1 bytes; it is %2 (padded)").arg(c->raw.bytes()).arg(img.rawFileSize());
        }
    } else {
        QString note;
        c->oddness = oddTrackPenalty(img, c->fmt, &note);
        if (!note.isEmpty()) c->evidence << note;
    }
    if (c->fromLibrary) {
        QStringList same;
        for (const Cpm::Format &l : Cpm::library())
            if (l.name != c->fmt.name && l.sameLayout(c->fmt)) same << l.name;
        if (!same.isEmpty()) c->evidence << "the same layout is also defined as " + same.join(", ");
    }
}

// Whether a gives way to b where they read a disc equally well: both known formats, and b's better vouched for.
static bool yields(const Candidate &a, const Candidate &b) {
    return a.fromLibrary && b.fromLibrary && a.fmt.standing() > b.fmt.standing();
}

static bool ranksBefore(const Candidate &a, const Candidate &b) {
    // what the user, then the disc itself, says it is; what its files look like; and for equals, what the disc agrees
    // with,
    // a format that is known, the usual order of the sides, and the directory
    if (a.remembered != b.remembered) return a.remembered;
    if (a.described != b.described) return a.described;
    if (a.score() != b.score()) return a.score() > b.score();
    if (a.filesFollow != b.filesFollow) return a.filesFollow;
    if (qMin(a.agrees, 0) != qMin(b.agrees, 0)) return a.agrees > b.agrees;      // the disc speaks against one
    if (a.fromLibrary != b.fromLibrary) return a.fromLibrary;
    if (yields(a, b) || yields(b, a)) return yields(b, a);
    if (a.cylindersOver != b.cylindersOver) return a.cylindersOver < b.cylindersOver;     // which has a place for the whole disc
    if (a.agrees != b.agrees) return a.agrees > b.agrees;
    if (unusualSides(a) != unusualSides(b)) return unusualSides(b);
    if (a.directory != b.directory) return a.directory > b.directory;
    if (a.oddness != b.oddness) return a.oddness < b.oddness;
    if (a.fmt.desc.isEmpty() != b.fmt.desc.isEmpty()) return !a.fmt.desc.isEmpty();
    return a.fmt.maxdir < b.fmt.maxdir;
}

static QString layoutInWords(const RawLayout &l) {
    return QString("%1 x %2, %3 cylinder%4, %5").arg(l.sectrk).arg(l.seclen).arg(l.cyls)
        .arg(l.cyls == 1 ? "" : "s", l.heads == 2 ? "two sides" : "one side");
}

bool readsAsNonsense(const Candidate &c) {
    return (c.badEntries > 0 && c.badEntries * 2 >= c.fileEntries) || c.directory < -5;
}

// The best readings, at most keep, one per layout.
static QVector<Candidate> rankReadings(QVector<Candidate> all, bool raw, int keep) {
    std::stable_sort(all.begin(), all.end(), ranksBefore);
    QVector<Candidate> ranked;
    QSet<QString> seen;
    QHash<QString, int> sigRow;
    QHash<QString, QStringList> alsoReads;
    for (const Candidate &c : std::as_const(all)) {
        if (readsAsNonsense(c)) continue;
        const QString k = c.key();
        if (seen.contains(k)) continue;
        seen.insert(k);
        // the same bytes described another way (16 x 256 on two sides, 32 x 128 on one ...): one row, the others in its notes
        const QString sig = raw ? readingSignature(c) : QString();
        if (!sig.isEmpty() && sigRow.contains(sig)) {
            alsoReads[sig] << layoutInWords(c.raw);
            continue;
        }
        if (!sig.isEmpty()) sigRow[sig] = ranked.size();
        ranked.append(c);
        if (ranked.size() >= keep) break;
    }
    for (auto it = alsoReads.constBegin(); it != alsoReads.constEnd(); ++it)
        ranked[sigRow[it.key()]].evidence << "the same bytes also read as: " + it.value().join("; ") + " - a raw file can't say which";
    return ranked;
}

// An empty directory reads the same with any layout, so it says nothing for a definition that nobody has tried: such a reading
// comes last, for the user to choose, and is never the one taken. The names of those, if no other reads the disc, which is then
// left without a reading.
static QStringList suggestionsLast(QVector<Candidate> *ranked) {
    const auto saysSomething = [](const Candidate &c) { return c.files > 0 || !c.fmt.untried || !c.guessed(); };
    if (ranked->isEmpty() || ranked->first().files > 0) return {};
    std::stable_partition(ranked->begin(), ranked->end(), saysSomething);
    if (saysSomething(ranked->first())) return {};
    QStringList names;
    for (const Candidate &c : std::as_const(*ranked)) names << c.fmt.name;
    ranked->clear();
    return names;
}

// Every reading any stage finds, unranked. A raw image is left with the last layout tried.
static QVector<Candidate> findReadings(dw::device::Container &img, const QVector<RawLayout> &layouts, const QString &remembered,
                                       bool sidesGiven) {
    const bool raw = img.kind() == dw::device::Kind::Raw;
    const QVector<Cpm::Format> chosenBefore = remembered.isEmpty() ? QVector<Cpm::Format>() : Cpm::parseDiskdefs(remembered, "remembered", nullptr);
    QVector<Candidate> all;
    for (const RawLayout &layout : layouts) {
        if (raw && !useLayout(img, layout)) continue;
        const auto tryAll = [&](const Attempt &a) {
            if (a.seclen <= 0 || a.sectrk <= 0) return;
            tryKnownFormats(a, &all);
            tryBootSectorSpec(a, &all);
            if (!chosenBefore.isEmpty()) tryRememberedFormat(a, chosenBefore.first(), &all);
            addBestFound(a, searchLayouts(a, raw ? img.rawLayout() : RawLayout()), &all);
        };
        tryAll(Attempt(img, layout, sidesGiven));
        // tracks with sectors too many: read without them too, and what the files hold decides
        const QVector<Cpm::Numbering> within = Cpm::numberingsWithin(img);
        for (const Cpm::Numbering &n : within) tryAll(Attempt(img, layout, sidesGiven, n));
    }
    return all;
}

// ------------------------------------------------------------- detection, stage 5: the report

static QString numbersInWords(const QVector<int> &numbers) {
    QStringList l;
    for (int n : numbers) l << QString::number(n);
    return l.join(", ");
}

// best: the best reading, if there is one: the disc is described as its format sees it.
static QString physicalInWords(const dw::device::Container &img, const Candidate *best) {
    const bool raw = img.kind() == dw::device::Kind::Raw;
    const dw::device::Shape sh = best && !raw ? Cpm::shapeFor(img, best->fmt) : img.shape();
    QString s = QString("%1: %2 cylinder%3, %4 side%5, %6 x %7-byte sectors per track")
                    .arg(dw::device::kindName(img.kind())).arg(sh.cyls).arg(sh.cyls == 1 ? "" : "s").arg(sh.heads)
                    .arg(sh.heads == 1 ? "" : "s").arg(sh.sectrk).arg(sh.seclen);
    if (!raw) s += QString(", sector IDs from %1").arg(sh.firstId);
    const QVector<int> extra = best ? Cpm::sectorsLeftOut(img, best->fmt) : QVector<int>();
    if (!extra.isEmpty()) s += ", without the extra sectors numbered " + numbersInWords(extra);
    if (sh.oddTracks) s += QString(", %1 track%2 of another shape").arg(sh.oddTracks).arg(sh.oddTracks == 1 ? "" : "s");
    if (sh.allHeads > sh.heads) s += QString(" (side %1 has only odd tracks)").arg(sh.allHeads - 1);
    if (sh.badSectors) s += QString(", %1 bad or missing sector%2").arg(sh.badSectors).arg(sh.badSectors == 1 ? "" : "s");
    if (raw) s += QString(" (raw: %1 bytes%2)").arg(img.rawFileSize())
                      .arg(img.rawLayout().sideBySide && sh.heads == 2 ? ", side 0 then side 1" : "");
    return s;
}

static void noReading(Result *res, const QString &why) {
    res->ranked.clear();
    res->confidence = "none";
    res->why = why;
    res->next << Next::ChooseFormat;
}

namespace {
// The readings that score as well as the best: one that reads another directory, and a known format that reads
// the same files. (Not one with the sides of a raw image in the less usual order when the best has the usual one: with few
// files on the disc both can read them, and that is no reason to doubt it.)
struct Rivals {
    const Candidate *other = nullptr, *sameFiles = nullptr;
};
} // namespace

static Rivals findRivals(const QVector<Candidate> &ranked) {
    const Candidate &best = ranked.first();
    Rivals r;
    for (int i = 1; i < ranked.size(); ++i) {
        const Candidate &o = ranked[i];
        if (o.score() != best.score() || o.filesFollow != best.filesFollow || (best.files && !o.files)) continue;
        if (o.agrees < qMin(0, best.agrees)) continue;                   // the disc speaks against it
        if (best.files > 0 && o.cylindersOver > best.cylindersOver) continue;      // (a blank disc's own size may be the drive's)
        if (o.evidence.first() != best.evidence.first()) { if (!r.other) r.other = &o; }
        else if (!r.sameFiles && o.fromLibrary && !yields(o, best) && (unusualSides(best) || !unusualSides(o))) r.sameFiles = &o;
    }
    return r;
}

// block, 0, block, 0, ... in most entries: two-byte pointers read as one-byte ones (the Tatung Einstein's)
static bool hasWidePointers(const Candidate &c) { return c.widePointers > 0 && c.widePointers * 2 >= c.fileEntries; }

static bool isClean(const Candidate &c) {
    // Pointers that don't add up to the records (more than a quarter of the file entries) mean the layout is wrong
    // - block size, pointer width - even when nothing else is: a two-byte-pointer directory read with one-byte
    // pointers lists every file at the right size with half its blocks missing. None of the real discs we test on has one.
    return c.badEntries == 0 && c.badPointers == 0 && c.crossLinks == 0 && c.wrong * 2 < c.files && !hasWidePointers(c);
}

// The best reading has no files: a known format's or the user's choice (report() has refused the others).
static void reportEmptyDisc(const Rivals &rivals, bool badSectors, Result *res) {
    const Candidate &best = res->ranked.first();
    QStringList others;
    for (const Candidate &c : std::as_const(res->ranked))
        if (c.fromLibrary && c.fmt.name != best.fmt.name && !others.contains(c.fmt.name)) others << c.fmt.name;
    res->confidence = "low";
    res->why = "The directory is empty, so the contents can't tell formats apart: " +
               QString(best.fromLibrary ? "the known format " + best.fmt.name + " was chosen from the disc's shape."
                                        : "no known format has this shape.");
    if (!others.isEmpty()) res->why += " It could as well be " + others.join(", ") + ".";
    res->safeToWrite = best.remembered || (best.fromLibrary && !rivals.other && !rivals.sameFiles && !badSectors);
    if (!res->safeToWrite) res->next << Next::ConfirmFormat;
}

// How sure the best reading is, against its rivals.
static void reportConfidence(const Rivals &rivals, Result *res) {
    if (rivals.other) {
        res->confidence = "low";
        res->why = QString("Another layout (%1) reads a different directory and looks as good.")
                       .arg(rivals.other->fmt.name);
    } else if (rivals.sameFiles && !res->ranked.first().remembered) {
        res->confidence = "medium";
        res->why = QString("Other layouts (e.g. %1) list the same files; they differ in how new files would be written.").arg(rivals.sameFiles->fmt.summary());
    } else {
        res->confidence = "high";
        res->why = "No other layout comes close.";
    }
}

// The best reading has files. foreign: another filesystem the disc looks like too, or empty.
static void reportFiles(const Rivals &rivals, bool badSectors, const QString &foreign, Result *res) {
    const Candidate &best = res->ranked.first();
    const bool clean = isClean(best);
    reportConfidence(rivals, res);
    if (!clean) {
        if (res->confidence == "high") res->confidence = "medium";
        res->why += " The best reading still has inconsistencies.";
        res->next << Next::SeeCheck;
    }
    if (hasWidePointers(best)) {
        res->why += " The directory's block pointers look two bytes wide.";
        res->next << Next::TwoBytePointers;
    }
    // Writing needs a known (or confirmed) format that nothing else with a different layout competes with: a layout
    // that lists the same files but would place new files differently (another directory size, say) is a risk too,
    // unless it is only a search result and the known format is the sensible reading.
    res->safeToWrite = clean && !badSectors && !rivals.other &&
                       (best.remembered || (best.fromLibrary && !best.guessed() && !rivals.sameFiles));
    // Anything but a known format, the user's or the disc's own word is a guess, however well it reads. (A known format
    // isn't doubted for files that don't read on: some files' sectors have nothing to do with each other.)
    if (best.guessed()) {
        if (res->confidence == "high") res->confidence = "medium";
        res->why = (best.fmt.untried ? "The layout is that of " + best.fmt.name + ", a definition that hasn't been tried on a real disc"
                                     : QString("Not a known format: this layout was worked out from the disc's contents")) +
                   ", so check that the files look right before relying on it. " + res->why;
        if (best.scrambled()) {
            res->confidence = "low";
            res->why += " Its files don't read on from one sector to the next, so they may be scrambled.";
        }
    }
    if (!foreign.isEmpty() && !best.remembered) {
        res->safeToWrite = false;
        if (res->confidence == "high") res->confidence = "medium";
        res->why += " The disc also looks like " + foreign + ".";
    }
    if (!res->safeToWrite) res->next << Next::ConfirmFormat;
}

// The sector IDs no track has, though the others run on either side of them: a disc numbered 1, 2, 4 ... 9 has lost its
// sector 3 everywhere. Some real formats do skip numbers, so it counts only when the numbers with the gap filled are a
// known format's and the disc has most of them. Empty: none, or the best reading, in f, has all its numbers.
static QVector<int> sectorsMissingEverywhere(const dw::device::Container &img, const Cpm::Format &f) {
    if (img.kind() == dw::device::Kind::Raw || Cpm::numberingOn(img, f).known()) return {};
    const dw::device::Shape sh = img.shape();
    QSet<int> ids;
    for (int c = 0; c < img.cylinders(); ++c)
        for (int h = 0; h < img.heads(); ++h)
            if (const dw::device::Track *t = img.track(c, h))
                for (const auto &s : t->secs) if (s.size == sh.seclen) ids.insert(s.r);
    if (ids.isEmpty()) return {};
    const int lowest = *std::min_element(ids.cbegin(), ids.cend());
    for (const Cpm::Format &l : Cpm::library()) {
        // (the sides aren't compared: a disc on each side of a one-sided format has two)
        if (l.seclen != sh.seclen || !Cpm::cylindersFit(img, img.cylinders(), l)) continue;
        for (int first : {l.secbase < 0 ? 1 : l.secbase, l.secbase < 0 ? lowest : l.secbase}) {
            if (!ids.contains(first) || !ids.contains(first + l.sectrk - 1)) continue;
            QVector<int> missing;
            for (int id = first; id < first + l.sectrk; ++id) if (!ids.contains(id)) missing << id;
            if (!missing.isEmpty() && missing.size() * 2 < l.sectrk) return missing;
        }
    }
    return {};
}

// A disc with the same sector missing from every track: the sectors after it are taken for the ones before, so a layout
// can list the files and still read them wrongly. However well it scores, it isn't sure, nor safe to write with; and
// confirming it is no advice to give.
static void reportMissingSectors(const dw::device::Container &img, Result *res) {
    if (res->ranked.first().remembered) return;
    const QVector<int> missing = sectorsMissingEverywhere(img, res->ranked.first().fmt);
    if (missing.isEmpty()) return;
    res->confidence = "low";
    res->safeToWrite = false;
    res->next.removeAll(Next::ConfirmFormat);
    res->why = QString("Sector%1 %2 %3 missing from every track: the disc is damaged or the image incomplete. "
                       "The files listed may not read correctly.")
                   .arg(missing.size() == 1 ? "" : "s", numbersInWords(missing), missing.size() == 1 ? "is" : "are");
}

// Fills in how sure the ranked readings are, whether the best is safe to write with, why, and what to do about it; takes
// them out if this isn't a CP/M disc after all. emptyDropped: dropEmptyButUsed took some out.
static void report(const dw::device::Container &img, bool emptyDropped, Result *res) {
    // (a Torch CP/N reading has its own structures to go by; its directory could pass for something else's)
    const QString foreign = !res->ranked.isEmpty() && res->ranked.first().fmt.torch ? QString() : foreignFilesystem(img);
    const QString foreignWhy = "This looks like " + foreign + ", not a CP/M disc. (Acorn Disk Wrangler can open it.)";
    if (res->ranked.isEmpty()) {
        noReading(res, !foreign.isEmpty() ? foreignWhy
                       : emptyDropped ? QString("No CP/M files were found: the layouts that fit read an empty directory, but the disc holds data "
                                                "no directory entry accounts for, so it is probably not a CP/M disc (or its directory has been "
                                                "wiped).")
                                      : QString("No layout gives a readable CP/M directory."));
        return;
    }
    const Candidate &best = res->ranked.first();
    // Another filesystem's structures and no CP/M files: not a CP/M disc. With CP/M files as well (unlikely, but a
    // boot sector can resemble a FAT), it is shown but never written until the user confirms the format.
    if (!foreign.isEmpty() && best.files == 0 && !best.remembered) {
        noReading(res, foreignWhy);
        return;
    }
    if (best.files == 0 && !best.fromLibrary && !best.remembered) {
        noReading(res, "No CP/M files were found with any layout, and no known CP/M format has this shape: it may not be a "
                       "CP/M disc.");
        return;
    }
    const Rivals rivals = findRivals(res->ranked);
    const bool badSectors = Cpm::shapeFor(img, best.fmt).badSectors != 0;
    if (best.files == 0) reportEmptyDisc(rivals, badSectors, res);
    else reportFiles(rivals, badSectors, foreign, res);
    reportMissingSectors(img, res);
}

static Result detectWhole(dw::device::Container &img, const QString &remembered, int keep, Cpm::RawSides sides) {
    Result res;
    const bool raw = img.kind() == dw::device::Kind::Raw;
    const dw::device::Container::ReadAhead ahead(&img);      // every layout tried reads much the same sectors again

    const QVector<RawLayout> layouts = raw ? withSides(rawLayouts(img.rawFileSize()), sides) : QVector<RawLayout>{RawLayout()};   // (the container's own)
    if (layouts.isEmpty()) {
        res.physical = QString("raw image of %1 bytes, a size no known format or common geometry has").arg(img.rawFileSize());
        noReading(&res, QString());
        return res;
    }

    QVector<Candidate> all = findReadings(img, layouts, remembered, sides != Cpm::RawSides::Auto);
    const RawLayout lastLayout = raw ? img.rawLayout() : RawLayout();
    for (Candidate &c : all) {
        if (raw && !c.raw.valid()) c.raw = lastLayout;
        c.sides = sides;
        recordOwnTrack0(img, &c);
    }
    const Dropped dropped = dropEmptyButUsed(img, &all);
    if (raw && !img.rawLayout().sameShape(lastLayout)) useLayout(img, lastLayout, lastLayout.firstId);
    for (Candidate &c : all) adjustScore(img, &c);
    scoreSeams(img, &all);
    res.ranked = rankReadings(all, raw, keep);
    const QStringList suggested = suggestionsLast(&res.ranked);

    if (raw && (!res.ranked.isEmpty() || dropped.layout.valid())) {
        const RawLayout l = res.ranked.isEmpty() ? dropped.layout : res.ranked.first().raw;
        useLayout(img, l, l.firstId);
    }
    res.physical = physicalInWords(img, res.ranked.isEmpty() ? nullptr : &res.ranked.first());
    report(img, dropped.count > 0, &res);
    if (res.ranked.isEmpty() && !suggested.isEmpty())
        res.why += " If it is a blank CP/M disc, it has the shape of these, which nobody has tried on a real disc: " + suggested.join(", ") + ".";
    return res;
}

// A disc whose sides are formatted differently: each is looked at as a one-sided disc, and those that read as CP/M are taken.
// The rest is left alone, whatever it is. False if neither does.
static bool detectApart(const dw::device::Container &img, const QString &remembered, int keep, Result *res) {
    Result found[2];
    QVector<int> taken;
    QStringList shapes, names;
    for (int head = 0; head < 2; ++head) {
        dw::device::Container side = img.oneSide(head);
        const dw::device::Shape sh = side.shape();
        shapes << QString("%1 x %2-byte sectors per track on side %3").arg(sh.sectrk).arg(sh.seclen).arg(head);
        found[head] = detectWhole(side, remembered, keep, Cpm::RawSides::Auto);
        for (Candidate &c : found[head].ranked) c.fmt.fixedHead = head;
        const bool reads = !found[head].ranked.isEmpty() && found[head].ranked.first().files > 0;
        if (!reads || found[head].confidence == "low") continue;
        taken << head;
        names << QString("side %1 is %2").arg(head).arg(found[head].ranked.first().fmt.name);
    }
    if (taken.isEmpty()) return false;
    *res = found[taken.first()];
    for (Candidate &c : res->ranked) {
        c.perSide << c.fmt;
        if (taken.size() == 2) c.perSide << found[1].ranked.first().fmt;         // (another choice for side 0 keeps side 1)
    }
    res->physical = QString("%1: %2 cylinders, 2 sides formatted differently, %3")
                        .arg(dw::device::kindName(img.kind())).arg(img.cylinders()).arg(shapes.join(" and "));
    if (taken.size() == 2) {
        const Result &other = found[1];
        res->why = QString("The two sides are separate CP/M discs in different formats: %1. ").arg(names.join(", ")) + res->why;
        if (other.why != found[0].why) res->why += " (Side 1: " + other.why + ")";
        if (other.confidence != "high") res->confidence = other.confidence;
        res->safeToWrite = res->safeToWrite && other.safeToWrite;
        for (Next n : other.next) if (!res->next.contains(n)) res->next << n;
    } else {
        res->why = QString("Only side %1 is used: side %2 is formatted differently and isn't a CP/M disc this program knows, so it is "
                           "left as it is. ").arg(taken.first()).arg(1 - taken.first()) + res->why;
    }
    return true;
}

Result detect(dw::device::Container &img, const QString &remembered, int keep, Cpm::RawSides sides) {
    Result apart;
    return Cpm::sidesApart(img) && detectApart(img, remembered, keep, &apart) ? apart : detectWhole(img, remembered, keep, sides);
}

} // namespace Detect
