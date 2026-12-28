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
#include <algorithm>
#include <diskwrangler/device/container.h>


namespace Cpm {

// ------------------------------------------------------------------------------------------- new discs

int defaultImdMode(const Format &f) {
    if (f.imdMode >= 0) return f.imdMode;
    int trackBytes = f.seclen * f.sectrk;
    bool eightInch = (f.sectrk == 26 && f.seclen <= 256) || trackBytes >= 7680;    // 8" or high density
    if (f.fm || f.datarate == "SD") return eightInch ? 0 : 2;
    return eightInch ? 3 : 5;
}

// Whether a raw file of the format holds all of side 0, then all of side 1: as asked, else as such discs usually are.
static bool sideAfterSide(const Format &f, RawSides sides) {
    return f.physHeads == 2 && (sides == RawSides::Auto ? f.rawSideAfterSide() : sides == RawSides::Sequential);
}

// The raw file of a disc of format f with cyls cylinders: each track's place in it, in the file's order (sequential: side
// after side, else cylinder by cylinder), with track 0 (and other system tracks of their own shape) at its own size or
// padded with zeros to a full track.
struct RawSlot { int c, h; qint64 off, len; int nsec, seclen; };
static QVector<RawSlot> rawSlots(const Format &f, int cyls, bool padded, bool sequential) {
    QVector<RawSlot> v;
    qint64 off = 0;
    const qint64 full = qint64(f.sectrk) * f.seclen;
    auto add = [&](int c, int h) {
        RawSlot t{c, h, off, full, f.sectrk, f.seclen};
        SysTracks own;
        if (f.ownTrack(c, h, &own)) {
            t.nsec = own.sectrk;
            t.seclen = own.seclen;
            t.len = padded ? qMax(full, qint64(t.nsec) * t.seclen) : qint64(t.nsec) * t.seclen;
        }
        off += t.len;
        v << t;
    };
    const int heads = qMax(1, f.physHeads);
    if (sequential)
        for (int h = 0; h < heads; ++h)
            for (int c = 0; c < cyls; ++c) add(c, h);
    else
        for (int c = 0; c < cyls; ++c)
            for (int h = 0; h < heads; ++h) add(c, h);
    return v;
}

// Whether what follows a track's own sectors in its place is padding, one byte over and over, or nothing. Anything else is
// data: the track is a full one, not a short one padded, and cutting it short would lose that.
static bool onlyPadding(const QByteArray &file, const RawSlot &t) {
    const auto from = file.cbegin() + t.off + qint64(t.nsec) * t.seclen, to = file.cbegin() + t.off + t.len;
    return std::all_of(from, to, [&](char c) { return c == *from; });
}

static qint64 rawSize(const QVector<RawSlot> &v) { return v.isEmpty() ? 0 : v.last().off + v.last().len; }

// Gives the tracks of an ImageDisk or DSK file that have a shape of their own in the format that shape, at the same data
// rate as the other tracks, in FM or MFM (ImageDisk modes 0-2 FM, 3-5 MFM). l: the layout the file was made with.
static bool reshapeOwnTracks(dw::device::Container *img, const Format &f, const dw::device::RawLayout &l, QString *err) {
    const int rate = l.mode % 3;
    for (int c = 0; c < l.cyls; ++c)
        for (int h = 0; h < l.heads; ++h) {
            SysTracks t;
            if (!f.ownTrack(c, h, &t)) continue;
            const int first = t.firstId >= 0 ? t.firstId : l.firstId;
            if (!img->reshapeTrack(c, h, t.sectrk, t.seclen, first, t.fm ? rate : 3 + rate, err)) return false;
        }
    return true;
}

// The empty container a format's disc is laid out in: its tracks, sector IDs and ImageDisk modes (track 0's own shape
// and density, the data tracks' own IDs), every sector E5, nothing written to it. cyls < 0: the format's cylinders.
static bool shapeBlank(dw::device::Container *img, dw::device::Kind kind, const Format &f, int cyls, const QString &comment, QString *err,
                       bool padded = false, RawSides sides = RawSides::Auto) {
    const bool raw = kind == dw::device::Kind::Raw;
    dw::device::RawLayout l = f.rawLayout();          // system tracks at their own size
    if (!raw || padded) {
        l.t0sectrk = l.t0seclen = 0;
        l.own.clear();
    }
    l.cyls = cyls >= 0 ? cyls : f.cylinders;
    l.firstId = f.secbase >= 0 ? f.secbase : 1;
    l.mode = defaultImdMode(f);
    l.idHead = f.idHead;                              // head 0 in side 1's IDs too (Research Machines; core v1.11.0)
    l.sideBySide = raw && sideAfterSide(f, sides);
    img->createBlank(kind, l, comment);
    if (f.hasOwnTracks() && raw && padded) {
        const auto slotList = rawSlots(f, l.cyls, true, l.sideBySide);
        // each padded to a full track: its own sectors (E5) at the start of its place, then zeros
        for (const RawSlot &t : slotList) {
            const qint64 used = qint64(t.nsec) * t.seclen;
            if (t.len > used && !img->writeStored(t.off + used, QByteArray(int(t.len - used), '\0'), err)) return false;
        }
    }
    if (f.hasOwnTracks() && !raw && !reshapeOwnTracks(img, f, l, err)) return false;
    // Some discs number the sectors of their data tracks differently from the reserved ones (Microbee DS80: 1-10, then 21-30;
    // "datasect"). The BIOS looks the sectors up by ID, so a disc whose data tracks are numbered from 1 is "Bad Sector".
    if (f.dataId >= 0 && f.dataId != l.firstId && !f.separateSides && f.sectrk > 0 && !raw) {   // (a raw file has no IDs)
        const int heads = qMax(1, f.physHeads);
        const int total = l.cyls * heads;
        for (int t = f.boottrk; t < total; ++t) {                  // logical tracks after the reserved ones, sides alternating
            if (!img->reshapeTrack(t / heads, t % heads, f.sectrk, f.seclen, f.dataId, l.mode, err)) return false;
        }
    }
    return true;
}

bool makeBlank(dw::device::Container *img, dw::device::Kind kind, const Format &fIn, bool stamps, const QString &label, QString *err,
               Track0Raw track0, RawSides sides) {
    Format f = fIn;
    if (!f.derived && !f.derive(err)) return false;
    if (f.offsetSectors) { *err = "formats with an image offset (hard disc partitions) can't be made as new discs"; return false; }
    if (f.complement) { *err = QString("%1 stores its data inverted and numbers its sectors differently on each side: new discs of it can't be made here yet").arg(f.name); return false; }
    if (!shapeBlank(img, kind, f, -1, QString("Made by CP/M Disk Wrangler, format %1%2").arg(f.name, f.separateSides ? ", a separate disc on each side" : ""), err,
                    track0 == Track0Raw::Padded, sides))
        return false;
    // attach reads an all-E5 directory; then write the empty directory properly (stamps, label), on each side of a
    // disc with a filesystem per side
    for (int side = 0; side < (f.separateSides ? 2 : 1); ++side) {
        Format g = f;
        if (f.separateSides) {
            g.fixedHead = side;
            g.derived = false;
            if (!g.derive(err)) return false;
        }
        if (g.torch) {                                                              // directory, map, formatter's sectors
            Torch::Fs t;
            if (!t.attach(img, g, err) || !t.initDirectory(err)) return false;
        } else {
            Volume v;
            if (!v.attach(img, g, err)) return false;
            if (stamps && !v.initDirectory(true, label, err)) return false;
        }
    }
    if (f.acornDfs) {
        QByteArray cat = acornDfsCatalogue(f.cylinders * f.sectrk);
        if (!img->write(0, 0, 0, cat.left(256), err) || !img->write(0, 0, 1, cat.mid(256), err)) return false;
    }
    img->markForSave();
    return true;
}

// The disc's tracks as its format lays them out ([cylinder * heads + head], each track's sectors in ID order), and
// how many cylinders: from an ImageDisk, DSK or TeleDisk file, its own tracks; from a raw file, its bytes cut up as a
// raw image of the format holds them, track 0 at its own size or padded (*padded says which). False if the disc
// isn't in the format's shape (a short or long raw file, other tracks, a full track 0 where the format's is short):
// the caller then saves it as it always did.
// A raw file of a disc on each side with no track 0 of its own (rm-sd) may hold the sides side after side (as a new
// one is made) or cylinder by cylinder (as Save As from ImageDisk writes it): its tracks are read through the layout it
// was opened with, which knows which.
using Tracks = QVector<QVector<QByteArray>>;
static bool formatTracks(const dw::device::Container &img, const Format &f, Tracks *out, int *cyls, bool *padded) {
    const int heads = qMax(1, f.physHeads);
    QString e;
    const bool ownLayout = f.separateSides && f.t0sectrk == 0 && img.rawLayout().valid();
    if (img.kind() == dw::device::Kind::Raw && !ownLayout) {
        const qint64 size = img.rawFileSize();                       // a raw container's stored bytes are the file
        const bool sequential = img.rawLayout().valid() && img.rawLayout().heads == 2 ? img.rawLayout().sideBySide
                                                                                       : sideAfterSide(f, RawSides::Auto);
        for (bool pad : {false, true}) {
            const QVector<RawSlot> v = rawSlots(f, f.cylinders, pad, sequential);
            if (rawSize(v) != size) continue;
            QByteArray bytes;
            if (!img.readStored(0, size, &bytes, &e)) return false;
            if (!std::all_of(v.cbegin(), v.cend(), [&](const RawSlot &t) { return onlyPadding(bytes, t); })) return false;
            out->fill(QVector<QByteArray>(), f.cylinders * heads);
            for (const RawSlot &t : v)
                for (int i = 0; i < t.nsec; ++i) (*out)[t.c * heads + t.h] << bytes.mid(t.off + qint64(i) * t.seclen, t.seclen);
            *cyls = f.cylinders;
            *padded = pad;
            return true;
        }
        return false;
    }
    if (img.heads() != heads) return false;
    out->fill(QVector<QByteArray>(), img.cylinders() * heads);
    for (int c = 0; c < img.cylinders(); ++c)
        for (int h = 0; h < heads; ++h) {
            SysTracks own;
            const bool isOwn = f.ownTrack(c, h, &own);
            if (img.sectorCount(c, h) != (isOwn ? own.sectrk : f.sectrk)) return false;
            for (int i = 0; i < img.sectorCount(c, h); ++i) {
                QByteArray d;
                if (!img.read(c, h, i, &d) || d.size() != (isOwn ? own.seclen : f.seclen)) return false;
                (*out)[c * heads + h] << d;
            }
        }
    *cyls = img.cylinders();
    *padded = false;
    return true;
}

bool rawTrack0Padded(const dw::device::Container &img, const Format &f) {
    if (img.kind() != dw::device::Kind::Raw || !f.hasOwnTracks()) return false;
    Format g = f;
    g.fixedHead = 0;
    g.derived = false;
    QString e;
    if (!g.derive(&e)) return false;
    Tracks t;
    int cyls = 0;
    bool padded = false;
    return formatTracks(img, g, &t, &cyls, &padded) && padded;
}

// The format with only the "systrack" shapes this disc has: a CompuPro disc's side 1 may have an ordinary track 0. A raw
// image shows which only with those tracks at their own size.
static Format withDiscsSysTracks(const dw::device::Container &img, const Format &f) {
    if (f.sysTracks.isEmpty() || (img.kind() == dw::device::Kind::Raw && img.rawLayout().everyTrackAlike())) return f;
    const auto usual = [&](const SysTracks &t, int head) {
        for (int c = t.firstCyl; c <= t.lastCyl; ++c) {
            const dw::device::Track *d = img.track(c, head);
            if (!d || d->secs.size() != f.sectrk || d->secs[0].size != f.seclen) return false;
        }
        return true;
    };
    QVector<SysTracks> lines;
    for (SysTracks t : f.sysTracks) {
        const bool on0 = t.side != 1 && !usual(t, 0), on1 = t.side != 0 && f.physHeads == 2 && !usual(t, 1);
        if (!on0 && !on1) continue;
        if (f.physHeads == 2 && !(on0 && on1)) t.side = on1 ? 1 : 0;
        lines << t;
    }
    Format g = f;
    g.setSysTracks(lines);
    return g;
}

// Save As (and cpmdw convert) to any kind; on success img is the new file.
// - A format that gives track 0 or other system tracks a shape of their own (Research Machines, Osborne 8" double
//   density, Vector Graphic, Epson QX-10), or
//   its data tracks sector IDs of their own (Microbee DS80), or a raw disc whose format records a head of its own in
//   the IDs (idhead: Research Machines, head 0 on side 1 too): the disc is cut into its tracks as the format lays them
//   out (formatTracks) and written out as such. To ImageDisk or DSK, laid out as makeBlank lays out a new disc of it,
//   so a raw disc's track 0 is FM again (a raw file can't say). To raw, track 0 at its own size (as such raw images are
//   kept) or padded with zeros to a full track (track0; Keep: as the raw file it comes from was, else at its own size);
//   a disc on each side all of side 0, then all of side 1, each with its own track 0, unless it comes from a raw file with
//   the sides in turn. sides, to raw: the order asked for instead, for any two-sided format.
// - Any other disc, or one not in its format's shape, is saved as it always was.
bool saveDiscAs(dw::device::Container *img, const Format &fIn, const QString &path, dw::device::Kind kind, Track0Raw track0,
                RawSides sides, const std::function<bool(dw::device::Container &, QString *)> &verify, QString *err) {
    using dw::device::Kind;
    // (sides that have nothing to do with each other: the format is one side's, and the other must stay as it is)
    if (sidesApart(*img)) return img->saveAs(path, kind, err, verify);
    Format f = withDiscsSysTracks(*img, fIn);
    f.fixedHead = 0;                                  // the disc as a whole, as makeBlank lays it out
    f.derived = false;
    QString e;
    const bool ownIds = f.dataId >= 0 && f.dataId != (f.secbase >= 0 ? f.secbase : 1);
    // a raw file records no sector IDs: to ImageDisk or DSK it gets its format's (idhead: head 0 on side 1 too)
    const bool ownHead = f.idHead >= 0 && img->kind() == Kind::Raw && kind != Kind::Raw;
    const bool ordered = sides != RawSides::Auto && kind == Kind::Raw;
    // a disc with a filesystem on each side has its raw file's usual order, whatever its track 0
    const bool twoDiscs = f.separateSides && f.twoSidedOk && kind == Kind::Raw;
    // (an inverted format numbers its sectors differently on each side, which a raw file doesn't say)
    const bool shaped = (ordered || twoDiscs || f.hasOwnTracks() || ((ownIds || ownHead) && kind != Kind::Raw)) &&
                        !f.offsetSectors && (!f.complement || kind == Kind::Raw) && f.derive(&e);
    Tracks tracks;
    int cyls = 0;
    bool wasPadded = false;
    if (!shaped || !formatTracks(*img, f, &tracks, &cyls, &wasPadded)) {
        if (ordered) { *err = "the disc's tracks aren't in the shape of its format, so the order of its sides can't be changed"; return false; }
        if (kind == Kind::Raw && img->kind() != Kind::Raw && f.t0sectrk > 0 && !f.separateSides) img->setOwnTrack0(true);
        return img->saveAs(path, kind, err, verify);
    }
    const int heads = qMax(1, f.physHeads);
    dw::device::Container out;
    if (kind == Kind::Raw) {
        const bool padded = track0 == Track0Raw::Padded || (track0 == Track0Raw::Keep && wasPadded);
        const RawSides order = ordered || img->kind() != Kind::Raw || !img->rawLayout().valid() ? sides
                               : img->rawLayout().sideBySide ? RawSides::Sequential : RawSides::Interleaved;
        if (!shapeBlank(&out, Kind::Raw, f, cyls, img->comment(), err, padded, order)) return false;
        const QVector<RawSlot> v = rawSlots(f, cyls, padded, sideAfterSide(f, order));
        QByteArray bytes(int(rawSize(v)), '\0');
        for (const RawSlot &t : v) {
            qint64 at = t.off;                        // the track's sectors in ID order (QVector has no join in Qt 5)
            for (const QByteArray &d : tracks.at(t.c * heads + t.h)) {
                bytes.replace(int(at), d.size(), d);
                at += d.size();
            }
        }
        if (out.storedSize() != bytes.size()) { *err = "the raw image's layout doesn't match the disc"; return false; }
        if (!out.writeStored(0, bytes, err)) return false;
    } else {
        if (!shapeBlank(&out, kind, f, cyls, img->comment(), err)) return false;
        for (int c = 0; c < cyls; ++c)
            for (int h = 0; h < heads; ++h) {
                const QVector<QByteArray> &t = tracks[c * heads + h];
                if (out.sectorCount(c, h) != t.size()) return img->saveAs(path, kind, err, verify);
                for (int i = 0; i < t.size(); ++i)
                    if (!out.write(c, h, i, t[i], err)) return false;
            }
    }
    if (!out.saveAs(path, kind, err, verify)) return false;
    *img = out;
    return true;
}

dw::device::RawLayout rawLayoutFor(const Format &f, qint64 fileSize) {
    const bool own = f.hasOwnTracks() && !f.separateSides && !f.offsetSectors;
    dw::device::RawLayout l = f.rawLayout();
    if (own && l.bytes() == fileSize) return l;
    l.t0sectrk = l.t0seclen = 0;
    l.own.clear();
    return l;
}

} // namespace Cpm
