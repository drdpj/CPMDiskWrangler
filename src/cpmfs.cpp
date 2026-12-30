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

int neverWrittenAt(const QByteArray &data, int seclen) {
    const auto blank = [&](int from, int n) { return data.mid(from, n).count(char(0xE5)) == n; };
    if (blank(0, 128)) return 0;
    for (int o = 0; o + seclen <= data.size(); o += seclen) if (blank(o, seclen)) return o;
    return -1;
}

bool readLogical(dw::device::Container *img, const Format &fmt, qint64 off, int len, QByteArray *out, QString *err) {
    out->clear();
    const int sl = fmt.seclen;
    const SectorFinder finder(*img, fmt);
    qint64 abs = qint64(fmt.dataStart) * sl + off;
    QByteArray s;
    while (len > 0) {
        int lsec = int(abs / sl), within = int(abs % sl);
        int c, h, i;
        if (!finder.locate(lsec, &c, &h, &i)) { *err = "read beyond the end of the disc"; return false; }
        if (!img->read(c, h, i, &s) || s.size() != sl) {
            *err = i < 0 ? QString("cannot read logical sector %1: cylinder %2 head %3 has lost it")
                               .arg(lsec).arg(c).arg(h)
                         : QString("cannot read logical sector %1 (cylinder %2 head %3, sector %4 on the track)")
                               .arg(lsec).arg(c).arg(h).arg(i + 1);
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
    const SectorFinder finder(*img, fmt);
    qint64 abs = qint64(fmt.dataStart) * sl + off;
    int pos = 0;
    QByteArray s;
    while (pos < data.size()) {
        int lsec = int(abs / sl), within = int(abs % sl);
        int c, h, i;
        if (!finder.locate(lsec, &c, &h, &i)) { *err = "write beyond the end of the disc"; return false; }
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

// An 11-byte name with its attribute bits (bit 7 of each byte) cleared.
static QByteArray plainName(const QByteArray &e) {
    QByteArray n = e.mid(1, 11);
    for (char &c : n) c = char(c & 0x7F);
    return n;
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
    parseLabel();
    QMap<QByteArray, QVector<QPair<int, int>>> extents;  // user byte and name -> (logical extent, entry)
    for (int i = 0; i < m_dir.size(); ++i) {
        const QByteArray &e = m_dir[i];
        if (!isFileEntry(quint8(e[0])) || inertEntry(e)) continue;
        extents[e.left(1) + plainName(e)].append(qMakePair(logicalExtent(e), i));
    }
    for (auto it = extents.begin(); it != extents.end(); ++it) {
        std::sort(it->begin(), it->end());
        m_files.append(fileOf(it.key(), *it));
    }
    std::sort(m_files.begin(), m_files.end(), [](const File &a, const File &b) {
        if (a.user != b.user) return a.user < b.user;
        return a.name < b.name;
    });
    return true;
}

// The first label entry.
void Volume::parseLabel() {
    for (int i = 0; i < m_dir.size(); ++i) {
        const QByteArray &e = m_dir[i];
        if (quint8(e[0]) != 0x20) continue;
        m_label.present = true;
        m_label.index = i;
        m_label.name = nameFrom11(plainName(e));
        m_label.mode = quint8(e[12]);
        m_label.created = decodeStamp(e, 24);
        m_label.updated = decodeStamp(e, 28);
        return;
    }
}

static quint16 attrsOf(const QByteArray &e) {
    quint16 a = quint16(((quint8(e[9]) & 0x80) ? AttrRO : 0) | ((quint8(e[10]) & 0x80) ? AttrSYS : 0) |
                        ((quint8(e[11]) & 0x80) ? AttrARC : 0));
    for (int k = 0; k < 4; ++k) if (quint8(e[1 + k]) & 0x80) a |= quint16(AttrF1 << k);
    return a;
}

// The file made of these extents (logical extent, entry), in order. key: its user byte and name.
File Volume::fileOf(const QByteArray &key, const QVector<QPair<int, int>> &extents) const {
    File f;
    f.user = quint8(key[0]);
    f.name11 = key.mid(1);
    f.name = nameFrom11(f.name11);
    f.attrs = attrsOf(m_dir[extents.first().second]);
    int prev = -1;
    qint64 recs = 0;
    for (const auto &p : extents) {
        f.entries.append(p.second);
        if (p.first == prev) f.problem = QString("two directory entries for extent %1").arg(p.first);
        else if (prev >= 0 && (p.first & ~m_fmt.exm) == (prev & ~m_fmt.exm))
            f.problem = QString("two directory entries (extents %1 and %2) for one %3K of the file: this may not be the disc's format")
                            .arg(prev).arg(p.first).arg((m_fmt.exm + 1) * 16);
        prev = p.first;
        const QByteArray &e = m_dir[p.second];
        recs = qMax(recs, qint64(p.first & ~m_fmt.exm) * 128 + recordsIn(e));
        const auto blocks = entryBlocks(e);
        for (int b : blocks) if (b) f.blocks++;
    }
    f.records = recs;
    f.size = recs * 128;
    // The last record's byte count (CP/M 3; cpmtools writes it for every format; CP/M 2.2 leaves it 0)
    const int bc = quint8(m_dir[extents.last().second][13]);
    if (bc > 0 && bc < 128 && recs > 0) { f.size -= 128 - bc; f.exactSize = true; }
    // a gap between extents (that isn't a whole-extent hole) usually means a lost directory entry
    const int perEntry = (m_fmt.exm + 1) * 128, expected = int((recs + perEntry - 1) / perEntry);
    if (f.problem.isEmpty() && recs > 0 && extents.size() < expected)
        f.problem = QString("%1 of %2 directory entries present").arg(extents.size()).arg(expected);
    QByteArray sf;
    int so;
    if (stampSlot(extents.first().second, &sf, &so)) {
        const bool access = m_label.present && (m_label.mode & 0x40);
        (access ? f.accessed : f.created) = decodeStamp(sf, so);
        f.updated = decodeStamp(sf, so + 4);
    }
    return f;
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
    const SectorFinder finder(*m_img, f);
    for (int b = 0; b <= f.dsm; ++b)
        for (int s = int(qint64(b) * bs / sl); s <= int((qint64(b + 1) * bs - 1) / sl) && !out[b]; ++s) {
            int c, h, i;
            if (!finder.locate(f.dataStart + s, &c, &h, &i)) continue;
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
    // a-z in the extras: lower-case names are kept
    const QString name = m_extraNameChars.contains('a') ? nameIn : nameIn.toUpper();
    if (!makeWay(user, name, replace, err)) return false;
    NewFile f;
    f.user = user;
    f.n11 = name11(name);
    f.attrs = attrs;
    f.size = data.size();
    f.records = (f.size + 127) / 128;
    if (!findRoom(name, &f, err)) return false;

    const int bls = m_fmt.blocksize;
    const QByteArray padded = data + QByteArray(int(f.records * 128 - data.size()), char(0x1A));
    for (int j = 0; j < f.blocks.size(); ++j) {
        QByteArray chunk = padded.mid(j * bls, bls);
        chunk.append(QByteArray(bls - chunk.size(), char(0xE5)));
        if (!writeBytes(qint64(f.blocks[j]) * bls, chunk, err)) return false;
    }
    for (int k = 0; k < f.entries.size(); ++k)
        if (!writeEntry(f.entries[k], newEntry(f, k), err)) return false;
    const QDateTime t = when.isValid() ? when : dw::now();
    if (!writeStamps(f.entries[0], t, t, err)) return false;
    reload();
    return true;
}

// Before a file is added: its name and user are good, and a file of that name, if it may be replaced, is deleted.
bool Volume::makeWay(int user, const QString &name, bool replace, QString *err) {
    QString why;
    if (!validName(name, &why, m_extraNameChars)) { *err = name + ": " + why; return false; }
    const int maxUser = m_fmt.os == Os::V3 ? 15 : 31;
    if (user < 0 || user > maxUser) {
        *err = QString("user number %1 is out of range (0-%2)").arg(user).arg(maxUser);
        return false;
    }
    const int ix = indexOf(user, name);
    if (ix < 0) return true;
    if (!replace) { *err = QString("%1 already exists in user %2").arg(name, QString::number(user)); return false; }
    if (m_files[ix].attrs & AttrRO) { *err = QString("%1 is read-only").arg(name); return false; }
    return deleteFile(user, name, err);
}

// The free blocks and directory entries the file will take, the lowest first.
bool Volume::findRoom(const QString &name, NewFile *f, QString *err) const {
    const int bls = m_fmt.blocksize;
    const int nblocks = int((f->size + bls - 1) / bls);
    const qint64 recsPerEntry = qint64(m_fmt.exm + 1) * 128;
    const int nentries = qMax(1, int((f->records + recsPerEntry - 1) / recsPerEntry));
    if (f->records > 65535LL * 128) { *err = name + ": too large for CP/M"; return false; }
    const QVector<bool> used = allocation();
    for (int b = 0; b < used.size() && f->blocks.size() < nblocks; ++b) if (!used[b]) f->blocks.append(b);
    if (f->blocks.size() < nblocks) {
        *err = QString("%1: the disc is full (%2K needed, %3K free)")
                   .arg(name, QString::number(qint64(nblocks) * bls / 1024), QString::number(freeBytes() / 1024));
        return false;
    }
    for (int i = 0; i < m_dir.size() && f->entries.size() < nentries; ++i) if (freeSlot(i)) f->entries.append(i);
    if (f->entries.size() == nentries) return true;
    *err = QString("%1: the directory is full").arg(name);
    return false;
}

// The k'th directory entry of a new file.
QByteArray Volume::newEntry(const NewFile &f, int k) const {
    QByteArray e(32, '\0');
    e[0] = char(f.user);
    for (int c = 0; c < 11; ++c) e[1 + c] = f.n11[c];
    for (int b = 0; b < 4; ++b) if (f.attrs & (AttrF1 << b)) e[1 + b] = char(e[1 + b] | 0x80);
    if (f.attrs & AttrRO) e[9] = char(e[9] | 0x80);
    if (f.attrs & AttrSYS) e[10] = char(e[10] | 0x80);
    if (f.attrs & AttrARC) e[11] = char(e[11] | 0x80);

    // the entry's last extent, and the records in that
    const qint64 perEntry = qint64(m_fmt.exm + 1) * 128, recs = qMin(perEntry, f.records - k * perEntry);
    const int within = recs > 0 ? int((recs - 1) / 128) : 0;
    const int lext = k * (m_fmt.exm + 1) + within;
    e[12] = char(lext & 0x1F);
    if (k == f.entries.size() - 1) e[13] = char(f.size % 128);     // exact size, as CP/M 3 and cpmtools record it
    e[14] = char(lext >> 5);
    e[15] = char(recs > 0 ? int(recs - qint64(within) * 128) : 0);

    // the blocks of the part of the file it has: fewer than there is room for, where a system puts less in an entry (logicalextents)
    const int perEntryBlocks = (m_fmt.exm + 1) * 16384 / m_fmt.blocksize;
    for (int p = 0; p < perEntryBlocks; ++p) {
        const int b = f.blocks.value(k * perEntryBlocks + p, 0);
        if (m_fmt.ptr16) {
            e[16 + 2 * p] = char(b & 0xFF);
            e[17 + 2 * p] = char(b >> 8);
        } else {
            e[16 + p] = char(b);
        }
    }
    return e;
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

} // namespace Cpm
