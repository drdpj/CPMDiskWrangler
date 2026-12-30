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
#include "cpmformat.h"
#include <diskwrangler/fs/dfs/dfs.h>
#include <diskwrangler/fs/presets.h>

#include <QFile>
#include <QRegularExpression>
#include <QHash>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <climits>

namespace Cpm {

QString sideOrderName(SideOrder s) {
    switch (s) {
    case SideOrder::OutBack: return "outback";
    case SideOrder::OutOut: return "outout";
    case SideOrder::AltRev: return "altrev";
    default: return "alt";
    }
}

QString osName(Os o) {
    switch (o) {
    case Os::V3: return "3";
    case Os::P2dos: return "p2dos";
    case Os::Zsys: return "zsys";
    default: return "2.2";
    }
}

// ----- derive's steps, each checking what it works from. False: why.

static bool powerOfTwo(int n, int least, int most) { return n >= least && n <= most && (n & (n - 1)) == 0; }

static bool checkNumbers(const Format &f, QString *err) {
    if (!powerOfTwo(f.seclen, 128, 8192)) *err = "sector length must be a power of two from 128 to 8192";
    // a hard disc's track can have 256 or more sectors (cpmtools' nc200cf, z80pack-hdb); only a raw image holds one
    else if (f.sectrk < 1 || f.sectrk > 65535) *err = "sectors per track must be 1-65535";
    else if (f.tracks < 1 || f.tracks > 65535) *err = "track count out of range";
    else if (qint64(f.tracks) * f.sectrk > 0x7FFFFFFF) *err = "too many sectors";
    else if (!powerOfTwo(f.blocksize, 1024, 16384)) *err = "block size must be 1K, 2K, 4K, 8K or 16K";
    else if (f.maxdir < 1 || f.maxdir > 8192) *err = "maxdir out of range";
    else return true;
    return false;
}

static bool deriveSides(Format *f, QString *err) {
    // an even track count over 86 means two sides on a floppy, not on a hard disc's layout (only ever a raw image,
    // whose bytes are the same either way)
    const bool looksTwoSided = f->tracks > 86 && f->tracks % 2 == 0 && !f->rawOnly();
    f->physHeads = f->heads > 0 ? f->heads : looksTwoSided ? 2 : 1;
    if (f->separateSides) f->physHeads = 2;
    if (f->physHeads > 2) { *err = "more than two sides"; return false; }
    if (f->physHeads == 1) f->sides = SideOrder::Alt;
    f->cylinders = f->separateSides ? f->tracks : (f->tracks + f->physHeads - 1) / f->physHeads;
    if (f->fixedHead < 0 || f->fixedHead > 1) f->fixedHead = 0;
    return true;
}

// System tracks with shapes of their own: on the disc, each track in one line only, and all in the boot area.
static bool checkSysTracks(const Format &f, int reserved, QString *err) {
    if (f.t0sectrk > 0) {
        *err = "track0 and systrack can't be used together: give track 0 a systrack line too";
        return false;
    }
    if (f.separateSides || f.twoSidedOk) {
        *err = "systrack is for one CP/M disc, not one on each side (use track0)";
        return false;
    }
    QSet<int> seen;
    for (const SysTracks &t : f.sysTracks) {
        if (!powerOfTwo(t.seclen, 128, 8192) || t.sectrk < 1 || t.sectrk > 255) {
            *err = "systrack: bad sector size or count";
            return false;
        }
        if (t.firstCyl < 0 || t.lastCyl < t.firstCyl || t.lastCyl >= f.cylinders || t.side >= f.physHeads) {
            *err = "systrack: the disc has no such track";
            return false;
        }
        for (int c = t.firstCyl; c <= t.lastCyl; ++c)
            for (int h = 0; h < f.physHeads; ++h) {
                if (!t.covers(c, h)) continue;
                if (seen.contains(c * 2 + h)) {
                    *err = QString("systrack: cylinder %1 side %2 is given twice").arg(c).arg(h);
                    return false;
                }
                seen.insert(c * 2 + h);
            }
    }
    for (int t = (f.offsetSectors + reserved) / f.sectrk; t < f.tracks; ++t) {
        int c = 0, h = 0, i = 0;
        if (!f.locate(t * f.sectrk, &c, &h, &i) || !seen.contains(c * 2 + h)) continue;
        *err = QString("systrack: cylinder %1 side %2 isn't in the boot area").arg(c).arg(h);
        return false;
    }
    return true;
}

// The boot area (reserved sectors), and what the layouts with something special in it need.
static bool checkBootArea(const Format &f, int reserved, QString *err) {
    if (reserved < 0 || reserved >= f.tracks * f.sectrk) { *err = "the boot area fills the disc"; return false; }
    if (f.acornDfs && (f.seclen != 256 || reserved < 2 || f.offsetSectors || f.separateSides)) {
        *err = "acorndfs needs 256-byte sectors and a boot area holding track 0's first two sectors";
        return false;
    }
    if (f.torch && (f.seclen != 256 || f.sectrk != 10 || f.tracks != 160 || f.heads != 2 || f.sides != SideOrder::Alt ||
                    reserved || f.offsetSectors || f.separateSides || f.skew > 1 || !f.skewtab.isEmpty() ||
                    f.hasOwnTracks() || f.acornDfs)) {
        *err = "torchcpn needs 2 sides of 80 tracks of 10 x 256 bytes, cylinder by cylinder (sides alt), "
               "with no skew or boot area";
        return false;
    }
    if (!f.sysTracks.isEmpty()) return checkSysTracks(f, reserved, err);
    if (f.t0sectrk <= 0) return true;
    if (reserved < f.sectrk) {
        *err = "a track 0 of its own shape must be in the boot area (boottrk 1 or more)";
        return false;
    }
    if (powerOfTwo(f.t0seclen, 128, 8192) && f.t0sectrk <= 255) return true;
    *err = "track0: bad sector size or count";
    return false;
}

// The data area's blocks, the extent mask and the directory's blocks: the disc parameter block's numbers.
static bool deriveBlocks(Format *f, int reserved, QString *err) {
    const qint64 dataBytes = qint64(f->tracks * f->sectrk - reserved) * f->seclen;
    f->dsm = int(dataBytes / f->blocksize) - 1;
    if (f->dsm < 1 || f->dsm > 65535) { *err = "block count out of range"; return false; }
    if (f->dsmGiven > f->dsm) {
        *err = QString("dsm %1 is past the end of the disc (its data tracks hold blocks 0-%2)")
                   .arg(f->dsmGiven).arg(f->dsm);
        return false;
    }
    if (f->dsmGiven > 0) f->dsm = f->dsmGiven;
    f->ptr16 = f->dsm > 255 || f->ptr16Forced;
    f->ptrsPerEntry = f->ptr16 ? 8 : 16;
    const int ext = f->logicalExtents > 0 ? f->logicalExtents : f->ptrsPerEntry * f->blocksize / 16384;
    if (ext < 1) { *err = "1K blocks with two-byte block pointers is not a valid CP/M layout"; return false; }
    if (qint64(ext) * 16384 > qint64(f->ptrsPerEntry) * f->blocksize) {
        *err = QString("logicalextents %1 is more than a directory entry has blocks for").arg(ext);
        return false;
    }
    f->exm = ext - 1;
    if (f->exm > 15) { *err = "extent mask too large"; return false; }
    f->drm = f->maxdir - 1;
    const int dirBytes = f->maxdir * 32;
    f->dirBlocks = f->dirblks > 0 ? f->dirblks : (dirBytes + f->blocksize - 1) / f->blocksize;
    if (f->dirBlocks > 16 && f->dirblks == 0) { *err = "the directory needs more than 16 blocks"; return false; }
    if (f->dirBlocks >= f->dsm) { *err = "the directory fills the disc"; return false; }
    if (dirBytes > f->dirBlocks * f->blocksize) { *err = "maxdir does not fit in dirblks"; return false; }
    f->secsPerBlock = qMax(1, f->blocksize / f->seclen);
    return true;
}

// The order of the sectors on a track: the table given, or stepping by the skew.
static bool deriveSkew(Format *f, QString *err) {
    f->xlat.clear();
    if (!f->skewtab.isEmpty()) {
        if (f->skewtab.size() != f->sectrk) {
            *err = "the skew table does not have one entry per sector";
            return false;
        }
        QSet<int> seen;
        for (int v : std::as_const(f->skewtab)) {
            if (v < 0 || v >= f->sectrk || seen.contains(v)) {
                *err = "the skew table is not a permutation of 0..sectrk-1";
                return false;
            }
            seen.insert(v);
        }
        f->xlat = f->skewtab;
        return true;
    }
    // cpmtools' algorithm: step by skew, moving on to the next free sector when one is taken
    QVector<bool> used(f->sectrk, false);
    int j = 0;
    for (int i = 0; i < f->sectrk; ++i) {
        while (used[j]) j = (j + 1) % f->sectrk;
        f->xlat.append(j);
        used[j] = true;
        j = (j + qMax(f->skew, 1)) % f->sectrk;
    }
    return true;
}

bool Format::derive(QString *err) {
    derived = false;
    if (!checkNumbers(*this, err) || !deriveSides(this, err)) return false;
    const int reserved = bootsec >= 0 ? bootsec : boottrk * sectrk;
    if (!checkBootArea(*this, reserved, err)) return false;
    dataStart = offsetSectors + reserved;
    derived = deriveBlocks(this, reserved, err) && deriveSkew(this, err);
    return derived;
}

bool Format::locate(int lsec, int *cyl, int *head, int *idx) const {
    if (lsec < 0) return false;
    int t = lsec / sectrk, s = lsec % sectrk;
    int offTracks = offsetSectors / sectrk;
    if (t >= tracks + offTracks + (offsetSectors % sectrk ? 1 : 0)) return false;
    if (separateSides) {
        *cyl = t;
        *head = fixedHead;
    } else if (offsetSectors > 0 || sides == SideOrder::Alt || physHeads == 1) {
        *cyl = t / physHeads;
        *head = physHeads == 1 ? fixedHead : t % physHeads;       // (a one-sided disc may be on side 1: sidesApart)
    } else if (sides == SideOrder::AltRev) {
        *cyl = t / physHeads;
        *head = physHeads - 1 - t % physHeads;
    } else if (sides == SideOrder::OutBack) {
        if (t < cylinders) { *cyl = t; *head = 0; } else { *cyl = 2 * cylinders - 1 - t; *head = 1; }
    } else {
        if (t < cylinders) { *cyl = t; *head = 0; } else { *cyl = t - cylinders; *head = 1; }
    }
    *idx = xlat.isEmpty() ? s : xlat[s];
    return *cyl >= 0;
}

// ------------------------------------------------------------------------------------------- a format on a disc

// Calls each(track) for one side's tracks of sectors of this size.
template <typename Each> static void forTracks(const dw::device::Container &img, int head, int seclen, Each each) {
    for (int c = 0; c < img.cylinders(); ++c) {
        const dw::device::Track *t = img.track(c, head);
        if (t && !t->secs.isEmpty() && t->secs[0].size == seclen) each(*t);
    }
}

int Numbering::heldBy(const dw::device::Track &t) const {
    int n = 0, before = -1;
    for (int i : t.byId) {
        const int id = t.secs[i].r;
        if (id != before && has(t.head, id)) ++n;
        before = id;
    }
    return n;
}

static bool wholeOnMostTracks(const dw::device::Container &img, int head, int seclen, int first, int count) {
    Numbering n;
    n.first = QVector<int>(head + 1, first);
    n.count = count;
    int whole = 0, tracks = 0;
    forTracks(img, head, seclen, [&](const dw::device::Track &t) {
        ++tracks;
        if (n.heldBy(t) == count) ++whole;
    });
    return whole * 2 > tracks;
}

// The number most of a side's tracks start at.
static int usualFirstId(const dw::device::Container &img, int head, int seclen) {
    QMap<int, int> tracksFrom;
    forTracks(img, head, seclen, [&](const dw::device::Track &t) { tracksFrom[t.secs[t.byId.first()].r]++; });
    int best = 0;
    for (auto it = tracksFrom.cbegin(); it != tracksFrom.cend(); ++it)
        if (it.value() > tracksFrom.value(best)) best = it.key();
    return best;
}

// count numbers a track, from the preferred one on the sides where that fits.
static Numbering numbersOf(const dw::device::Container &img, int seclen, int count, int preferred) {
    Numbering n;
    if (img.kind() == dw::device::Kind::Raw || count <= 0) return n;
    n.count = count;
    for (int h = 0; h < img.heads(); ++h) {
        const int usual = usualFirstId(img, h, seclen);
        n.first << (wholeOnMostTracks(img, h, seclen, preferred, count) ? preferred
                    : wholeOnMostTracks(img, h, seclen, usual, count)   ? usual : -1);
    }
    return n;
}

// The number a format's data tracks start at: 1 when its definition doesn't say, as for a new disc.
static int firstIdOf(const Format &f) { return f.dataId >= 0 ? f.dataId : f.secbase >= 0 ? f.secbase : 1; }

Numbering numberingOn(const dw::device::Container &img, const Format &f) {
    return numbersOf(img, f.seclen, f.sectrk, firstIdOf(f));
}

static dw::device::Shape shapeAs(const dw::device::Container &img, int seclen, const Numbering &n) {
    dw::device::Shape sh;
    sh.seclen = seclen;
    sh.sectrk = n.count;
    sh.firstId = INT_MAX;
    for (int c = 0; c < img.cylinders(); ++c)
        for (int h = 0; h < img.heads(); ++h) {
            const dw::device::Track *t = img.track(c, h);
            if (!t || t->secs.isEmpty()) continue;
            sh.allHeads = qMax(sh.allHeads, h + 1);
            const bool ours = t->secs[0].size == seclen && n.covers(*t);
            bool common = ours ? n.heldBy(*t) == n.count : n.firstOn(h) < 0 && t->secs.size() == n.count;
            for (const dw::device::Sector &s : t->secs) {
                if (ours && !n.has(h, s.r)) continue;
                common = common && s.size == seclen;
                if (s.missing || s.crcError) sh.badSectors++;
            }
            if (t->duplicateIds) sh.badSectors++;
            if (!common) { sh.oddTracks++; continue; }
            sh.uniformTracks++;
            sh.firstId = qMin(sh.firstId, ours ? n.firstOn(h) : t->secs[t->byId.first()].r);
            sh.heads = qMax(sh.heads, h + 1);
            sh.cyls = qMax(sh.cyls, c + 1);
        }
    if (sh.firstId == INT_MAX) sh.firstId = 0;
    if (const dw::device::Track *t0 = img.track(0, 0))
        for (int i : t0->byId) if (!n.covers(*t0) || n.has(0, t0->secs[i].r)) sh.idsOfFirstTrack.append(t0->secs[i].r);
    return sh;
}

dw::device::Shape shapeFor(const dw::device::Container &img, const Format &f) {
    const Numbering n = numberingOn(img, f);
    return n.known() ? shapeAs(img, f.seclen, n) : img.shape();
}

QVector<int> sectorsLeftOut(const dw::device::Container &img, const Format &f) {
    const Numbering n = numberingOn(img, f);
    QVector<int> ids;
    for (int h = 0; h < n.first.size(); ++h)
        forTracks(img, h, f.seclen, [&](const dw::device::Track &t) {
            if (!n.covers(t)) return;
            for (const dw::device::Sector &x : t.secs)
                if (!n.has(h, x.r) && !ids.contains(x.r)) ids << x.r;
        });
    std::sort(ids.begin(), ids.end());
    return ids;
}

QVector<Numbering> numberingsWithin(const dw::device::Container &img) {
    if (img.kind() == dw::device::Kind::Raw) return {};
    const dw::device::Shape sh = img.shape();
    const Numbering all = numbersOf(img, sh.seclen, sh.sectrk, 1);
    QVector<Numbering> found;
    for (const Format &f : library()) {
        if (f.seclen != sh.seclen) continue;
        const bool holdsAll = f.sectrk == sh.sectrk && (f.secbase < 0 || f.secbase == all.firstOn(0));
        if (holdsAll && all.knownOnAllSides()) return {};
        if (f.sectrk >= sh.sectrk || f.sectrk * 2 <= sh.sectrk) continue;
        if (!cylindersFit(img, img.cylinders(), f)) continue;
        const Numbering n = numberingOn(img, f);
        const auto same = [&n](const Numbering &o) { return o.first == n.first && o.count == n.count; };
        if (n.knownOnAllSides() && std::none_of(found.cbegin(), found.cend(), same)) found << n;
    }
    return found;
}

// Whether nothing was ever written from this cylinder on: each sector is filled with one value. Tracks of another shape than
// the disc's don't count, as no format of that shape could use them (where a drive ran past the last track, say).
static bool nothingFrom(const dw::device::Container &img, int cyl) {
    const dw::device::Shape sh = img.shape();
    QByteArray s;
    for (int c = cyl; c < img.cylinders(); ++c)
        for (int h = 0; h < img.heads(); ++h) {
            if (img.sectorCount(c, h) != sh.sectrk) continue;
            for (int i = 0; i < sh.sectrk; ++i)
                if (img.read(c, h, i, &s) && !s.isEmpty() && s.count(s.at(0)) != s.size()) return false;
        }
    return true;
}

bool cylindersFit(const dw::device::Container &img, int cyls, const Format &f) {
    if (f.cylinders > cyls + 1) return false;
    return f.cylinders >= cyls - 4 || (f.cylinders * 2 > cyls && nothingFrom(img, f.cylinders));
}

bool sidesApart(const dw::device::Container &img) {
    if (img.kind() == dw::device::Kind::Raw || img.heads() != 2) return false;
    const dw::device::Shape a = img.oneSide(0).shape(), b = img.oneSide(1).shape();
    const auto most = [&img](const dw::device::Shape &s) { return s.uniformTracks * 2 > img.cylinders(); };
    return most(a) && most(b) && (a.seclen != b.seclen || a.sectrk != b.sectrk);
}

bool tracksFit(const dw::device::Container &img, const Format &f) {
    if (f.physHeads == 1 && sidesApart(img)) return tracksFit(img.oneSide(0), f) || tracksFit(img.oneSide(1), f);
    const dw::device::Shape sh = img.shape();
    if (f.seclen != sh.seclen) return false;
    if (f.sectrk == sh.sectrk) return true;
    const QVector<Numbering> within = numberingsWithin(img);
    return std::any_of(within.cbegin(), within.cend(), [&f](const Numbering &n) { return n.count == f.sectrk; });
}

bool SectorFinder::locate(int lsec, int *cyl, int *head, int *idx) const {
    if (!m_f.locate(lsec, cyl, head, idx)) return false;
    if (!m_numbers.known()) return true;
    if (const dw::device::Track *t = m_img.track(*cyl, *head); t && m_numbers.covers(*t))
        *idx = m_img.indexOfId(*cyl, *head, m_numbers.firstOn(*head) + *idx);
    return true;
}

bool Format::rawOnly() const {
    const int base = secbase < 0 ? 1 : secbase;
    return sectrk > 255 || qMax(base, dataId < 0 ? base : dataId) + sectrk - 1 > 255;
}

QString SysTracks::shape() const { return QString("%1 x %2 %3").arg(sectrk).arg(seclen).arg(fm ? "FM" : "MFM"); }

bool Format::ownTrack(int cyl, int head, SysTracks *shape) const {
    if (t0sectrk > 0 && cyl == 0 && (separateSides || head == 0)) {       // side 0's only, or each side's own
        if (shape) *shape = {0, 0, head, t0sectrk, t0seclen, t0firstId, t0fm};
        return true;
    }
    for (const SysTracks &t : sysTracks) {
        if (!t.covers(cyl, head)) continue;
        if (shape) *shape = t;
        return true;
    }
    return false;
}

void Format::setSysTracks(const QVector<SysTracks> &lines) {
    const SysTracks t = lines.value(0);
    const bool track0 = lines.size() == 1 && t.firstCyl == 0 && t.lastCyl == 0 && (t.side == 0 || physHeads == 1);
    t0sectrk = track0 ? t.sectrk : 0;
    t0seclen = track0 ? t.seclen : 0;
    t0firstId = track0 ? t.firstId : -1;
    t0fm = track0 && t.fm;
    sysTracks = track0 ? QVector<SysTracks>() : lines;
}

QString Format::ownTracksText() const {
    if (t0sectrk > 0) return "track 0: " + SysTracks{0, 0, 0, t0sectrk, t0seclen, t0firstId, t0fm}.shape();
    QStringList l;
    for (const SysTracks &t : sysTracks)
        l << (t.lastCyl > t.firstCyl ? QString("cylinders %1-%2").arg(t.firstCyl).arg(t.lastCyl)
                                     : QString("cylinder %1").arg(t.firstCyl)) +
                 (t.side >= 0 && physHeads == 2 ? QString(" side %1").arg(t.side) : QString()) + ": " + t.shape();
    return l.join(", ");
}

dw::device::RawLayout Format::rawLayout() const {
    dw::device::RawLayout l;
    l.seclen = seclen; l.sectrk = sectrk; l.heads = physHeads; l.cyls = cylinders;
    SysTracks t;
    const int last = !hasOwnTracks() ? -1 : t0sectrk > 0 ? 0 : cylinders - 1;
    for (int c = 0; c <= last; ++c)
        for (int h = 0; h < physHeads; ++h)
            if (ownTrack(c, h, &t)) l.own.append({c, h, t.sectrk, t.seclen});
    const auto likeFirst = [&](const auto &o) {
        return o.cyl == 0 && o.sectrk == l.own[0].sectrk && o.seclen == l.own[0].seclen;
    };
    if (l.own.size() == physHeads && std::all_of(l.own.cbegin(), l.own.cend(), likeFirst)) {   // every side's track 0
        l.t0sectrk = l.own[0].sectrk;
        l.t0seclen = l.own[0].seclen;
        l.own.clear();
    }
    return l;
}

qint64 Format::capacityBytes() const {
    if (torch) return qint64(tracks - 2) * sectrk * seclen;
    return qint64(dsm + 1) * blocksize;
}

bool Format::sameLayout(const Format &o) const {
    return torch == o.torch && seclen == o.seclen && sectrk == o.sectrk && tracks == o.tracks && physHeads == o.physHeads &&
           separateSides == o.separateSides &&
           (physHeads == 1 || sides == o.sides) && complement == o.complement && blocksize == o.blocksize && maxdir == o.maxdir &&
           dirBlocks == o.dirBlocks && dataStart == o.dataStart && xlat == o.xlat && dsm == o.dsm && exm == o.exm &&
           ptr16 == o.ptr16;
}

static QString kb(qint64 b) {
    if (b >= 1024 * 1024 && b % (1024 * 1024) == 0) return QString("%1M").arg(b / (1024 * 1024));
    if (b >= 10 * 1024 * 1024) return QString("%1M").arg(double(b) / (1024 * 1024), 0, 'f', 1);
    return QString("%1K").arg(b / 1024);
}

QString Format::summary() const {
    if (torch)
        return QString("Torch CP/N: %1 x %2 bytes/track, %3 tracks (2 sides, alt), 256 directory entries, %4")
            .arg(sectrk).arg(seclen).arg(tracks).arg(kb(capacityBytes()));
    QString skewText;
    if (!skewtab.isEmpty()) skewText = "skew table";
    else if (skew > 1) skewText = QString("skew %1").arg(skew);
    else skewText = "no skew";
    QString sideText = separateSides ? "per side; 2 sides, a disc on each" : physHeads == 1 ? "1 side" : QString("2 sides, %1").arg(sideOrderName(sides));
    QString boot = bootsec >= 0 ? QString("%1 boot sectors").arg(bootsec) : QString("%1 boot track%2").arg(boottrk).arg(boottrk == 1 ? "" : "s");
    const QString own = hasOwnTracks() ? " (" + ownTracksText() + ")" : QString();
    QString r = QString("%1 x %2 bytes/track, %3 tracks (%4), %5, %6, %7 blocks, %8 directory entries, CP/M %9, %10")
        .arg(sectrk).arg(seclen).arg(tracks).arg(sideText, skewText, boot + own, kb(blocksize)).arg(maxdir)
        .arg(osName(os), kb(capacityBytes()));
    if (ptr16Forced) r += ", two-byte block pointers";
    if (dsmGiven > 0) r += QString(", blocks 0-%1 (dsm %1)").arg(dsm);
    return r;
}

QString Format::shortSummary() const {
    if (torch) return QString("%1x%2, %3 trk (2 sides alt), Torch CP/N filesystem").arg(sectrk).arg(seclen).arg(tracks);
    QString sk = !skewtab.isEmpty() ? QString("skew table") : skew > 1 ? QString("skew %1").arg(skew) : QString("no skew");
    QString sides = separateSides ? QString(" x 2 separate sides") : physHeads == 1 ? QString() : QString(" (2 sides %1)").arg(sideOrderName(this->sides));
    QString boot = bootsec >= 0 ? QString("%1 boot sec").arg(bootsec) : QString("boot %1").arg(boottrk);
    return QString("%1x%2, %3 trk%4, %5, %6, %7, %8 dir").arg(sectrk).arg(seclen).arg(tracks).arg(sides, sk, boot, kb(blocksize)).arg(maxdir);
}

QString Format::toDiskdef() const {
    QStringList l;
    l << "diskdef " + (name.isEmpty() ? QString("detected") : name);
    l << QString("  seclen %1").arg(seclen) << QString("  tracks %1").arg(tracks);
    if (separateSides) l << "  separatesides yes";
    else if (physHeads == 2) l << "  sides " + sideOrderName(sides);
    l << QString("  sectrk %1").arg(sectrk) << QString("  blocksize %1").arg(blocksize) << QString("  maxdir %1").arg(maxdir);
    if (dirblks > 0) l << QString("  dirblks %1").arg(dirblks);
    if (dsmGiven > 0) l << QString("  dsm %1").arg(dsmGiven);
    if (logicalExtents > 0) l << QString("  logicalextents %1").arg(logicalExtents);
    if (!skewtab.isEmpty()) {
        QStringList s;
        for (int v : skewtab) s << QString::number(v);
        l << "  skewtab " + s.join(',');
    } else {
        l << QString("  skew %1").arg(skew);
    }
    if (t0sectrk > 0)
        l << QString("  track0 %1 %2 %3%4").arg(t0sectrk).arg(t0seclen).arg(t0fm ? "fm" : "mfm")
                 .arg(t0firstId >= 0 ? QString(" %1").arg(t0firstId) : QString());
    for (const SysTracks &t : sysTracks) {
        const QString first = QString::number(t.firstCyl), last = QString::number(t.lastCyl);
        const QStringList words = {"  systrack", t.lastCyl > t.firstCyl ? first + "-" + last : first,
                                   t.side < 0 ? QString("both") : QString::number(t.side), QString::number(t.sectrk),
                                   QString::number(t.seclen), t.fm ? "fm" : "mfm"};
        l << words.join(' ') + (t.firstId >= 0 ? QString(" %1").arg(t.firstId) : QString());
    }
    if (complement) l << "  complement yes";
    if (acornDfs) l << "  acorndfs yes";
    if (torch) l << "  torchcpn yes";
    if (ptr16Forced) l << "  ptr16 yes";
    if (bootsec >= 0) l << QString("  bootsec %1").arg(bootsec);
    else l << QString("  boottrk %1").arg(boottrk);
    if (offsetSectors > 0) l << QString("  offset %1").arg(qint64(offsetSectors) * seclen);
    l << "  os " + osName(os);
    l << "end";
    return l.join('\n');
}

// ------------------------------------------------------------------------------------------- parsing

static bool parseOffset(const QString &v, int seclen, int sectrk, int *sectors) {
    static const QRegularExpression re("^(\\d+)\\s*([a-z]*)$", QRegularExpression::CaseInsensitiveOption);
    auto m = re.match(v.trimmed());
    if (!m.hasMatch()) return false;
    qint64 n = m.captured(1).toLongLong();
    QString u = m.captured(2).toLower();
    qint64 bytes;
    if (u == "t" || u == "trk" || u == "tracks") { *sectors = int(n * sectrk); return true; }
    if (u.isEmpty()) bytes = n;
    else if (u == "k" || u == "kb") bytes = n * 1024;
    else if (u == "m" || u == "mb") bytes = n * 1024 * 1024;
    else return false;
    if (bytes % seclen) return false;
    *sectors = int(bytes / seclen);
    return true;
}

namespace {
// A diskdefs file read line by line: a definition runs from its "diskdef" line to its "end".
class DiskdefParser {
public:
    DiskdefParser(const QString &origin, QStringList *warnings) : m_origin(origin), m_warnings(warnings) {}
    void line(const QString &raw);
    QVector<Format> formats() const { return m_out; }

private:
    void begin(const QString &val);
    void end();
    bool setKey(const QString &key, const QString &val);
    bool setNumber(const QString &key, const QString &val, bool *ok);
    bool setFlag(const QString &key, const QString &val);
    bool setText(const QString &key, const QString &val);
    bool setTrack0(const QString &val);
    bool addSysTrack(const QString &val);
    bool setSkewTable(const QString &val);
    bool setSides(const QString &word);
    bool setOs(const QString &word);

    QString m_origin;
    QStringList *m_warnings;                 // may be null
    QVector<Format> m_out;
    Format m_f;                              // the definition being read
    bool m_in = false;                       // between diskdef and end
    QString m_offset;                        // its "offset", worked out at the end: it may need seclen and sectrk
    QString m_bad;                           // why it is skipped: the first thing not understood
    int m_lineNo = 0;
};

const QRegularExpression &spaces() {
    static const QRegularExpression re("\\s+");
    return re;
}

// A comment runs from '#' to the end of the line, except inside a quoted desc/source string.
QString withoutComment(const QString &line) {
    const auto quote = line.indexOf('"'), hash = line.indexOf('#');
    return (hash >= 0 && (quote < 0 || hash < quote) ? line.left(hash) : line).trimmed();
}

QString unquoted(const QString &val) {
    const QString s = val.trimmed();
    return s.startsWith('"') && s.endsWith('"') && s.size() >= 2 ? s.mid(1, s.size() - 2) : s;
}
}

void DiskdefParser::line(const QString &raw) {
    ++m_lineNo;
    const QString line = withoutComment(raw);
    if (line.isEmpty()) return;
    const QString key = line.section(spaces(), 0, 0).toLower();
    const QString val = line.mid(key.size()).trimmed();
    if (key == "diskdef") begin(val);
    else if (!m_in) return;
    else if (key == "end") end();
    else if (!setKey(key, val) && m_bad.isEmpty())
        m_bad = QString("line %1: '%2' not understood").arg(m_lineNo).arg(line);
}

void DiskdefParser::begin(const QString &val) {
    m_f = Format();
    m_f.name = val.section(spaces(), 0, 0);
    m_f.origin = m_origin;
    m_in = true;
    m_bad.clear();
    m_offset.clear();
}

void DiskdefParser::end() {
    m_in = false;
    if (m_bad.isEmpty() && !m_offset.isEmpty() && !parseOffset(m_offset, m_f.seclen, m_f.sectrk, &m_f.offsetSectors))
        m_bad = "offset '" + m_offset + "' not understood";
    bool good = m_bad.isEmpty();
    if (good) good = m_f.derive(&m_bad);
    if (good && !m_f.sysTracks.isEmpty()) m_f.setSysTracks(m_f.sysTracks);
    if (good) m_out.append(m_f);
    else if (m_warnings) *m_warnings << QString("%1: diskdef %2 skipped: %3").arg(m_origin, m_f.name, m_bad);
}

// One line of a definition. False: its value isn't understood. A keyword this program doesn't know: the definition is
// kept, without it, and that is said (issue #8).
bool DiskdefParser::setKey(const QString &key, const QString &val) {
    bool ok = true;
    if (setNumber(key, val, &ok)) return ok;
    if (key == "track0") return setTrack0(val);
    if (key == "systrack") return addSysTrack(val);
    if (key == "skewtab") return setSkewTable(val);
    if (key == "sides") return setSides(val.toLower());
    if (key == "os") return setOs(val.toLower());
    if (setFlag(key, val) || setText(key, val)) return true;
    if (key.startsWith("libdsk:")) return true;              // libdsk's own format names: not needed here
    if (m_warnings)
        *m_warnings << QString("%1: diskdef %2: line %3: unknown keyword '%4' ignored")
                           .arg(m_origin, m_f.name, QString::number(m_lineNo), key);
    return true;
}

// The keywords that take one number. False: not one of them.
bool DiskdefParser::setNumber(const QString &key, const QString &val, bool *ok) {
    static const QHash<QString, int Format::*> numbers = {
        {"seclen", &Format::seclen},     {"tracks", &Format::tracks},   {"sectrk", &Format::sectrk},
        {"blocksize", &Format::blocksize}, {"maxdir", &Format::maxdir}, {"dirblks", &Format::dirblks},
        {"dsm", &Format::dsmGiven},      {"boottrk", &Format::boottrk}, {"bootsec", &Format::bootsec},
        {"skew", &Format::skew},         {"heads", &Format::heads},     {"secbase", &Format::secbase},
        {"datasect", &Format::dataId},   {"imdmode", &Format::imdMode}, {"idhead", &Format::idHead},
        {"logicalextents", &Format::logicalExtents}};
    const auto it = numbers.constFind(key);
    if (it == numbers.constEnd()) return false;
    const int n = val.section(spaces(), 0, 0).toInt(ok, 0);
    m_f.*it.value() = n;
    if (key == "dsm" && n < 0) *ok = false;                  // 0: from the tracks (as some files write it)
    if (key == "idhead" && (n < 0 || n > 255)) *ok = false;
    return true;
}

// The keywords that are yes or no (anything that doesn't start with y).
bool DiskdefParser::setFlag(const QString &key, const QString &val) {
    static const QHash<QString, bool Format::*> flags = {
        {"separatesides", &Format::separateSides}, {"acorndfs", &Format::acornDfs},   {"ptr16", &Format::ptr16Forced},
        {"complement", &Format::complement},       {"twosided", &Format::twoSidedOk}, {"torchcpn", &Format::torch},
        {"fm", &Format::fm},                       {"existing", &Format::existingOnly},
        {"untried", &Format::untried}};
    const auto it = flags.constFind(key);
    if (it == flags.constEnd()) return false;
    m_f.*it.value() = val.startsWith('y', Qt::CaseInsensitive);
    return true;
}

bool DiskdefParser::setText(const QString &key, const QString &val) {
    if (key == "offset") m_offset = val;
    else if (key == "datarate") m_f.datarate = val.toUpper();
    else if (key == "desc") m_f.desc = unquoted(val);
    else if (key == "source") m_f.source = unquoted(val);
    else return false;
    return true;
}

// "track0 SECTRK SECLEN fm|mfm [FIRSTID]"
bool DiskdefParser::setTrack0(const QString &val) {
    const QStringList p = val.split(spaces(), Qt::SkipEmptyParts);
    if (p.size() < 3) return false;
    bool a = false, b = false;
    m_f.t0sectrk = p[0].toInt(&a);
    m_f.t0seclen = p[1].toInt(&b);
    const QString density = p[2].toLower();
    if (!a || !b || (density != "fm" && density != "mfm")) return false;
    m_f.t0fm = density == "fm";
    bool ok = true;
    if (p.size() >= 4) m_f.t0firstId = p[3].toInt(&ok, 0);
    return ok;
}

// "systrack CYL[-CYL] 0|1|both SECTRK SECLEN fm|mfm [FIRSTID]", as many lines as the disc needs
bool DiskdefParser::addSysTrack(const QString &val) {
    static const QRegularExpression re("^(\\d+)(?:-(\\d+))?\\s+(0|1|both)\\s+(\\d+)\\s+(\\d+)\\s+(fm|mfm)(?:\\s+(\\d+))?$",
                                       QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(val);
    if (!m.hasMatch()) return false;
    SysTracks t;
    t.firstCyl = m.captured(1).toInt();
    t.lastCyl = m.captured(2).isEmpty() ? t.firstCyl : m.captured(2).toInt();
    t.side = m.captured(3).toLower() == "both" ? -1 : m.captured(3).toInt();
    t.sectrk = m.captured(4).toInt();
    t.seclen = m.captured(5).toInt();
    t.fm = m.captured(6).toLower() == "fm";
    if (!m.captured(7).isEmpty()) t.firstId = m.captured(7).toInt();
    m_f.sysTracks << t;
    return true;
}

bool DiskdefParser::setSkewTable(const QString &val) {
    m_f.skewtab.clear();
    const auto numbers = val.split(',', Qt::SkipEmptyParts);
    for (const QString &p : numbers) {
        bool ok = true;
        const int v = p.trimmed().toInt(&ok);
        if (!ok) return false;
        m_f.skewtab.append(v);
    }
    return true;
}

bool DiskdefParser::setSides(const QString &word) {
    if (word == "alt") m_f.sides = SideOrder::Alt;
    else if (word == "outback") m_f.sides = SideOrder::OutBack;
    else if (word == "outout") m_f.sides = SideOrder::OutOut;
    else if (word == "altrev") m_f.sides = SideOrder::AltRev;
    else return false;
    if (m_f.heads == 0) m_f.heads = 2;
    return true;
}

bool DiskdefParser::setOs(const QString &word) {
    if (word == "2.2" || word == "2") m_f.os = Os::V22;
    else if (word == "3") m_f.os = Os::V3;
    else if (word == "p2dos") m_f.os = Os::P2dos;
    else if (word == "zsys") m_f.os = Os::Zsys;
    else return false;
    return true;
}

QVector<Format> parseDiskdefs(const QString &text, const QString &origin, QStringList *warnings) {
    DiskdefParser parser(origin, warnings);
    const auto lines = text.split('\n');
    for (const QString &line : lines) parser.line(line);
    return parser.formats();
}

// ------------------------------------------------------------------------------------------- the library

static QVector<Format> &lib() { static QVector<Format> l; return l; }
static QStringList &extraFiles() { static QStringList f; return f; }

static QString readResource(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.readAll());
}

// "describe NAME text" lines: descriptions for definitions that come from elsewhere (cpmtools' file).
static QMap<QString, QString> describes(const QString &text) {
    QMap<QString, QString> m;
    static const QRegularExpression re("^\\s*describe\\s+(\\S+)\\s+\"([^\"]*)\"", QRegularExpression::CaseInsensitiveOption);
    const auto lines = text.split('\n');
    for (const QString &line : lines) {
        auto mt = re.match(line);
        if (mt.hasMatch()) m[mt.captured(1).toLower()] = mt.captured(2);
    }
    return m;
}

// "withdraw NAME "why"" lines: cpmtools definitions left out of the library (a layout no real disc has).
QStringList withdrawnFormats() {
    QStringList w;
    static const QRegularExpression re("^\\s*withdraw\\s+(\\S+)", QRegularExpression::CaseInsensitiveOption);
    const auto lines = readResource(":/diskdefs/builtin").split('\n');
    for (const QString &line : lines) {
        auto mt = re.match(line);
        if (mt.hasMatch()) w << mt.captured(1).toLower();
    }
    return w;
}

// The library's floppy formats as presets (source "cpm"), in place of the ones a previous library gave. The extras
// are what cpmdw new --list says of a format beside the preset's own fields.
static void addLibraryPresets() {
    dw::fs::PresetRegistry &r = dw::fs::presets();
    r.removeSource("cpm");
    for (const Format &f : std::as_const(lib())) {
        if (f.offsetSectors || f.existingOnly || f.untried) continue;     // (hard disc partitions: not as new floppies)
        dw::fs::Preset p;
        p.id = f.name;
        p.name = f.displayName();
        p.fsId = f.torch ? "torch" : "cpm";
        p.source = "cpm";
        p.cylinders = f.cylinders;
        p.heads = f.physHeads;
        p.sectors = f.sectrk;
        p.sectorSize = f.seclen;
        qint64 bytes = qint64(f.tracks) * f.sectrk * f.seclen;
        if (f.hasOwnTracks()) bytes += f.rawLayout().bytes() - qint64(f.cylinders) * f.physHeads * f.sectrk * f.seclen;
        p.bytes = quint64(qMax<qint64>(0, bytes));
        p.containers = f.rawOnly() ? QStringList{"raw"} : QStringList{"imd", "edsk", "dsk", "raw"};
        p.suffix = "img";
        p.doubleSided = f.physHeads == 2;
        p.sideOrder = false;                                 // the format says how the sides follow each other
        if (!f.torch) { p.titleWhat = "Disc label"; p.titleMax = 12; }   // a CP/M 3 label (with time stamps); Torch CP/N has none
        p.notes = f.desc;
        p.extra["os"] = osName(f.os);
        p.extra["separateSidesOk"] = f.twoSidedOk && f.physHeads == 1;
        p.extra["summary"] = f.shortSummary();
        p.extra["origin"] = f.origin;
        r.add(p);
    }
}

// What the last build of the library said: definitions skipped, files that couldn't be read.
static QStringList &buildWarnings() { static QStringList w; return w; }

static QString listedOrigin() { return "22DISK list"; }
int Format::standing() const { return untried ? 2 : origin == listedOrigin() ? 1 : 0; }

static void build(QStringList *warningsOut) {
    QStringList *warnings = &buildWarnings();
    warnings->clear();
    QVector<Format> all;
    all += parseDiskdefs(readResource(":/diskdefs/builtin"), "built-in", warnings);
    const QStringList withdrawn = withdrawnFormats();
    const auto cpmtools = parseDiskdefs(readResource(":/diskdefs/cpmtools"), "cpmtools", warnings);
    for (const Format &f : cpmtools)
        if (!withdrawn.contains(f.name.toLower())) all += f;
    all += parseDiskdefs(readResource(":/diskdefs/22disk"), listedOrigin(), warnings);
    for (const QString &p : std::as_const(extraFiles())) {
        QFile f(p);
        if (!f.open(QIODevice::ReadOnly)) { if (warnings) *warnings << p + ": " + f.errorString(); continue; }
        all += parseDiskdefs(QString::fromUtf8(f.readAll()), p, warnings);
    }
    QSet<QString> names;
    lib().clear();
    for (const Format &f : std::as_const(all)) {
        if (names.contains(f.name.toLower())) continue;
        names.insert(f.name.toLower());
        lib().append(f);
    }
    QMap<QString, QString> d = describes(readResource(":/diskdefs/builtin"));
    for (Format &f : lib())
        if (f.desc.isEmpty() && d.contains(f.name.toLower())) f.desc = d[f.name.toLower()];
    addLibraryPresets();
    if (warningsOut) *warningsOut << *warnings;
}

const QVector<Format> &library() {
    if (lib().isEmpty()) build(nullptr);
    return lib();
}

QVector<dw::fs::Preset> libraryPresets() {
    library();
    return dw::fs::presets().fromSource("cpm");
}

void setExtraDiskdefFiles(const QStringList &paths, QStringList *warnings) {
    extraFiles() = paths;
    build(warnings);
}

const Format *findFormat(const QString &name) {
    for (const Format &f : library())
        if (f.name.compare(name, Qt::CaseInsensitive) == 0) return &f;
    return nullptr;
}

QString whySkipped(const QString &name) {
    library();
    // parseDiskdefs says "<origin>: diskdef <name> skipped: <why>"; the last one with this name is the one that counted
    const QRegularExpression re("^.*: diskdef " + QRegularExpression::escape(name) + " skipped: ", QRegularExpression::CaseInsensitiveOption);
    QString why;
    for (const QString &w : std::as_const(buildWarnings()))
        if (re.match(w).hasMatch()) why = w;
    return why;
}

QByteArray acornDfsCatalogue(int sectorsPerSide) { return dw::dfs::cpmFenceCatalogue(sectorsPerSide); }   // DiskWranglerCore's DFS module

bool isAcornDfsCatalogue(const QByteArray &b) {
    if (!dw::dfs::isCpmFence(b)) return false;
    int sectors = (quint8(b[256 + 6]) & 3) << 8 | quint8(b[256 + 7]);
    return sectors > 2;
}

bool separateSidesVariant(const Format &f, Format *out, QString *err) {
    if (!(f.twoSidedOk && f.physHeads == 1)) { *err = f.name + " doesn't exist as a disc with a separate CP/M disc on each side"; return false; }
    Format g = f;                              // the same disc on both sides, each with a filesystem of its own
    g.separateSides = true;
    g.heads = 2;
    g.derived = false;
    if (!g.derive(err)) return false;
    *out = g;
    return true;
}

} // namespace Cpm
