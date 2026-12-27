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
#include <diskwrangler/device/container.h>

#include <QSet>
#include <algorithm>

namespace Cpm {

// ------------------------------------------------------------------------------------------- the disc map

// The reserved area (boot tracks or sectors) as system: whole physical tracks when the format reserves whole tracks
// (track 0 may have a shape of its own, so its sectors are counted from the container), else sector by sector.
static void markReserved(dw::fs::UsageSink *sink, const Format &f, const dw::device::Container *img) {
    QSet<quint64> tracks;
    const SectorFinder finder(*img, f);
    for (int lsec = f.offsetSectors; lsec < f.dataStart; ++lsec) {
        int c, h, i;
        if (!finder.locate(lsec, &c, &h, &i) || i < 0) continue;
        if (f.bootsec >= 0) { sink->markSector(c, h, i, dw::fs::Use::System); continue; }
        const quint64 key = quint64(quint32(c)) << 8 | quint64(h & 0xFF);
        if (tracks.contains(key)) continue;
        tracks.insert(key);
        for (int k = 0; k < img->sectorCount(c, h); ++k) sink->markSector(c, h, k, dw::fs::Use::System);
    }
}

namespace {
// Marks blocks on the disc map, sector by sector: block b covers the data area's sectors first(b) to last(b) (a sector
// may hold more than one block).
class BlockMarker {
public:
    BlockMarker(dw::fs::UsageSink *sink, const Format &f, const dw::device::Container *img)
        : m_sink(sink), m_f(f), m_img(img), m_finder(*img, f) {}
    void oddTracks(const QVector<bool> &misfit);
    void setUsed(const QVector<bool> &used);
    void mark(int b, dw::fs::Use u, int owner);
    void markFree(int b, int deleted);

private:
    int first(int b) const { return int(qint64(b) * m_f.blocksize / m_f.seclen); }
    int last(int b) const { return int((qint64(b + 1) * m_f.blocksize - 1) / m_f.seclen); }
    static quint64 trackKey(int c, int h) { return quint64(quint32(c)) << 8 | quint64(h & 0xFF); }
    bool locate(int s, int *c, int *h, int *i) const {           // false for a sector that isn't the filesystem's
        return m_finder.locate(m_f.dataStart + s, c, h, i) && *i >= 0 && !m_odd.contains(trackKey(*c, *h));
    }

    dw::fs::UsageSink *m_sink;
    const Format &m_f;
    const dw::device::Container *m_img;
    const SectorFinder m_finder;
    QSet<quint64> m_odd;
    QVector<bool> m_free;                                        // by data sector
};
}

// A track the data area falls on whose sectors are of another size is not the filesystem's (CP/M couldn't read
// or write it): the whole track is system, never free (a Sharp MZ-80B / MZ-2000 disc read outback puts its last
// logical track on cylinder 0 side 1, the 256-byte IPL boot track), and none of its sectors is a block's.
void BlockMarker::oddTracks(const QVector<bool> &misfit) {
    for (int b = 0; b <= m_f.dsm && b < misfit.size(); ++b) {
        if (!misfit[b]) continue;
        for (int s = first(b); s <= last(b); ++s) {
            int c, h, i;
            if (!locate(s, &c, &h, &i)) continue;
            const dw::device::Sector *ps = m_img->sector(c, h, i);
            if (!ps || ps->size == m_f.seclen) continue;
            m_odd.insert(trackKey(c, h));
            for (int k = 0; k < m_img->sectorCount(c, h); ++k) m_sink->markSector(c, h, k, dw::fs::Use::System);
        }
    }
}

// Which blocks are in use: a sector is free only if every block in it is.
void BlockMarker::setUsed(const QVector<bool> &used) {
    m_free = QVector<bool>(last(m_f.dsm) + 1, true);
    for (int b = 0; b <= m_f.dsm; ++b)
        if (used[b]) for (int s = first(b); s <= last(b); ++s) m_free[s] = false;
}

void BlockMarker::mark(int b, dw::fs::Use u, int owner) {
    for (int s = first(b); s <= last(b); ++s) {
        int c, h, i;
        if (locate(s, &c, &h, &i)) m_sink->markSector(c, h, i, u, owner, b);
    }
}

void BlockMarker::markFree(int b, int deleted) {
    for (int s = first(b); s <= last(b); ++s) {
        int c, h, i;
        if (m_free[s] && locate(s, &c, &h, &i)) m_sink->markFreeSector(c, h, i, {}, deleted, b);
    }
}

void Volume::usage(dw::fs::UsageSink *sink) const {
    using dw::fs::Use;
    if (!m_img) return;
    const Format &f = m_fmt;
    sink->setUnitName("block");
    markReserved(sink, f, m_img);
    const QVector<bool> used = allocation();
    BlockMarker blocks(sink, f, m_img);
    blocks.oddTracks(m_misfit);
    blocks.setUsed(used);
    for (int b = 0; b < f.dirBlocks && b <= f.dsm; ++b) blocks.mark(b, Use::Directory, -1);
    for (const File &file : m_files) {
        const int owner = sink->owner(dw::fs::Path({userLevel(file.user), file.name}));
        for (int ei : file.entries) {
            const auto of = entryBlocks(m_dir[ei]);
            for (int b : of)
                if (b >= f.dirBlocks && b <= f.dsm) blocks.mark(b, Use::File, owner);
        }
    }
    for (int b = 0; b <= f.dsm; ++b) if (!used[b]) blocks.markFree(b, -1);

    const DeletedExtents deleted = deletedExtents();
    for (auto it = deleted.begin(); it != deleted.end(); ++it) {
        const QString name = nameFrom11(it.key());
        int owner = -1;
        for (const auto &x : it.value()) {
            const QByteArray &e = m_dir[x.second];
            const int need = (recordsIn(e) * 128 + f.blocksize - 1) / f.blocksize;
            const QVector<int> bl = entryBlocks(e);
            for (int k = 0; k < need && k < bl.size(); ++k) {
                const int b = bl[k];
                if (b < f.dirBlocks || b > f.dsm || used[b]) continue;
                if (owner < 0) owner = sink->owner(dw::fs::Path({"?", name}), name + " (deleted)", true);
                blocks.markFree(b, owner);
            }
        }
    }
}

// ------------------------------------------------------------------------------------------- undelete

// The deleted directory entries, put together by name, each in the order of its logical extents.
Volume::DeletedExtents Volume::deletedExtents() const {
    DeletedExtents out;
    for (int i = 0; i < m_dir.size(); ++i) {
        const QByteArray &e = m_dir[i];
        if (quint8(e[0]) != 0xE5 || e.count(char(0xE5)) == e.size() || quint8(e[15]) > 0x80) continue;
        QByteArray n = e.mid(1, 11);
        bool printable = true;
        for (char &c : n) {
            c = char(c & 0x7F);
            if (quint8(c) < 0x20 || c == 0x7F) printable = false;
        }
        if (!printable || n.trimmed().isEmpty()) continue;
        out[n].append(qMakePair(logicalExtent(e), i));
    }
    for (auto it = out.begin(); it != out.end(); ++it) std::sort(it.value().begin(), it.value().end());
    return out;
}

// The files the deleted extents of one name were, and why their extents can't be put together again, if they can't.
void Volume::addDeletedGroups(const QByteArray &n11, const QVector<QPair<int, int>> &extents,
                              QVector<DeletedGroup> *out) const {
    const int perEntry = m_fmt.exm + 1;                      // logical extents an entry can hold
    bool dup = false, allFirst = true;
    for (int k = 0; k < extents.size(); ++k) {
        if (k > 0 && extents[k].first / perEntry == extents[k - 1].first / perEntry) dup = true;
        if (extents[k].first / perEntry != 0) allFirst = false;
    }
    if (dup && allFirst) {                                   // several one-extent files of one name: each on its own
        for (const auto &x : extents) *out << DeletedGroup{n11, {x.second}, QString()};
        return;
    }
    DeletedGroup g{n11, {}, QString()};
    for (const auto &x : extents) g.entries << x.second;
    if (dup)
        g.why = QString("%1 deleted entries of this name repeat extent numbers, so which belong together can't be told")
                    .arg(extents.size());
    for (int k = 0; k < extents.size() && g.why.isEmpty(); ++k)
        if (extents[k].first / perEntry != k)
            g.why = k == 0 ? QString("its first extent is gone (its directory entry was used again)")
                           : QString("its extent %1 is gone (its directory entry was used again)").arg(k);
    *out << g;
}

// What a deleted file was: its key, its size, and its blocks (*blocks, in order).
dw::fs::Deleted Volume::describeDeleted(const DeletedGroup &g, QVector<int> *blocks) const {
    dw::fs::Deleted d;
    d.name = nameFrom11(g.n11);
    d.owner = dw::fs::Path({"?", d.name});
    d.askUser = true;
    d.user = 0;
    QStringList key;
    qint64 records = 0;
    int lastEntry = g.entries.value(0), lastExtent = -1;
    for (int ei : g.entries) {
        const QByteArray &e = m_dir[ei];
        const int extent = logicalExtent(e);
        key << QString("%1=%2").arg(ei).arg(QString::fromLatin1(e.toHex()));
        records = qMax(records, qint64(extent & ~m_fmt.exm) * 128 + recordsIn(e));   // as parse() counts a file's
        if (extent > lastExtent) {
            lastExtent = extent;
            lastEntry = ei;
        }
        const auto pointers = entryBlocks(e);
        for (int b : pointers)
            if (b > 0 && !blocks->contains(b)) *blocks << b;
    }
    std::sort(blocks->begin(), blocks->end());
    d.key = key.join(',');
    d.size = records * 128;
    d.sizeExact = false;
    const int bc = quint8(m_dir[lastEntry][13]);             // the last record's byte count, where it was kept
    if (bc > 0 && bc < 128 && records > 0) {
        d.size -= 128 - bc;
        d.sizeExact = true;
    }
    d.units = blocks->size();
    return d;
}

// Each block that is gone (a pair: the block, why), told in runs of one reason.
static QString goneText(const QVector<QPair<int, QString>> &gone) {
    QStringList parts;
    for (int k = 0; k < gone.size();) {
        int j = k;
        while (j + 1 < gone.size() && gone[j + 1].first == gone[j].first + 1 && gone[j + 1].second == gone[k].second)
            ++j;
        parts << (j == k ? QString("block %1 is %2").arg(gone[k].first).arg(gone[k].second)
                         : QString("blocks %1 to %2 are %3").arg(gone[k].first).arg(gone[j].first).arg(gone[k].second));
        k = j + 1;
    }
    return parts.join("; ");
}

QVector<dw::fs::Deleted> Volume::deletedFiles() const {
    QVector<dw::fs::Deleted> out;
    if (!m_img) return out;
    const Format &f = m_fmt;
    const QVector<bool> used = allocation();
    QHash<int, QString> live;                                // block -> "USER:NAME" of the live file holding it
    for (const File &file : m_files)
        for (int ei : file.entries) {
            const auto blocks = entryBlocks(m_dir[ei]);
            for (int b : blocks)
                if (b > 0 && b <= f.dsm && !live.contains(b))
                    live.insert(b, QString("%1:%2").arg(file.user).arg(file.name));
        }

    QVector<DeletedGroup> groups;
    const DeletedExtents extents = deletedExtents();         // by name, as the map takes them
    for (auto it = extents.begin(); it != extents.end(); ++it) addDeletedGroups(it.key(), it.value(), &groups);
    QVector<QVector<int>> blocks(groups.size());             // each group's
    QHash<int, QVector<int>> claims;                         // block -> the groups naming it
    for (int g = 0; g < groups.size(); ++g) {
        out << describeDeleted(groups[g], &blocks[g]);
        for (int b : std::as_const(blocks[g])) claims[b] << g;
    }

    // why a block of group g can't be had back; empty: it can
    const auto whyGone = [&](int b, int g) {
        if (b < f.dirBlocks || b > f.dsm) return QString("outside the data area");
        if (used[b]) return live.contains(b) ? "now part of " + live.value(b) : QString("in use");
        const auto claimants = claims.value(b);
        for (int other : claimants)
            if (other != g) return "also named by the deleted file " + nameFrom11(groups[other].n11);
        return QString();
    };
    for (int g = 0; g < groups.size(); ++g) {
        QVector<QPair<int, QString>> gone;
        for (int b : std::as_const(blocks[g])) {
            const QString why = whyGone(b, g);
            if (!why.isEmpty()) gone << qMakePair(b, why);
        }
        out[g].why = groups[g].why.isEmpty() ? goneText(gone) : groups[g].why;
        out[g].restorable = out[g].why.isEmpty();
    }
    return out;
}

bool Volume::undelete(const QString &key, int user, const QString &nameIn, QString *err) {
    if (!m_img) { *err = "no disc"; return false; }
    const QString name = m_extraNameChars.contains('a') ? nameIn : nameIn.toUpper();
    QString why;
    if (!validName(name, &why, m_extraNameChars)) { *err = name + ": " + why; return false; }
    const int maxUser = m_fmt.os == Os::V3 ? 15 : 31;
    if (user < 0 || user > maxUser) { *err = QString("user number %1 is out of range (0-%2)").arg(user).arg(maxUser); return false; }
    QVector<int> entries;
    const auto parts = key.split(',');
    for (const QString &part : parts) {
        bool ok = false;
        const int ei = part.section('=', 0, 0).toInt(&ok);
        if (!ok || ei < 0 || ei >= m_dir.size() || m_dir[ei] != QByteArray::fromHex(part.section('=', 1).toLatin1())) {
            *err = "its directory entries have changed since it was listed";
            return false;
        }
        entries << ei;
    }
    dw::fs::Deleted d;
    const auto deleted = deletedFiles();
    for (const dw::fs::Deleted &x : deleted) if (x.key == key) d = x;
    if (d.key.isEmpty()) { *err = "it is no longer a deleted file of this disc"; return false; }
    if (!d.restorable) { *err = "it can't be restored whole: " + d.why; return false; }
    if (indexOf(user, name) >= 0) {
        *err = QString("%1 already exists in user %2").arg(name, QString::number(user));
        return false;
    }
    const QByteArray n11 = name11(name);
    for (int ei : std::as_const(entries)) {
        QByteArray e = m_dir[ei];
        e[0] = char(user);
        for (int k = 0; k < 11; ++k) e[1 + k] = char((quint8(e[1 + k]) & 0x80) | (quint8(n11[k]) & 0x7F));
        if (!writeEntry(ei, e, err)) return false;
    }
    QString e;
    if (!reload(&e)) { *err = e; return false; }
    return true;
}

bool Volume::eraseDeleted(int *entries, QString *err) {
    if (!m_img) { *err = "no disc"; return false; }
    const QByteArray blank(32, char(0xE5));
    for (int i = 0; i < m_dir.size(); ++i) {
        if (quint8(m_dir[i][0]) != 0xE5 || m_dir[i] == blank) continue;
        if (!writeEntry(i, blank, err)) return false;
        ++*entries;
        QByteArray sf;
        int so;
        if (stampSlot(i, &sf, &so) && sf.mid(so, 10).count('\0') != 10)
            if (!writeStamps(i, QDateTime(), QDateTime(), err)) return false;
    }
    QString e;
    if (!reload(&e)) { *err = e; return false; }
    return true;
}

} // namespace Cpm
