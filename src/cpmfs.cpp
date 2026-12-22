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
#include <diskwrangler/app/clock.h>

#include <QFileInfo>
#include <QMap>
#include <QSet>
#include <algorithm>

namespace Cpm {

QString attrString(quint16 a) {
    QStringList l;
    if (a & AttrRO) l << "R/O";
    if (a & AttrSYS) l << "SYS";
    if (a & AttrARC) l << "ARC";
    for (int k = 0; k < 4; ++k) if (a & (AttrF1 << k)) l << QString("F%1").arg(k + 1);
    return l.isEmpty() ? "-" : l.join(' ');
}

// ------------------------------------------------------------------------------------------- stamps

static int fromBcd(quint8 v, bool *ok) {
    if ((v & 0x0F) > 9 || (v >> 4) > 9) *ok = false;
    return (v >> 4) * 10 + (v & 0x0F);
}
static quint8 toBcd(int v) { return quint8((v / 10) << 4 | (v % 10)); }

QDateTime decodeStamp(const QByteArray &b, int off) {
    int days = quint8(b[off]) | quint8(b[off + 1]) << 8;
    if (days == 0) return QDateTime();
    bool ok = true;
    int hh = fromBcd(quint8(b[off + 2]), &ok), mm = fromBcd(quint8(b[off + 3]), &ok);
    if (!ok || hh > 23 || mm > 59) return QDateTime();
    return QDateTime(QDate(1977, 12, 31).addDays(days), QTime(hh, mm));
}

void encodeStamp(QByteArray *b, int off, const QDateTime &t) {
    qint64 days = t.isValid() ? QDate(1977, 12, 31).daysTo(t.date()) : 0;
    if (days < 1 || days > 65535) days = 0;
    (*b)[off] = char(days & 0xFF);
    (*b)[off + 1] = char(days >> 8);
    (*b)[off + 2] = char(days ? toBcd(t.time().hour()) : 0);
    (*b)[off + 3] = char(days ? toBcd(t.time().minute()) : 0);
}

// ------------------------------------------------------------------------------------------- names

static const QString &nameChars() {
    static const QString chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!#$%&'()-@^`{}~+";
    return chars;
}

QString Volume::toCpmName(const QString &hostName, const QString &extra) {
    QString n = QFileInfo(hostName).fileName();
    if (!extra.contains('a')) n = n.toUpper();           // a disc that takes lower-case names (extra has a-z) keeps the case
    int dot = n.lastIndexOf('.');
    QString base = dot <= 0 ? n : n.left(dot), ext = dot <= 0 ? QString() : n.mid(dot + 1);
    auto clean = [&extra](const QString &s, int max) {
        QString o;
        for (QChar c : s) {
            if (o.size() >= max) break;
            if (c == ' ') continue;
            o += nameChars().contains(c) || extra.contains(c) ? c : QChar('-');
        }
        return o;
    };
    base = clean(base, 8);
    ext = clean(ext, 3);
    if (base.isEmpty()) base = "FILE";
    return ext.isEmpty() ? base : base + "." + ext;
}

bool Volume::validName(const QString &name, QString *why, const QString &extra) {
    int dot = name.indexOf('.');
    QString base = dot < 0 ? name : name.left(dot), ext = dot < 0 ? QString() : name.mid(dot + 1);
    if (base.isEmpty()) { *why = "the name is empty"; return false; }
    if (base.size() > 8) { *why = "the name part is longer than 8 characters"; return false; }
    if (ext.size() > 3 || ext.contains('.')) { *why = "the extension is longer than 3 characters"; return false; }
    const QString chars = base + ext;
    for (QChar c : chars)
        if (!nameChars().contains(c) && !extra.contains(c)) {
            *why = QString("'%1' is not allowed in a CP/M name (use A-Z, 0-9 and %2)").arg(c).arg(nameChars().mid(36));
            return false;
        }
    return true;
}

QByteArray Volume::name11(const QString &name) {
    int dot = name.lastIndexOf('.');
    QByteArray base = (dot < 0 ? name : name.left(dot)).toLatin1().left(8);
    QByteArray ext = (dot < 0 ? QString() : name.mid(dot + 1)).toLatin1().left(3);
    base.append(QByteArray(8 - base.size(), ' '));
    ext.append(QByteArray(3 - ext.size(), ' '));
    return base + ext;
}

QString Volume::nameFrom11(const QByteArray &n11) {
    QString base = QString::fromLatin1(n11.left(8)), ext = QString::fromLatin1(n11.mid(8, 3));
    while (base.endsWith(' ')) base.chop(1);
    while (ext.endsWith(' ')) ext.chop(1);
    return ext.isEmpty() ? base : base + "." + ext;
}

// ------------------------------------------------------------------------------------------- raw access

bool readLogical(dw::device::Container *img, const Format &fmt, qint64 off, int len, QByteArray *out, QString *err) {
    out->clear();
    const int sl = fmt.seclen;
    qint64 abs = qint64(fmt.dataStart) * sl + off;
    QByteArray s;
    while (len > 0) {
        int lsec = int(abs / sl), within = int(abs % sl);
        int c, h, i;
        if (!fmt.locate(lsec, &c, &h, &i)) { *err = "read beyond the end of the disc"; return false; }
        if (!img->read(c, h, i, &s) || s.size() != sl) {
            *err = QString("cannot read logical sector %1 (cylinder %2 head %3, sector %4 on the track)").arg(lsec).arg(c).arg(h).arg(i + 1);
            return false;
        }
        if (fmt.complement) invertBytes(&s);
        int n = qMin(len, sl - within);
        out->append(s.constData() + within, n);
        abs += n;
        len -= n;
    }
    return true;
}

bool writeLogical(dw::device::Container *img, const Format &fmt, qint64 off, const QByteArray &data, QString *err) {
    const int sl = fmt.seclen;
    qint64 abs = qint64(fmt.dataStart) * sl + off;
    int pos = 0;
    QByteArray s;
    while (pos < data.size()) {
        int lsec = int(abs / sl), within = int(abs % sl);
        int c, h, i;
        if (!fmt.locate(lsec, &c, &h, &i)) { *err = "write beyond the end of the disc"; return false; }
        int n = qMin(data.size() - pos, sl - within);
        // a sector of another size is not one the filesystem can hold (a Sharp MZ's 256-byte boot track among 512-byte
        // ones): writing a whole sector there would change what isn't ours (and a part one fails to read below)
        if (const dw::device::Sector *ps = img->sector(c, h, i); ps && ps->size != sl) {
            *err = QString("logical sector %1 (cylinder %2 head %3, sector %4 on the track) is %5 bytes, not %6: it is not the filesystem's")
                       .arg(lsec).arg(c).arg(h).arg(i + 1).arg(ps->size).arg(sl);
            return false;
        }
        if (n < sl) {
            if (!img->read(c, h, i, &s) || s.size() != sl) { *err = QString("cannot read logical sector %1").arg(lsec); return false; }
            if (fmt.complement) invertBytes(&s);
        } else {
            s = QByteArray(sl, '\0');
        }
        s.replace(within, n, data.mid(pos, n));
        if (fmt.complement) invertBytes(&s);                        // stored inverted
        if (!img->write(c, h, i, s, err)) return false;
        abs += n;
        pos += n;
    }
    return true;
}

bool Volume::readBytes(qint64 off, int len, QByteArray *out, QString *err) const { return readLogical(m_img, m_fmt, off, len, out, err); }
bool Volume::writeBytes(qint64 off, const QByteArray &data, QString *err) { return writeLogical(m_img, m_fmt, off, data, err); }

// ------------------------------------------------------------------------------------------- directory

bool Volume::attach(dw::device::Container *img, const Format &f, QString *err) {
    m_img = img;
    m_fmt = f;
    if (f.torch) { m_img = nullptr; if (err) *err = "a Torch CP/N disc is a Torch::Fs, not a CP/M directory: use Cpm::openStore"; return false; }
    if (!m_fmt.derived && !m_fmt.derive(err)) { m_img = nullptr; return false; }
    if (!parse(err)) { m_img = nullptr; return false; }
    return true;
}

std::unique_ptr<Store> openStore(dw::device::Container *img, const Format &f, QString *err) {
    if (f.torch) {
        std::unique_ptr<Torch::Fs> t(new Torch::Fs);
        if (!t->attach(img, f, err)) return nullptr;
        return std::unique_ptr<Store>(std::move(t));
    }
    std::unique_ptr<Volume> v(new Volume);
    if (!v->attach(img, f, err)) return nullptr;
    return std::unique_ptr<Store>(std::move(v));
}

bool Volume::reload(QString *err) {
    QString e;
    bool ok = parse(&e);
    if (!ok && err) *err = e;
    return ok;
}

bool Volume::isFileEntry(quint8 st) const { return st <= 15 || (st <= 31 && m_fmt.os != Os::V3); }

// An entry with a user number but a name no CP/M could have made (control characters) and nothing in it - no
// records, no blocks. Seen as the first entry of one real Acorn Z80 disc (Colossal Cave; not on Acorn's own
// discs), probably leftover junk. It isn't listed as a file, its slot is never reused, and it is left as it is.
bool Volume::inertEntry(const QByteArray &e) const {
    if (!isFileEntry(quint8(e[0])) || quint8(e[15]) != 0) return false;
    for (int k = 16; k < 32; ++k) if (e[k]) return false;
    for (int k = 1; k <= 11; ++k) if ((quint8(e[k]) & 0x7F) < 0x20) return true;
    return false;
}

int Volume::logicalExtent(const QByteArray &e) const { return (quint8(e[14]) & 0x3F) * 32 + (quint8(e[12]) & 0x1F); }

int Volume::recordsIn(const QByteArray &e) const {
    return (quint8(e[12]) & m_fmt.exm) * 128 + qMin(int(quint8(e[15])), 128);
}

QVector<int> Volume::entryBlocks(const QByteArray &e) const {
    QVector<int> b;
    if (m_fmt.ptr16) for (int k = 0; k < 8; ++k) b.append(quint8(e[16 + 2 * k]) | quint8(e[17 + 2 * k]) << 8);
    else for (int k = 0; k < 16; ++k) b.append(quint8(e[16 + k]));
    return b;
}

bool Volume::stampSlot(int entry, QByteArray *sfcb, int *slotOffset) const {
    if (!m_stamps || (entry & 3) == 3) return false;
    int si = entry | 3;
    if (si >= m_dir.size() || quint8(m_dir[si][0]) != 0x21) return false;
    *sfcb = m_dir[si];
    *slotOffset = 1 + 10 * (entry & 3);
    return true;
}

bool Volume::parse(QString *err) {
    m_files.clear();
    m_dir.clear();
    m_label = Label();
    m_stamps = false;
    m_misfit = misfitBlocks();
    QByteArray raw;
    if (!readBytes(0, m_fmt.maxdir * 32, &raw, err)) return false;
    for (int i = 0; i < m_fmt.maxdir; ++i) m_dir.append(raw.mid(i * 32, 32));
    for (int i = 3; i < m_dir.size(); i += 4) if (quint8(m_dir[i][0]) == 0x21) m_stamps = true;
    for (int i = 0; i < m_dir.size(); ++i) {
        const QByteArray &e = m_dir[i];
        if (quint8(e[0]) == 0x20 && !m_label.present) {
            m_label.present = true;
            m_label.index = i;
            QByteArray n = e.mid(1, 11);
            for (char &c : n) c = char(c & 0x7F);
            m_label.name = nameFrom11(n);
            m_label.mode = quint8(e[12]);
            m_label.created = decodeStamp(e, 24);
            m_label.updated = decodeStamp(e, 28);
        }
    }
    QMap<QByteArray, File> byKey;
    QMap<QByteArray, QVector<QPair<int, int>>> ext;      // key -> (logical extent, entry)
    for (int i = 0; i < m_dir.size(); ++i) {
        const QByteArray &e = m_dir[i];
        quint8 st = quint8(e[0]);
        if (!isFileEntry(st) || inertEntry(e)) continue;
        QByteArray n = e.mid(1, 11);
        for (char &c : n) c = char(c & 0x7F);
        QByteArray k = QByteArray(1, char(st)) + n;
        if (!byKey.contains(k)) {
            File f;
            f.user = st;
            f.name11 = n;
            f.name = nameFrom11(n);
            byKey[k] = f;
        }
        ext[k].append(qMakePair(logicalExtent(e), i));
    }
    for (auto it = byKey.begin(); it != byKey.end(); ++it) {
        File &f = it.value();
        auto &l = ext[it.key()];
        std::sort(l.begin(), l.end());
        int prev = -1;
        for (const auto &p : l) {
            f.entries.append(p.second);
            if (p.first == prev) f.problem = QString("two directory entries for extent %1").arg(p.first);
            prev = p.first;
        }
        const QByteArray &first = m_dir[l.first().second];
        f.attrs = quint16(((quint8(first[9]) & 0x80) ? AttrRO : 0) | ((quint8(first[10]) & 0x80) ? AttrSYS : 0) |
                          ((quint8(first[11]) & 0x80) ? AttrARC : 0));
        for (int k = 0; k < 4; ++k) if (quint8(first[1 + k]) & 0x80) f.attrs |= quint16(AttrF1 << k);
        qint64 recs = 0;
        for (const auto &p : l) {
            const QByteArray &e = m_dir[p.second];
            qint64 end = qint64(p.first & ~m_fmt.exm) * 128 + recordsIn(e);
            recs = qMax(recs, end);
            const auto blocks = entryBlocks(e);
            for (int b : blocks) if (b) f.blocks++;
        }
        f.records = recs;
        f.size = recs * 128;
        const QByteArray &last = m_dir[l.last().second];
        int bc = quint8(last[13]);
        // The last record's byte count (CP/M 3; cpmtools writes it for every format; CP/M 2.2 leaves it 0)
        if (bc > 0 && bc < 128 && recs > 0) { f.size -= 128 - bc; f.exactSize = true; }
        // a gap between extents (that isn't a whole-extent hole) usually means a lost directory entry
        int expectEntries = int((recs + (m_fmt.exm + 1) * 128 - 1) / ((m_fmt.exm + 1) * 128));
        if (f.problem.isEmpty() && recs > 0 && l.size() < expectEntries)
            f.problem = QString("%1 of %2 directory entries present").arg(l.size()).arg(expectEntries);
        QByteArray sf;
        int so;
        if (stampSlot(l.first().second, &sf, &so)) {
            QDateTime a = decodeStamp(sf, so), u = decodeStamp(sf, so + 4);
            if (m_label.present && (m_label.mode & 0x40)) f.accessed = a; else f.created = a;
            f.updated = u;
        }
        m_files.append(f);
    }
    std::sort(m_files.begin(), m_files.end(), [](const File &a, const File &b) {
        if (a.user != b.user) return a.user < b.user;
        return a.name < b.name;
    });
    return true;
}

int Store::indexOf(int user, const QString &name) const {
    QByteArray n = Volume::name11(name);
    const QVector<File> &fs = files();
    for (int i = 0; i < fs.size(); ++i)
        if (fs[i].user == user && fs[i].name11 == n) return i;
    return -1;
}

QVector<int> Store::usersInUse() const {
    QVector<int> u;
    for (const File &f : files()) if (!u.contains(f.user)) u.append(f.user);
    std::sort(u.begin(), u.end());
    return u;
}

bool Volume::readFile(const File &f, QByteArray *out, QString *err) const {
    QByteArray d(int(f.records * 128), '\0');
    for (int ei : f.entries) {
        const QByteArray &e = m_dir[ei];
        qint64 base = qint64(logicalExtent(e) & ~m_fmt.exm) * 16384;
        int bytes = recordsIn(e) * 128;
        QVector<int> bl = entryBlocks(e);
        for (int k = 0; k < bl.size(); ++k) {
            int pos = k * m_fmt.blocksize;
            if (pos >= bytes) break;
            int n = qMin(m_fmt.blocksize, bytes - pos);
            if (bl[k] == 0) continue;                       // a hole: reads as zeros here
            if (bl[k] > m_fmt.dsm) {
                *err = QString("%1: block %2 is beyond the end of the disc").arg(f.name, QString::number(bl[k]));
                return false;
            }
            QByteArray chunk;
            if (!readBytes(qint64(bl[k]) * m_fmt.blocksize, n, &chunk, err)) { *err = f.name + ": " + *err; return false; }
            if (base + pos + n > d.size()) d.resize(int(base + pos + n));
            d.replace(int(base + pos), n, chunk);
        }
    }
    *out = d.left(int(f.size));
    return true;
}

// ------------------------------------------------------------------------------------------- free space

QVector<bool> Volume::misfitBlocks() const {
    const Format &f = m_fmt;
    QVector<bool> out(f.dsm + 1, false);
    if (!m_img || f.dsm < 0) return out;
    const int sl = f.seclen, bs = f.blocksize;
    for (int b = 0; b <= f.dsm; ++b)
        for (int s = int(qint64(b) * bs / sl); s <= int((qint64(b + 1) * bs - 1) / sl) && !out[b]; ++s) {
            int c, h, i;
            if (!f.locate(f.dataStart + s, &c, &h, &i)) continue;
            const dw::device::Sector *ps = m_img->sector(c, h, i);
            if (ps && ps->size != sl) out[b] = true;
        }
    return out;
}

QVector<bool> Volume::allocation() const {
    QVector<bool> used(m_fmt.dsm + 1, false);
    for (int b = 0; b < m_misfit.size() && b <= m_fmt.dsm; ++b) if (m_misfit[b]) used[b] = true;
    for (int b = 0; b < m_fmt.dirBlocks && b <= m_fmt.dsm; ++b) used[b] = true;
    for (const QByteArray &e : m_dir) {
        if (!isFileEntry(quint8(e[0]))) continue;
        const auto blocks = entryBlocks(e);
        for (int b : blocks) if (b > 0 && b <= m_fmt.dsm) used[b] = true;
    }
    return used;
}

int Volume::freeBlocks() const {
    int n = 0;
    const auto used = allocation();
    for (bool u : used) if (!u) ++n;
    return n;
}

bool Volume::freeSlot(int i) const { return quint8(m_dir[i][0]) == 0xE5 && !(m_stamps && (i & 3) == 3); }

int Volume::freeEntries() const {
    int n = 0;
    for (int i = 0; i < m_dir.size(); ++i) if (freeSlot(i)) ++n;
    return n;
}

int Volume::usedEntries() const {
    int n = 0;
    for (const QByteArray &e : m_dir) if (isFileEntry(quint8(e[0]))) ++n;
    return n;
}

bool Volume::labelAllowed() const {
    return m_label.present || m_fmt.os == Os::V3 || m_fmt.os == Os::Zsys;
}

QString Volume::stampKinds() const {
    if (!m_stamps) return QString();
    if (m_fmt.os == Os::P2dos || m_fmt.os == Os::Zsys || !m_label.present) return m_label.present ? "create, update" : "slots present, not enabled";
    QStringList l;
    if (m_label.mode & 0x10) l << "create";
    if (m_label.mode & 0x40) l << "access";
    if (m_label.mode & 0x20) l << "update";
    return l.isEmpty() ? QString("slots present, not enabled") : l.join(", ");
}

// ------------------------------------------------------------------------------------------- the disc map

// The reserved area (boot tracks or sectors) as system: whole physical tracks when the format reserves whole tracks
// (track 0 may have a shape of its own, so its sectors are counted from the container), else sector by sector.
static void markReserved(dw::fs::UsageSink *sink, const Format &f, const dw::device::Container *img) {
    QSet<quint64> tracks;
    for (int lsec = f.offsetSectors; lsec < f.dataStart; ++lsec) {
        int c, h, i;
        if (!f.locate(lsec, &c, &h, &i)) continue;
        if (f.bootsec >= 0) { sink->markSector(c, h, i, dw::fs::Use::System); continue; }
        const quint64 key = quint64(quint32(c)) << 8 | quint64(h & 0xFF);
        if (tracks.contains(key)) continue;
        tracks.insert(key);
        for (int k = 0; k < img->sectorCount(c, h); ++k) sink->markSector(c, h, k, dw::fs::Use::System);
    }
}

void Volume::usage(dw::fs::UsageSink *sink) const {
    using dw::fs::Use;
    if (!m_img) return;
    const Format &f = m_fmt;
    const int sl = f.seclen, bs = f.blocksize;
    sink->setUnitName("block");
    markReserved(sink, f, m_img);
    // A track the data area falls on whose sectors are of another size is not the filesystem's (CP/M couldn't read
    // or write it): the whole track is system, never free (a Sharp MZ-80B / MZ-2000 disc read outback puts its last
    // logical track on cylinder 0 side 1, the 256-byte IPL boot track), and none of its sectors is a block's.
    QSet<quint64> odd;
    auto trackKey = [](int c, int h) { return quint64(quint32(c)) << 8 | quint64(h & 0xFF); };
    for (int b = 0; b <= f.dsm && b < m_misfit.size(); ++b) {
        if (!m_misfit[b]) continue;
        for (int s = int(qint64(b) * bs / sl); s <= int((qint64(b + 1) * bs - 1) / sl); ++s) {
            int c, h, i;
            if (!f.locate(f.dataStart + s, &c, &h, &i)) continue;
            const dw::device::Sector *ps = m_img->sector(c, h, i);
            if (!ps || ps->size == sl || odd.contains(trackKey(c, h))) continue;
            odd.insert(trackKey(c, h));
            for (int k = 0; k < m_img->sectorCount(c, h); ++k) sink->markSector(c, h, k, Use::System);
        }
    }
    auto ours = [&](int c, int h, int) { return !odd.contains(trackKey(c, h)); };
    // block b covers the data area's sectors first(b) to last(b) (a sector may hold more than one block)
    auto firstSec = [&](int b) { return int(qint64(b) * bs / sl); };
    auto lastSec = [&](int b) { return int((qint64(b + 1) * bs - 1) / sl); };
    auto markBlock = [&](int b, Use u, int owner) {
        for (int s = firstSec(b); s <= lastSec(b); ++s) {
            int c, h, i;
            if (f.locate(f.dataStart + s, &c, &h, &i) && ours(c, h, i)) sink->markSector(c, h, i, u, owner, b);
        }
    };
    const QVector<bool> used = allocation();
    // a sector is free only if every block in it is
    const int dataSecs = lastSec(f.dsm) + 1;
    QVector<bool> secFree(dataSecs, true);
    for (int b = 0; b <= f.dsm; ++b)
        if (used[b]) for (int s = firstSec(b); s <= lastSec(b); ++s) secFree[s] = false;
    auto markFreeBlock = [&](int b, int deleted) {
        for (int s = firstSec(b); s <= lastSec(b); ++s) {
            int c, h, i;
            if (secFree[s] && f.locate(f.dataStart + s, &c, &h, &i) && ours(c, h, i)) sink->markFreeSector(c, h, i, {}, deleted, b);
        }
    };
    for (int b = 0; b < f.dirBlocks && b <= f.dsm; ++b) markBlock(b, Use::Directory, -1);
    for (const File &file : m_files) {
        const int owner = sink->owner(dw::fs::Path({userLevel(file.user), file.name}));
        for (int ei : file.entries) {
            const auto blocks = entryBlocks(m_dir[ei]);
            for (int b : blocks)
                if (b >= f.dirBlocks && b <= f.dsm) markBlock(b, Use::File, owner);
        }
    }
    for (int b = 0; b <= f.dsm; ++b) if (!used[b]) markFreeBlock(b, -1);

    // deleted extents, put together by name, each in the order of its logical extents
    QMap<QByteArray, QVector<QPair<int, int>>> deleted;    // name -> (logical extent, entry)
    for (int i = 0; i < m_dir.size(); ++i) {
        const QByteArray &e = m_dir[i];
        if (quint8(e[0]) != 0xE5 || e.count(char(0xE5)) == e.size() || quint8(e[15]) > 0x80) continue;
        QByteArray n = e.mid(1, 11);
        bool printable = true;
        for (char &c : n) { c = char(c & 0x7F); if (quint8(c) < 0x20 || c == 0x7F) printable = false; }
        if (!printable || n.trimmed().isEmpty()) continue;
        deleted[n].append(qMakePair(logicalExtent(e), i));
    }
    for (auto it = deleted.begin(); it != deleted.end(); ++it) {
        std::sort(it.value().begin(), it.value().end());
        const QString name = nameFrom11(it.key());
        int owner = -1;
        for (const auto &x : std::as_const(it.value())) {
            const QByteArray &e = m_dir[x.second];
            const int need = (recordsIn(e) * 128 + bs - 1) / bs;
            const QVector<int> bl = entryBlocks(e);
            for (int k = 0; k < need && k < bl.size(); ++k) {
                const int b = bl[k];
                if (b < f.dirBlocks || b > f.dsm || used[b]) continue;
                if (owner < 0) owner = sink->owner(dw::fs::Path({"?", name}), name + " (deleted)", true);
                markFreeBlock(b, owner);
            }
        }
    }
}

// ------------------------------------------------------------------------------------------- undelete

QVector<dw::fs::Deleted> Volume::deletedFiles() const {
    QVector<dw::fs::Deleted> out;
    if (!m_img) return out;
    const Format &f = m_fmt;
    const QVector<bool> used = allocation();
    QHash<int, QString> live;                              // block -> "USER:NAME" of the live file holding it
    for (const File &file : m_files)
        for (int ei : file.entries) {
            const auto blocks = entryBlocks(m_dir[ei]);
            for (int b : blocks)
                if (b > 0 && b <= f.dsm && !live.contains(b)) live.insert(b, QString("%1:%2").arg(file.user).arg(file.name));
        }
    // deleted extents by name, as the map takes them
    QMap<QByteArray, QVector<QPair<int, int>>> groups;     // name -> (logical extent, entry)
    for (int i = 0; i < m_dir.size(); ++i) {
        const QByteArray &e = m_dir[i];
        if (quint8(e[0]) != 0xE5 || e.count(char(0xE5)) == e.size() || quint8(e[15]) > 0x80) continue;
        QByteArray n = e.mid(1, 11);
        bool printable = true;
        for (char &c : n) { c = char(c & 0x7F); if (quint8(c) < 0x20 || c == 0x7F) printable = false; }
        if (!printable || n.trimmed().isEmpty()) continue;
        groups[n].append(qMakePair(logicalExtent(e), i));
    }
    struct Cand { QByteArray n11; QVector<int> entries; QString why; };
    QVector<Cand> cands;
    for (auto it = groups.begin(); it != groups.end(); ++it) {
        QVector<QPair<int, int>> l = it.value();
        std::sort(l.begin(), l.end());
        bool dup = false, allFirst = true;
        for (int k = 0; k < l.size(); ++k) {
            if (k > 0 && l[k].first / (f.exm + 1) == l[k - 1].first / (f.exm + 1)) dup = true;
            if (l[k].first / (f.exm + 1) != 0) allFirst = false;
        }
        if (dup && allFirst) {                             // several one-extent files of one name: each on its own
            for (const auto &x : std::as_const(l)) cands << Cand{it.key(), {x.second}, QString()};
            continue;
        }
        Cand c{it.key(), {}, QString()};
        for (const auto &x : std::as_const(l)) c.entries << x.second;
        if (dup)
            c.why = QString("%1 deleted entries of this name repeat extent numbers, so which belong together can't be told")
                        .arg(l.size());
        else
            for (int k = 0; k < l.size() && c.why.isEmpty(); ++k)
                if (l[k].first / (f.exm + 1) != k)
                    c.why = k == 0 ? QString("its first extent is gone (its directory entry was used again)")
                                   : QString("its extent %1 is gone (its directory entry was used again)").arg(k);
        cands << c;
    }
    QHash<int, QVector<int>> claims;                       // block -> the candidates naming it
    for (int ci = 0; ci < cands.size(); ++ci) {
        QSet<int> mine;
        for (int ei : std::as_const(cands[ci].entries)) {
            const auto blocks = entryBlocks(m_dir[ei]);
            for (int b : blocks) if (b > 0) mine.insert(b);
        }
        for (int b : mine) claims[b] << ci;
    }
    for (int ci = 0; ci < cands.size(); ++ci) {
        const Cand &c = cands[ci];
        dw::fs::Deleted d;
        d.name = nameFrom11(c.n11);
        d.owner = dw::fs::Path({"?", d.name});
        d.askUser = true;
        d.user = 0;
        QStringList key;
        qint64 records = 0;
        QVector<int> blocks;
        int lastEntry = c.entries.value(0), lastExtent = -1;
        for (int ei : c.entries) {
            const QByteArray &e = m_dir[ei];
            key << QString("%1=%2").arg(ei).arg(QString::fromLatin1(e.toHex()));
            records = qMax(records, qint64(logicalExtent(e) & ~f.exm) * 128 + recordsIn(e));   // as parse() counts a file's
            if (logicalExtent(e) > lastExtent) { lastExtent = logicalExtent(e); lastEntry = ei; }
            const auto pointers = entryBlocks(e);
            for (int b : pointers) if (b > 0 && !blocks.contains(b)) blocks << b;
        }
        d.key = key.join(',');
        d.size = records * 128;
        d.sizeExact = false;
        const int bc = quint8(m_dir[lastEntry][13]);       // the last record's byte count, where it was kept
        if (bc > 0 && bc < 128 && records > 0) { d.size -= 128 - bc; d.sizeExact = true; }
        d.units = blocks.size();
        d.why = c.why;
        if (d.why.isEmpty()) {
            // the blocks that are gone, in runs of one reason
            QStringList parts;
            QVector<QPair<int, QString>> gone;
            std::sort(blocks.begin(), blocks.end());
            for (int b : std::as_const(blocks)) {
                QString r;
                if (b < f.dirBlocks || b > f.dsm) r = "outside the data area";
                else if (used[b]) r = live.contains(b) ? "now part of " + live.value(b) : QString("in use");
                else if (claims.value(b).size() > 1) {
                    const auto claimants = claims.value(b);
                    for (int other : claimants)
                        if (other != ci) { r = "also named by the deleted file " + nameFrom11(cands[other].n11); break; }
                }
                if (!r.isEmpty()) gone << qMakePair(b, r);
            }
            for (int k = 0; k < gone.size();) {
                int j = k;
                while (j + 1 < gone.size() && gone[j + 1].first == gone[j].first + 1 && gone[j + 1].second == gone[k].second) ++j;
                parts << (j == k ? QString("block %1 is %2").arg(gone[k].first).arg(gone[k].second)
                                 : QString("blocks %1 to %2 are %3").arg(gone[k].first).arg(gone[j].first).arg(gone[k].second));
                k = j + 1;
            }
            d.why = parts.join("; ");
        }
        d.restorable = d.why.isEmpty();
        out << d;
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

// ------------------------------------------------------------------------------------------- check

Report Volume::check() const {
    Report r;
    QMap<int, QString> owner;              // block -> "USER:NAME"
    for (int i = 0; i < m_dir.size(); ++i) {
        const QByteArray &e = m_dir[i];
        quint8 st = quint8(e[0]);
        if (st == 0xE5) continue;
        if (st == 0x21) {
            if ((i & 3) != 3) r.warnings << QString("entry %1: a time stamp entry that is not in a fourth slot").arg(i);
            continue;
        }
        if (st == 0x20) continue;
        if (!isFileEntry(st)) {
            if (st >= 16 && st <= 31 && m_fmt.os == Os::V3) continue;    // CP/M 3 password entry
            r.errors << QString("entry %1: status byte %2 is not a user number, label, stamp or free entry").arg(i).arg(st, 2, 16, QChar('0'));
            continue;
        }
        if (inertEntry(e)) {
            r.warnings << QString("entry %1 is not a file (a name with control characters and no data): left as it is").arg(i);
            continue;
        }
        QByteArray n = e.mid(1, 11), masked = n;
        for (char &c : masked) c = char(c & 0x7F);
        QString shown = QString("%1:%2").arg(st).arg(nameFrom11(masked));
        for (char c : std::as_const(n))
            if ((c & 0x7F) < 0x20) { r.errors << QString("entry %1: the name has control characters").arg(i); break; }
        const QString entry = QString("entry %1 (%2)").arg(QString::number(i), shown);
        if (quint8(e[15]) > 0x80)
            r.errors << entry + QString(": record count %1 is more than 128").arg(quint8(e[15]));
        if (quint8(e[12]) & 0xE0)
            r.warnings << entry + QString(": extent byte %1 has its top bits set")
                                      .arg(quint8(e[12]), 2, 16, QChar('0'));
        QVector<int> bl = entryBlocks(e);
        int nz = 0;
        for (int b : std::as_const(bl)) {
            if (!b) continue;
            ++nz;
            if (b > m_fmt.dsm) {
                r.errors << entry + QString(": block %1 is beyond the end of the disc (%2 blocks)")
                                        .arg(b).arg(m_fmt.dsm + 1);
                continue;
            }
            if (b < m_fmt.dirBlocks) { r.errors << entry + QString(": block %1 is in the directory").arg(b); continue; }
            if (owner.contains(b)) r.errors << QString("block %1 is used by both %2 and %3").arg(b).arg(owner[b], shown);
            else owner[b] = shown;
        }
        int need = (recordsIn(e) * 128 + m_fmt.blocksize - 1) / m_fmt.blocksize;
        if (nz > need) r.warnings << entry + QString(": %1 blocks allocated for %2 records").arg(nz).arg(recordsIn(e));
        else if (nz < need)
            r.warnings << entry + QString(": %1 records but only %2 blocks (a sparse file?)").arg(recordsIn(e)).arg(nz);
    }
    for (const File &f : m_files)
        if (!f.problem.isEmpty()) {
            if (f.problem.startsWith("two")) r.errors << QString("%1:%2: %3").arg(f.user).arg(f.name, f.problem);
            else r.warnings << QString("%1:%2: %3").arg(f.user).arg(f.name, f.problem);
        }
    return r;
}

// ------------------------------------------------------------------------------------------- changes

bool Volume::writeEntry(int index, const QByteArray &e, QString *err) {
    if (!writeBytes(qint64(index) * 32, e.left(32), err)) return false;
    m_dir[index] = e.left(32);
    return true;
}

bool Volume::writeStamps(int entry, const QDateTime &first, const QDateTime &update, QString *err) {
    QByteArray sf;
    int so;
    if (!stampSlot(entry, &sf, &so)) return true;
    bool p2 = m_fmt.os == Os::P2dos || m_fmt.os == Os::Zsys;
    bool doFirst = p2 || (m_label.present && (m_label.mode & 0x50));
    bool doUpdate = p2 || (m_label.present && (m_label.mode & 0x20));
    if (first.isValid() && !doFirst && !doUpdate) return true;
    if (!first.isValid()) {                     // clearing (file deleted)
        for (int k = 0; k < 10; ++k) sf[so + k] = 0;
    } else {
        if (doFirst) encodeStamp(&sf, so, first);
        if (doUpdate) encodeStamp(&sf, so + 4, update);
    }
    return writeEntry(entry | 3, sf, err);
}

// Changes. One that fails says why and stops: what it has staged is put back by the caller's dw::fs::Disc::transact,
// which then has every volume reload (step 6b: this class keeps no snapshot of its own).

bool Volume::addFile(int user, const QString &nameIn, const QByteArray &data, quint16 attrs, const QDateTime &when,
                     bool replace, QString *err) {
    QString name = m_extraNameChars.contains('a') ? nameIn : nameIn.toUpper(), why;   // a-z in the extras: lower-case names are kept
    if (!validName(name, &why, m_extraNameChars)) { *err = name + ": " + why; return false; }
    int maxUser = m_fmt.os == Os::V3 ? 15 : 31;
    if (user < 0 || user > maxUser) { *err = QString("user number %1 is out of range (0-%2)").arg(user).arg(maxUser); return false; }
    auto fail = [err](const QString &e) { *err = e; return false; };
    int ix = indexOf(user, name);
    if (ix >= 0) {
        if (!replace) return fail(QString("%1 already exists in user %2").arg(name, QString::number(user)));
        if (m_files[ix].attrs & AttrRO) return fail(QString("%1 is read-only").arg(name));
        QString e;
        if (!deleteFile(user, name, &e)) return fail(e);
    }
    const int bls = m_fmt.blocksize;
    qint64 records = (qint64(data.size()) + 127) / 128;
    int nblocks = int((qint64(data.size()) + bls - 1) / bls);
    qint64 recsPerEntry = qint64(m_fmt.exm + 1) * 128;
    int nentries = qMax(1, int((records + recsPerEntry - 1) / recsPerEntry));
    if (records > 65535LL * 128) return fail(name + ": too large for CP/M");
    QVector<bool> used = allocation();
    QVector<int> freeB;
    for (int b = 0; b < used.size() && freeB.size() < nblocks; ++b) if (!used[b]) freeB.append(b);
    if (freeB.size() < nblocks)
        return fail(QString("%1: the disc is full (%2K needed, %3K free)")
                        .arg(name, QString::number(qint64(nblocks) * bls / 1024), QString::number(freeBytes() / 1024)));
    QVector<int> freeSlotList;
    for (int i = 0; i < m_dir.size() && freeSlotList.size() < nentries; ++i) if (freeSlot(i)) freeSlotList.append(i);
    if (freeSlotList.size() < nentries) return fail(QString("%1: the directory is full").arg(name));

    QByteArray padded = data;
    padded.append(QByteArray(int(records * 128 - data.size()), char(0x1A)));
    for (int j = 0; j < nblocks; ++j) {
        QByteArray chunk = padded.mid(j * bls, bls);
        chunk.append(QByteArray(bls - chunk.size(), char(0xE5)));
        QString e;
        if (!writeBytes(qint64(freeB[j]) * bls, chunk, &e)) return fail(e);
    }
    QByteArray n11 = name11(name);
    for (int k = 0; k < nentries; ++k) {
        QByteArray e(32, '\0');
        e[0] = char(user);
        for (int c = 0; c < 11; ++c) e[1 + c] = n11[c];
        for (int b = 0; b < 4; ++b) if (attrs & (AttrF1 << b)) e[1 + b] = char(e[1 + b] | 0x80);
        if (attrs & AttrRO) e[9] = char(e[9] | 0x80);
        if (attrs & AttrSYS) e[10] = char(e[10] | 0x80);
        if (attrs & AttrARC) e[11] = char(e[11] | 0x80);
        qint64 recsHere = qMin(recsPerEntry, records - k * recsPerEntry);
        int lext;
        int rc;
        if (recsHere <= 0) { lext = k * (m_fmt.exm + 1); rc = 0; }
        else {
            int within = int((recsHere - 1) / 128);
            lext = k * (m_fmt.exm + 1) + within;
            rc = int(recsHere - qint64(within) * 128);
        }
        e[12] = char(lext & 0x1F);
        e[14] = char(lext >> 5);
        e[15] = char(rc);
        if (k == nentries - 1) e[13] = char(data.size() % 128);    // exact size, as CP/M 3 and cpmtools record it
        int perEntry = m_fmt.ptrsPerEntry;
        for (int p = 0; p < perEntry; ++p) {
            int bi = k * perEntry + p;
            if (bi >= nblocks) break;
            int b = freeB[bi];
            if (m_fmt.ptr16) { e[16 + 2 * p] = char(b & 0xFF); e[17 + 2 * p] = char(b >> 8); }
            else e[16 + p] = char(b);
        }
        QString er;
        if (!writeEntry(freeSlotList[k], e, &er)) return fail(er);
    }
    QDateTime t = when.isValid() ? when : dw::now();
    QString er;
    if (!writeStamps(freeSlotList[0], t, t, &er)) return fail(er);
    reload();
    return true;
}

bool Volume::deleteFile(int user, const QString &name, QString *err) {
    int ix = indexOf(user, name);
    if (ix < 0) { *err = QString("%1 is not in user %2").arg(name, QString::number(user)); return false; }
    auto fail = [err](const QString &e) { *err = e; return false; };
    File f = m_files[ix];
    for (int ei : std::as_const(f.entries)) {
        QByteArray e = m_dir[ei];
        e[0] = char(0xE5);
        QString er;
        if (!writeEntry(ei, e, &er)) return fail(er);
        if (!writeStamps(ei, QDateTime(), QDateTime(), &er)) return fail(er);
    }
    // CP/M 3 password entries for the same name go too
    for (int i = 0; i < m_dir.size(); ++i) {
        QByteArray e = m_dir[i];
        quint8 st = quint8(e[0]);
        if (m_fmt.os != Os::V3 || st != quint8(user + 16)) continue;
        QByteArray n = e.mid(1, 11);
        for (char &c : n) c = char(c & 0x7F);
        if (n != f.name11) continue;
        e[0] = char(0xE5);
        QString er;
        if (!writeEntry(i, e, &er)) return fail(er);
    }
    reload();
    return true;
}

bool Volume::rename(int user, const QString &name, int newUser, const QString &newNameIn, QString *err) {
    int ix = indexOf(user, name);
    if (ix < 0) { *err = QString("%1 is not in user %2").arg(name, QString::number(user)); return false; }
    QString newName = m_extraNameChars.contains('a') ? newNameIn : newNameIn.toUpper(), why;
    if (!validName(newName, &why, m_extraNameChars)) { *err = newName + ": " + why; return false; }
    int maxUser = m_fmt.os == Os::V3 ? 15 : 31;
    if (newUser < 0 || newUser > maxUser) { *err = QString("user number %1 is out of range (0-%2)").arg(newUser).arg(maxUser); return false; }
    int clash = indexOf(newUser, newName);
    if (clash >= 0 && clash != ix) {
        *err = QString("%1 already exists in user %2").arg(newName, QString::number(newUser));
        return false;
    }
    auto fail = [err](const QString &e) { *err = e; return false; };
    QByteArray n11 = name11(newName);
    File f = m_files[ix];
    for (int ei : std::as_const(f.entries)) {
        QByteArray e = m_dir[ei];
        e[0] = char(newUser);
        for (int c = 0; c < 11; ++c) e[1 + c] = char((quint8(e[1 + c]) & 0x80) | quint8(n11[c]));
        QString er;
        if (!writeEntry(ei, e, &er)) return fail(er);
    }
    reload();
    return true;
}

bool Volume::setAttrs(int user, const QString &name, quint16 attrs, QString *err) {
    int ix = indexOf(user, name);
    if (ix < 0) { *err = QString("%1 is not in user %2").arg(name, QString::number(user)); return false; }
    auto fail = [err](const QString &e) { *err = e; return false; };
    File f = m_files[ix];
    for (int ei : std::as_const(f.entries)) {
        QByteArray e = m_dir[ei];
        auto setBit = [&e](int at, bool on) { e[at] = char(on ? (quint8(e[at]) | 0x80) : (quint8(e[at]) & 0x7F)); };
        for (int b = 0; b < 4; ++b) setBit(1 + b, attrs & (AttrF1 << b));
        setBit(9, attrs & AttrRO);
        setBit(10, attrs & AttrSYS);
        setBit(11, attrs & AttrARC);
        QString er;
        if (!writeEntry(ei, e, &er)) return fail(er);
    }
    reload();
    return true;
}

bool Volume::setLabel(const QString &labelIn, QString *err) {
    if (!labelAllowed()) { *err = "disc labels are a CP/M 3 feature; this disc's format is CP/M 2.2"; return false; }
    QString label = labelIn.toUpper().trimmed(), why;
    if (!label.isEmpty() && !validName(label, &why, m_extraNameChars)) { *err = label + ": " + why; return false; }
    auto fail = [err](const QString &e) { *err = e; return false; };
    QByteArray n11 = name11(label.isEmpty() ? QString() : label);
    QString er;
    if (m_label.present) {
        QByteArray e = m_dir[m_label.index];
        for (int c = 0; c < 11; ++c) e[1 + c] = n11[c];
        encodeStamp(&e, 28, dw::now());
        if (!writeEntry(m_label.index, e, &er)) return fail(er);
    } else {
        int slot = -1;
        for (int i = 0; i < m_dir.size() && slot < 0; ++i) if (freeSlot(i)) slot = i;
        if (slot < 0) return fail("the directory is full");
        QByteArray e(32, '\0');
        e[0] = char(0x20);
        for (int c = 0; c < 11; ++c) e[1 + c] = n11[c];
        e[12] = char(0x01);
        encodeStamp(&e, 24, dw::now());
        encodeStamp(&e, 28, dw::now());
        if (!writeEntry(slot, e, &er)) return fail(er);
    }
    reload();
    return true;
}

bool Volume::initDirectory(bool stamps, const QString &labelName, QString *err) {
    auto fail = [err](const QString &e) { *err = e; return false; };
    QString er;
    for (int i = 0; i < m_fmt.maxdir; ++i) {
        QByteArray e(32, char(0xE5));
        if (stamps && (i & 3) == 3) { e = QByteArray(32, '\0'); e[0] = char(0x21); }
        if (stamps && i == 0) {
            e = QByteArray(32, '\0');
            e[0] = char(0x20);
            QByteArray n11 = name11(labelName.toUpper());
            for (int c = 0; c < 11; ++c) e[1 + c] = n11[c];
            e[12] = char(0x01 | 0x10 | 0x20);          // label exists, create and update stamps
            encodeStamp(&e, 24, dw::now());
            encodeStamp(&e, 28, dw::now());
        }
        if (!writeBytes(qint64(i) * 32, e, &er)) return fail(er);
    }
    if (!parse(&er)) return fail(er);
    return true;
}

// ------------------------------------------------------------------------------------------- new discs

int defaultImdMode(const Format &f) {
    if (f.imdMode >= 0) return f.imdMode;
    int trackBytes = f.seclen * f.sectrk;
    bool eightInch = (f.sectrk == 26 && f.seclen <= 256) || trackBytes >= 7680;    // 8" or high density
    if (f.fm || f.datarate == "SD") return eightInch ? 0 : 2;
    return eightInch ? 3 : 5;
}

// Cylinder 0's tracks of a format that gives track 0 a shape of its own: side 0's only, or each side's on a disc
// with a filesystem per side (Research Machines').
static bool ownTrack0(const Format &f, int c, int h) { return f.t0sectrk > 0 && c == 0 && (f.separateSides || h == 0); }

// The raw file of a disc of format f with cyls cylinders: each track's place in it, in the file's order (side after
// side for a disc with a filesystem per side, else cylinder by cylinder), with track 0 at its own size or padded with
// zeros to a full track.
struct RawSlot { int c, h; qint64 off, len; int nsec, seclen; };
static QVector<RawSlot> rawSlots(const Format &f, int cyls, bool padded) {
    QVector<RawSlot> v;
    qint64 off = 0;
    const qint64 full = qint64(f.sectrk) * f.seclen;
    auto add = [&](int c, int h) {
        RawSlot t{c, h, off, full, f.sectrk, f.seclen};
        if (ownTrack0(f, c, h)) {
            t.nsec = f.t0sectrk;
            t.seclen = f.t0seclen;
            t.len = padded ? qMax(full, qint64(t.nsec) * t.seclen) : qint64(t.nsec) * t.seclen;
        }
        off += t.len;
        v << t;
    };
    const int heads = qMax(1, f.physHeads);
    if (f.separateSides)
        for (int h = 0; h < heads; ++h)
            for (int c = 0; c < cyls; ++c) add(c, h);
    else
        for (int c = 0; c < cyls; ++c)
            for (int h = 0; h < heads; ++h) add(c, h);
    return v;
}

static qint64 rawSize(const QVector<RawSlot> &v) { return v.isEmpty() ? 0 : v.last().off + v.last().len; }

// The empty container a format's disc is laid out in: its tracks, sector IDs and ImageDisk modes (track 0's own shape
// and density, the data tracks' own IDs), every sector E5, nothing written to it. cyls < 0: the format's cylinders.
static bool shapeBlank(dw::device::Container *img, dw::device::Kind kind, const Format &f, int cyls, const QString &comment, QString *err,
                       bool padded = false) {
    dw::device::RawLayout l;
    l.seclen = f.seclen;
    l.sectrk = f.sectrk;
    l.heads = f.physHeads;
    l.cyls = cyls >= 0 ? cyls : f.cylinders;
    l.firstId = f.secbase >= 0 ? f.secbase : 1;
    l.mode = defaultImdMode(f);
    l.idHead = f.idHead;                              // head 0 in side 1's IDs too (Research Machines; core v1.11.0)
    if (f.t0sectrk > 0 && kind == dw::device::Kind::Raw && !f.separateSides && !padded) {
        // one side: track 0 stored at its own size, as detection reads such a raw image (core v1.2.0). Two sides of
        // one disc give only cylinder 0 side 0 that shape, which a raw image (every side's cylinder 0 alike) can't hold.
        if (f.physHeads != 1) {
            *err = QString("%1 gives cylinder 0 side 0 a shape of its own (%2 x %3 %4), which a raw image can't hold: make it as ImageDisk or DSK")
                       .arg(f.name, QString::number(f.t0sectrk), QString::number(f.t0seclen), f.t0fm ? "FM" : "MFM");
            return false;
        }
        l.t0sectrk = f.t0sectrk;
        l.t0seclen = f.t0seclen;
    }
    if (kind == dw::device::Kind::Raw && f.separateSides) {
        // a disc with a filesystem per side: the file holds all of side 0, then all of side 1, each side with its own
        // track 0 (the layout detection reads real Research Machines images in)
        l.sideBySide = true;
        if (!padded) {
            l.t0sectrk = f.t0sectrk;
            l.t0seclen = f.t0seclen;
        }
    }
    img->createBlank(kind, l, comment);
    if (f.t0sectrk > 0 && kind == dw::device::Kind::Raw && padded) {
        const auto slotList = rawSlots(f, l.cyls, true);
        // track 0 padded to a full track: its own sectors (E5) at the start of its place, then zeros
        for (const RawSlot &t : slotList) {
            const qint64 used = qint64(t.nsec) * t.seclen;
            if (t.len > used && !img->writeStored(t.off + used, QByteArray(int(t.len - used), '\0'), err)) return false;
        }
    }
    if (f.t0sectrk > 0 && kind != dw::device::Kind::Raw) {
        // the same data rate as the other tracks, in FM or MFM (ImageDisk modes 0-2 FM, 3-5 MFM)
        int rate = l.mode % 3;
        int mode = f.t0fm ? rate : 3 + rate;
        int first = f.t0firstId >= 0 ? f.t0firstId : l.firstId;
        // On double-sided discs only cylinder 0 head 0 has it, unless each side is a disc of its own (Research Machines):
        // then cylinder 0 of each side does.
        for (int h = 0; h < (f.separateSides ? f.physHeads : 1); ++h)
            if (!img->reshapeTrack(0, h, f.t0sectrk, f.t0seclen, first, mode, err)) return false;
    }
    // Some discs number the sectors of their data tracks differently from the reserved ones (Microbee DS80: 1-10, then 21-30;
    // "datasect"). The BIOS looks the sectors up by ID, so a disc whose data tracks are numbered from 1 is "Bad Sector".
    if (f.dataId >= 0 && f.dataId != l.firstId && !f.separateSides && f.sectrk > 0 && kind != dw::device::Kind::Raw) {   // (a raw file has no IDs)
        const int heads = qMax(1, f.physHeads);
        const int total = l.cyls * heads;
        for (int t = f.boottrk; t < total; ++t) {                  // logical tracks after the reserved ones, sides alternating
            if (!img->reshapeTrack(t / heads, t % heads, f.sectrk, f.seclen, f.dataId, l.mode, err)) return false;
        }
    }
    return true;
}

bool makeBlank(dw::device::Container *img, dw::device::Kind kind, const Format &fIn, bool stamps, const QString &label, QString *err,
               Track0Raw track0) {
    Format f = fIn;
    if (!f.derived && !f.derive(err)) return false;
    if (f.offsetSectors) { *err = "formats with an image offset (hard disc partitions) can't be made as new discs"; return false; }
    if (f.complement) { *err = QString("%1 stores its data inverted and numbers its sectors differently on each side: new discs of it can't be made here yet").arg(f.name); return false; }
    if (!shapeBlank(img, kind, f, -1, QString("Made by CP/M Disk Wrangler, format %1%2").arg(f.name, f.separateSides ? ", a separate disc on each side" : ""), err,
                    track0 == Track0Raw::Padded))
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
// isn't in the format's shape (a short or long raw file, other tracks): the caller then saves it as it always did.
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
        for (bool pad : {false, true}) {
            const QVector<RawSlot> v = rawSlots(f, f.cylinders, pad);
            if (rawSize(v) != size) continue;
            QByteArray bytes;
            if (!img.readStored(0, size, &bytes, &e)) return false;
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
            const bool own = ownTrack0(f, c, h);
            if (img.sectorCount(c, h) != (own ? f.t0sectrk : f.sectrk)) return false;
            for (int i = 0; i < img.sectorCount(c, h); ++i) {
                QByteArray d;
                if (!img.read(c, h, i, &d) || d.size() != (own ? f.t0seclen : f.seclen)) return false;
                (*out)[c * heads + h] << d;
            }
        }
    *cyls = img.cylinders();
    *padded = false;
    return true;
}

bool rawTrack0Padded(const dw::device::Container &img, const Format &f) {
    if (img.kind() != dw::device::Kind::Raw || f.t0sectrk == 0) return false;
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

// Save As (and cpmdw convert) to any kind; on success img is the new file.
// - A format that gives track 0 a shape of its own (Research Machines, Osborne 8" double density, Vector Graphic), or
//   its data tracks sector IDs of their own (Microbee DS80), or a raw disc whose format records a head of its own in
//   the IDs (idhead: Research Machines, head 0 on side 1 too): the disc is cut into its tracks as the format lays them
//   out (formatTracks) and written out as such. To ImageDisk or DSK, laid out as makeBlank lays out a new disc of it,
//   so a raw disc's track 0 is FM again (a raw file can't say). To raw, track 0 at its own size (as such raw images are
//   kept) or padded with zeros to a full track (track0; Keep: as the raw file it comes from was, else at its own size);
//   a disc on each side all of side 0, then all of side 1, each with its own track 0.
// - Any other disc, or one not in its format's shape, is saved as it always was.
bool saveDiscAs(dw::device::Container *img, const Format &fIn, const QString &path, dw::device::Kind kind, Track0Raw track0,
                const std::function<bool(dw::device::Container &, QString *)> &verify, QString *err) {
    using dw::device::Kind;
    Format f = fIn;
    f.fixedHead = 0;                                  // the disc as a whole, as makeBlank lays it out
    f.derived = false;
    QString e;
    const bool ownIds = f.dataId >= 0 && f.dataId != (f.secbase >= 0 ? f.secbase : 1);
    // a raw file records no sector IDs: to ImageDisk or DSK it gets its format's (idhead: head 0 on side 1 too)
    const bool ownHead = f.idHead >= 0 && img->kind() == Kind::Raw && kind != Kind::Raw;
    const bool shaped = (f.t0sectrk > 0 || ((ownIds || ownHead) && kind != Kind::Raw)) && !f.offsetSectors && !f.complement && f.derive(&e);
    Tracks tracks;
    int cyls = 0;
    bool wasPadded = false;
    if (!shaped || !formatTracks(*img, f, &tracks, &cyls, &wasPadded)) {
        if (kind == Kind::Raw && img->kind() != Kind::Raw && f.t0sectrk > 0 && !f.separateSides) img->setOwnTrack0(true);
        return img->saveAs(path, kind, err, verify);
    }
    const int heads = qMax(1, f.physHeads);
    dw::device::Container out;
    if (kind == Kind::Raw) {
        const bool padded = track0 == Track0Raw::Padded || (track0 == Track0Raw::Keep && wasPadded);
        if (!shapeBlank(&out, Kind::Raw, f, cyls, img->comment(), err, padded)) return false;
        const QVector<RawSlot> v = rawSlots(f, cyls, padded);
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
    dw::device::RawLayout l;
    l.seclen = f.seclen; l.sectrk = f.sectrk; l.heads = f.physHeads; l.cyls = f.cylinders;
    if (f.t0sectrk > 0 && f.physHeads == 1 && !f.offsetSectors) {
        dw::device::RawLayout o = l;
        o.t0sectrk = f.t0sectrk;
        o.t0seclen = f.t0seclen;
        o.cyls = f.tracks;
        if (o.bytes() == fileSize) return o;
    }
    return l;
}

} // namespace Cpm
