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
// torchfs.cpp - Torch CP/N's filesystem (see torchfs.h): the directory scan detection uses, and Torch::Fs, the
// Cpm::Store for a disc whose format says "torchcpn yes".
#include "torchfs.h"

#include "cpmfs.h"

#include <QSet>
#include <algorithm>

namespace Torch {

QByteArray formatterSectors() {
    QByteArray b(512, '\0');
    for (int i = 0; i < 256; ++i) b[i] = char((0xD6 + i) & 0xFF);
    b[256 + 254] = char(0x85);
    return b;
}

QByteArray emptyMap() {
    QByteArray m(512, '\0');
    for (int t = 0; t < 256; ++t) setWord(&m, t, t < 2 ? 0xFFFF : MapFixed);     // tracks 0-1: directory, map, formatter's
    return m;
}

bool entryIsDeleted(const QByteArray &e) { return e.size() >= EntrySize && word(e, 0) == NoData; }
bool entryIsFree(const QByteArray &e) { return e.count('\0') == EntrySize || entryIsDeleted(e); }

bool entryIsFile(const QByteArray &e) {
    if (e.size() < EntrySize || quint8(e[4]) > 31) return false;
    bool any = false;
    for (int k = 5; k < 16; ++k) {
        int c = quint8(e[k]) & 0x7F;
        if (c == 0) continue;                            // seen in an extension's last byte: read as a space
        if (c < 0x20 || c == 0x7F) return false;
        if (k < 13 && c != ' ') any = true;
    }
    return any;
}

qint64 entryRecords(const QByteArray &e) {
    if (entryIsDeleted(e)) return 0;
    return qint64(word(e, 1)) + 1;
}

Walk walk(const SectorReader &read, quint16 first, qint64 records) {
    Walk w;
    if (first == NoData) return w;                       // a deleted entry: no sectors
    auto ok = [&](quint16 a, const char *what) {
        if (!validAddr(a)) { w.errors << QString("%1 %2 is not on the disc").arg(what).arg(a & AddrMask, 4, 16, QChar('0')); return false; }
        if (lsecOf(a) < Reserved) { w.errors << QString("%1 points into the directory tracks").arg(what); return false; }
        return true;
    };
    if (!ok(first, "its first index sector")) return w;
    QVector<int> l3;
    QByteArray s;
    w.index << lsecOf(first);
    if (first & L2Flag) {
        if (!read(lsecOf(first), &s)) { w.errors << "its L2 index sector can't be read"; return w; }
        bool ended = false;
        for (int i = 0; i < PtrsPerSector; ++i) {
            quint16 p = word(s, i);
            if (!p) { ended = true; continue; }
            if (ended) { w.errors << "its L2 index has a gap"; break; }
            if (p & ~AddrMask) w.warnings << "an L2 index entry has flag bits set";
            if (!ok(p, "an L3 index sector")) return w;
            l3 << lsecOf(p);
            w.index << lsecOf(p);
        }
    } else {
        l3 << lsecOf(first);
    }
    for (int n : std::as_const(l3)) {
        if (!read(n, &s)) { w.errors << "an L3 index sector can't be read"; return w; }
        bool ended = false;
        for (int i = 0; i < PtrsPerSector; ++i) {
            quint16 p = word(s, i);
            if (!p) { ended = true; continue; }
            if (ended) { w.errors << "an L3 index has a gap"; break; }
            if (!ok(p, "a data sector")) return w;
            w.data << lsecOf(p);
            w.flags << quint16(p & ~AddrMask);
        }
    }
    qint64 want = (records + 1) / 2;
    if (w.data.size() != want)
        w.errors << QString("%1 data sectors for %2 records (%3 expected)").arg(w.data.size()).arg(records).arg(want);
    for (int i = 0; i < w.flags.size(); ++i) {
        bool last = i == w.flags.size() - 1;
        quint16 expect = last && (records & 1) ? FirstRecord : quint16(FirstRecord | SecondRecord);
        if (w.flags[i] != expect) { w.warnings << "a data sector's record flags don't match the record count"; break; }
    }
    return w;
}

Scan scan(const SectorReader &read) {
    Scan r;
    QByteArray dir, s, map;
    for (int n = 0; n < DirSectors; ++n) {
        if (!read(n, &s) || s.size() != SecLen) return r;
        dir += s;
    }
    QByteArray m0, m1;
    if (!read(MapSector, &m0) || !read(MapSector + 1, &m1)) return r;
    map = m0 + m1;
    r.readable = true;
    r.mapOk = true;
    for (int t = 0; t < 256; ++t) {
        quint16 v = word(map, t);
        if ((v & MapFixed) != MapFixed || (t >= Tracks && !beyondOk(v)) || (t < 2 && v != 0xFFFF)) r.mapOk = false;
    }
    QByteArray f0, f1;
    r.signature = read(FormatterSector, &f0) && read(FormatterSector + 1, &f1);
    if (r.signature) {
        QByteArray f = f0 + f1, want = formatterSectors();
        f[256 + 254] = want[256 + 254];                  // the one byte that varies (85, 80, 47 seen)
        r.signature = f == want;
    }
    QSet<int> seen;
    for (int i = 0; i < Entries; ++i) {
        QByteArray e = dir.mid(i * EntrySize, EntrySize);
        if (e.count('\0') == EntrySize || entryIsDeleted(e)) continue;
        if (!entryIsFile(e)) { ++r.bad; continue; }
        ++r.files;
        QByteArray n11;
        for (int k = 5; k < 16; ++k) n11 += char((quint8(e[k]) & 0x7F) ? (quint8(e[k]) & 0x7F) : ' ');
        r.names << QString("%1:%2").arg(quint8(e[4])).arg(QString::fromLatin1(n11));
        Walk w = walk(read, word(e, 0), entryRecords(e));
        if (!w.errors.isEmpty()) ++r.badPtr;
        else ++r.exact;
        const auto sectors = w.index + w.data;
        for (int n : sectors) {
            if (seen.contains(n)) ++r.cross;
            seen.insert(n);
        }
    }
    return r;
}

} // namespace Torch

// ================================================================================================ Torch::Fs

namespace Torch {

using Cpm::AttrRO;
using Cpm::AttrSYS;
using Cpm::AttrARC;
using Cpm::AttrF1;
using Cpm::AttrF2;
using Cpm::AttrF3;
using Cpm::AttrF4;
using Cpm::File;
using Cpm::Report;
using Cpm::Volume;

static QByteArray name11Of(const QByteArray &e) {
    QByteArray n;
    for (int k = 5; k < 16; ++k) { int c = quint8(e[k]) & 0x7F; n += char(c ? c : ' '); }
    return n;
}

static quint16 attrsOf(const QByteArray &e) {
    quint16 a = 0;
    static const quint16 f[4] = {AttrF1, AttrF2, AttrF3, AttrF4};
    for (int k = 0; k < 4; ++k) if (quint8(e[5 + k]) & 0x80) a |= f[k];
    if (quint8(e[13]) & 0x80) a |= AttrRO;
    if (quint8(e[14]) & 0x80) a |= AttrSYS;
    if (quint8(e[15]) & 0x80) a |= AttrARC;
    return a;
}

// The 11 name bytes with the attributes in bit 7, into entry bytes 5-15.
static void putName(QByteArray *e, const QByteArray &n11, quint16 a) {
    static const quint16 bit[11] = {AttrF1, AttrF2, AttrF3, AttrF4, 0, 0, 0, 0, AttrRO, AttrSYS, AttrARC};
    for (int k = 0; k < 11; ++k) (*e)[5 + k] = char((quint8(n11[k]) & 0x7F) | ((a & bit[k]) ? 0x80 : 0));
}

bool Fs::attach(dw::device::Container *img, const Cpm::Format &f, QString *err) {
    m_img = img;
    m_fmt = f;
    if (!m_fmt.derived && !m_fmt.derive(err)) { m_img = nullptr; return false; }
    if (!parse(err)) { m_img = nullptr; return false; }
    return true;
}

bool Fs::reload(QString *err) {
    QString e;
    bool ok = parse(&e);
    if (!ok && err) *err = e;
    return ok;
}

bool Fs::readBytes(qint64 off, int len, QByteArray *out, QString *err) const { return Cpm::readLogical(m_img, m_fmt, off, len, out, err); }
bool Fs::writeBytes(qint64 off, const QByteArray &data, QString *err) { return Cpm::writeLogical(m_img, m_fmt, off, data, err); }

bool Fs::sector(int lsec, QByteArray *out, QString *err) const {
    return readBytes(qint64(lsec) * SecLen, SecLen, out, err);
}

bool Fs::writeSector(int lsec, const QByteArray &d, QString *err) {
    QByteArray s = d.left(SecLen);
    if (s.size() < SecLen) s.append(QByteArray(SecLen - s.size(), char(0xE5)));
    return writeBytes(qint64(lsec) * SecLen, s, err);
}

SectorReader Fs::reader() const {
    return [this](int n, QByteArray *out) { QString e; return sector(n, out, &e); };
}

bool Fs::parse(QString *err) {
    m_files.clear();
    m_dir.clear();
    m_label = Cpm::Label();
    QByteArray dir;
    if (!readBytes(0, DirSectors * SecLen, &dir, err)) return false;
    SectorReader read = reader();
    for (int i = 0; i < Entries; ++i) {
        QByteArray e = dir.mid(i * EntrySize, EntrySize);
        m_dir << e;
        if (entryIsFree(e) || !entryIsFile(e)) continue;
        File f;
        f.user = quint8(e[4]);
        f.name11 = name11Of(e);
        f.name = Volume::nameFrom11(f.name11);
        f.attrs = attrsOf(e);
        f.entries << i;
        f.records = entryRecords(e);
        f.size = f.records * 128;
        Walk w = walk(read, word(e, 0), f.records);
        f.blocks = w.index.size() + w.data.size();
        if (!w.errors.isEmpty()) f.problem = w.errors.join("; ");
        m_files << f;
    }
    return true;
}

bool Fs::readFile(const File &f, QByteArray *out, QString *err) const {
    const QByteArray &e = m_dir[f.entries.value(0)];
    Walk w = walk(reader(), word(e, 0), f.records);
    if (!w.errors.isEmpty()) { *err = f.name + ": " + w.errors.first(); return false; }
    QByteArray d, s;
    for (int n : std::as_const(w.data)) {
        if (!sector(n, &s, err)) { *err = f.name + ": " + *err; return false; }
        d += s;
    }
    *out = d.left(int(f.size));
    return true;
}

// Sectors in use: the first two tracks, and every sector a directory entry reaches. *errors: what a walk found wrong,
// and sectors reached twice.
QVector<bool> Fs::inUse(QStringList *errors, QStringList *warnings) const {
    QVector<bool> used(Sectors, false);
    for (int n = 0; n < Reserved; ++n) used[n] = true;
    SectorReader read = reader();
    for (int i = 0; i < m_dir.size(); ++i) {
        const QByteArray &e = m_dir[i];
        if (entryIsFree(e) || !entryIsFile(e)) continue;
        QString name = QString("%1:%2").arg(quint8(e[4])).arg(Volume::nameFrom11(name11Of(e)));
        Walk w = walk(read, word(e, 0), entryRecords(e));
        if (errors) for (const QString &x : std::as_const(w.errors)) *errors << name + ": " + x;
        if (warnings) for (const QString &x : std::as_const(w.warnings)) *warnings << name + ": " + x;
        const auto sectors = w.index + w.data;
        for (int n : sectors) {
            if (used[n] && errors) *errors << QString("%1: sector %2 is used twice").arg(name, QString::number(n));
            used[n] = true;
        }
    }
    return used;
}

int Fs::freeBlocks() const {
    int n = 0;
    const auto used = inUse();
    for (bool u : used) if (!u) ++n;
    return n;
}

int Fs::freeEntries() const {
    return int(std::count_if(m_dir.begin(), m_dir.end(), [](const QByteArray &e) { return e.count('\0') == e.size(); }));
}

int Fs::usedEntries() const { return m_dir.size() - freeEntries(); }

bool Fs::setLabel(const QString &, QString *err) { *err = "Torch CP/N discs have no label"; return false; }

Report Fs::check() const {
    Report r;
    for (int i = 0; i < m_dir.size(); ++i)
        if (!entryIsFree(m_dir[i]) && !entryIsFile(m_dir[i]))
            r.errors << QString("directory entry %1 is not a file entry (%2)").arg(i).arg(QString(m_dir[i].toHex(' ')));
    QVector<bool> used = inUse(&r.errors, &r.warnings);
    QByteArray map;
    QString e;
    if (!readBytes(qint64(MapSector) * SecLen, 2 * SecLen, &map, &e)) { r.errors << "the allocation map can't be read: " + e; return r; }
    int lost = 0, unmarked = 0;
    for (int t = 0; t < 256; ++t) {
        quint16 v = word(map, t);
        if ((v & MapFixed) != MapFixed || (t >= Tracks && !beyondOk(v))) {
            r.warnings << QString("allocation map word %1 is %2 (expected FC00 in its top bits; FC00 or FFFF beyond the disc)").arg(t).arg(v, 4, 16, QChar('0'));
            continue;
        }
        if (t >= Tracks) continue;
        for (int s = 0; s < SecPerTrack; ++s) {
            bool marked = v & (1 << s), u = used[t * SecPerTrack + s];
            if (u && !marked) ++unmarked;
            if (marked && !u) ++lost;
        }
    }
    if (unmarked) r.errors << QString("%1 sector%2 in use but free in the allocation map").arg(unmarked).arg(unmarked == 1 ? " is" : "s are");
    if (lost) r.warnings << QString("%1 sector%2 marked in use in the allocation map but no file uses %3 (lost space)")
                                .arg(lost).arg(lost == 1 ? " is" : "s are").arg(lost == 1 ? "it" : "them");
    return r;
}

// Sets (or clears) the map bits of these sectors.
static void markMap(QByteArray *map, const QVector<int> &sectors, bool inUse) {
    for (int n : sectors) {
        int t = n / SecPerTrack, s = n % SecPerTrack;
        quint16 v = word(*map, t);
        setWord(map, t, inUse ? quint16(v | (1 << s)) : quint16(v & ~(1 << s)));
    }
}

// Changes. One that fails says why and stops: what it has staged is put back by the caller's dw::fs::Disc::transact,
// which then has every volume reload (step 6b: this class keeps no snapshot of its own).

bool Fs::addFile(int user, const QString &nameIn, const QByteArray &data, quint16 attrs, const QDateTime &,
                 bool replace, QString *err) {
    const QString name = keepCase() ? nameIn : nameIn.toUpper();
    if (!makeWay(user, name, replace, err)) return false;
    // an empty file gets one record of ^Z (address FFFF marks a deleted entry, so an entry can't be without data)
    const qint64 records = qMax<qint64>(1, (data.size() + 127) / 128);
    const int nData = int((records + 1) / 2);
    const int nIndex = nData <= PtrsPerSector ? 1 : 1 + (nData + PtrsPerSector - 1) / PtrsPerSector;
    if (records > 65536 || nIndex > 1 + PtrsPerSector) {
        *err = name + ": too large for a Torch CP/N disc";
        return false;
    }
    int slot = -1;
    for (int i = 0; i < m_dir.size() && slot < 0; ++i) if (entryIsFree(m_dir[i])) slot = i;   // unused or deleted
    if (slot < 0) { *err = "the directory is full"; return false; }

    QByteArray map;
    QVector<int> got;
    if (!findSectors(name, nIndex + nData, &map, &got, err)) return false;
    const QVector<int> index = got.mid(0, nIndex), dataSecs = got.mid(nIndex);
    const QByteArray padded = data + QByteArray(int(records * 128 - data.size()), char(0x1A));
    for (int k = 0; k < nData; ++k)
        if (!writeSector(dataSecs[k], padded.mid(k * SecLen, SecLen), err)) return false;
    if (!writeIndex(index, dataSecs, records, err)) return false;
    markMap(&map, got, true);
    if (!writeBytes(qint64(MapSector) * SecLen, map, err)) return false;

    QByteArray e(EntrySize, '\0');
    setWord(&e, 0, quint16(addrOf(index[0]) | (nIndex > 1 ? L2Flag : 0)));
    setWord(&e, 1, quint16(records - 1));
    e[4] = char(user);
    putName(&e, Volume::name11(name), attrs);
    return writeBytes(qint64(slot) * EntrySize, e, err) && parse(err);
}

// Before a file is added: its name and user are good, and a file of that name, if it may be replaced, is deleted.
bool Fs::makeWay(int user, const QString &name, bool replace, QString *err) {
    QString why;
    if (!Volume::validName(name, &why, m_extraNameChars)) { *err = name + ": " + why; return false; }
    if (user < 0 || user > MaxUser) { *err = QString("user number %1 is out of range (0-31)").arg(user); return false; }
    const int ix = indexOf(user, name);
    if (ix < 0) return true;
    if (!replace) { *err = QString("%1 already exists in user %2").arg(name, QString::number(user)); return false; }
    if (m_files[ix].attrs & AttrRO) { *err = QString("%1 is read-only").arg(name); return false; }
    return deleteFile(user, name, err);
}

// The first count free sectors, and the map as it is. Free: reached by no file and not marked in the map (a sector the
// map holds is never taken, even if lost).
bool Fs::findSectors(const QString &name, int count, QByteArray *map, QVector<int> *got, QString *err) const {
    if (!readBytes(qint64(MapSector) * SecLen, 2 * SecLen, map, err)) return false;
    const QVector<bool> used = inUse();
    for (int n = Reserved; n < Sectors && got->size() < count; ++n)
        if (!used[n] && !(word(*map, n / SecPerTrack) & (1 << (n % SecPerTrack)))) *got << n;
    if (got->size() == count) return true;
    *err = QString("the disc is full (%1 needs %2 sectors)").arg(name, QString::number(count));
    return false;
}

// A file's index: one L3 sector listing its data sectors, or several and (index[0]) the L2 sector that lists them.
bool Fs::writeIndex(const QVector<int> &index, const QVector<int> &dataSecs, qint64 records, QString *err) {
    const QVector<int> l3 = index.size() == 1 ? index : index.mid(1);
    for (int j = 0; j < l3.size(); ++j) {
        QByteArray s(SecLen, '\0');
        for (int i = 0; i < PtrsPerSector; ++i) {
            const int k = j * PtrsPerSector + i;
            if (k >= dataSecs.size()) break;
            const bool second = qint64(k) * 2 + 1 < records;
            setWord(&s, i, quint16(addrOf(dataSecs[k]) | FirstRecord | (second ? SecondRecord : 0)));
        }
        if (!writeSector(l3[j], s, err)) return false;
    }
    if (index.size() == 1) return true;
    QByteArray s(SecLen, '\0');
    for (int j = 0; j < l3.size(); ++j) setWord(&s, j, addrOf(l3[j]));
    return writeSector(index[0], s, err);
}

bool Fs::deleteFile(int user, const QString &name, QString *err) {
    int ix = indexOf(user, name);
    if (ix < 0) { *err = QString("%1:%2 not found").arg(user).arg(name); return false; }
    auto fail = [err](const QString &e) { *err = e; return false; };
    QString er;
    int slot = m_files[ix].entries.value(0);
    const QByteArray e = m_dir[slot];
    Walk w = walk(reader(), word(e, 0), entryRecords(e));
    QByteArray map;
    if (!readBytes(qint64(MapSector) * SecLen, 2 * SecLen, &map, &er)) return fail(er);
    // a damaged chain frees only what it reached, and only sectors no other file reaches. The entry is marked deleted
    // as CP/N does it: index address FFFF, the name, user and record count kept
    QVector<int> mine = w.index + w.data;
    QByteArray dead = e;
    setWord(&dead, 0, NoData);
    m_dir[slot] = dead;
    QVector<bool> others = inUse();
    QVector<int> freed;
    for (int n : std::as_const(mine)) if (n >= Reserved && !others[n]) freed << n;
    markMap(&map, freed, false);
    if (!writeBytes(qint64(MapSector) * SecLen, map, &er)) return fail(er);
    if (!writeBytes(qint64(slot) * EntrySize, dead, &er)) return fail(er);
    if (!parse(&er)) return fail(er);
    return true;
}

bool Fs::rename(int user, const QString &name, int newUser, const QString &newNameIn, QString *err) {
    QString newName = keepCase() ? newNameIn : newNameIn.toUpper(), why;
    if (!Volume::validName(newName, &why, m_extraNameChars)) { *err = newName + ": " + why; return false; }
    if (newUser < 0 || newUser > MaxUser) { *err = QString("user number %1 is out of range (0-31)").arg(newUser); return false; }
    int ix = indexOf(user, name);
    if (ix < 0) { *err = QString("%1:%2 not found").arg(user).arg(name); return false; }
    int other = indexOf(newUser, newName);
    if (other >= 0 && other != ix) {
        *err = QString("%1 already exists in user %2").arg(newName, QString::number(newUser));
        return false;
    }
    auto fail = [err](const QString &e) { *err = e; return false; };
    QString er;
    int slot = m_files[ix].entries.value(0);
    QByteArray e = m_dir[slot];
    e[4] = char(newUser);
    putName(&e, Volume::name11(newName), m_files[ix].attrs);
    if (!writeBytes(qint64(slot) * EntrySize, e, &er)) return fail(er);
    if (!parse(&er)) return fail(er);
    return true;
}

bool Fs::setAttrs(int user, const QString &name, quint16 attrs, QString *err) {
    int ix = indexOf(user, name);
    if (ix < 0) { *err = QString("%1:%2 not found").arg(user).arg(name); return false; }
    auto fail = [err](const QString &e) { *err = e; return false; };
    QString er;
    int slot = m_files[ix].entries.value(0);
    QByteArray e = m_dir[slot];
    putName(&e, m_files[ix].name11, attrs);
    if (!writeBytes(qint64(slot) * EntrySize, e, &er)) return fail(er);
    if (!parse(&er)) return fail(er);
    return true;
}

// An empty disc: a zeroed directory, the map of a disc with no files, and the formatter's two sectors.
// ------------------------------------------------------------------------------------------- the disc map

void Fs::usage(dw::fs::UsageSink *sink) const {
    using dw::fs::Use;
    if (!m_img) return;
    sink->setUnitName("sector");
    const Cpm::SectorFinder finder(*m_img, m_fmt);
    auto mark = [&](int n, Use u, int owner) {
        int c, h, i;
        if (finder.locate(m_fmt.dataStart + n, &c, &h, &i) && i >= 0) sink->markSector(c, h, i, u, owner, n);
    };
    for (int n = 0; n < DirSectors; ++n) mark(n, Use::Directory, -1);
    for (int n = MapSector; n < FormatterSector; ++n) mark(n, Use::Map, -1);
    for (int n = FormatterSector; n < Reserved; ++n) mark(n, Use::System, -1);

    // every sector once (the disc is 400K), so the deleted files' search below reads nothing twice
    QVector<QByteArray> secs;
    QVector<bool> readable;
    const QVector<bool> free = freeSectors(&secs, &readable);
    const SectorReader read = [&](int n, QByteArray *out) {
        if (n < 0 || n >= Sectors || !readable[n]) return false;
        *out = secs[n];
        return true;
    };
    QVector<bool> reached(Sectors, false);
    for (const Cpm::File &f : m_files) {
        const Walk w = walk(read, word(m_dir[f.entries.value(0)], 0), f.records);
        const int owner = sink->owner(dw::fs::Path({Cpm::userLevel(f.user), f.name}));
        const auto sectors = w.index + w.data;
        for (int n : sectors) {
            mark(n, Use::File, owner);
            reached[n] = true;
        }
    }
    const bool mapRead = readable[MapSector] && readable[MapSector + 1];
    const QByteArray map = secs[MapSector] + secs[MapSector + 1];
    for (int n = Reserved; n < Sectors; ++n) {
        if (reached[n]) continue;
        if (free[n]) markFree(sink, n, -1);
        else if (mapRead && ((word(map, n / SecPerTrack) >> (n % SecPerTrack)) & 1)) mark(n, Use::Lost, -1);
    }
    markDeleted(sink, findDeleted(read, free));
}

void Fs::markFree(dw::fs::UsageSink *sink, int n, int deleted) const {
    int c, h, i;
    const Cpm::SectorFinder finder(*m_img, m_fmt);
    if (finder.locate(m_fmt.dataStart + n, &c, &h, &i) && i >= 0) sink->markFreeSector(c, h, i, {}, deleted, n);
}

// Deleted files: only where the candidates fit the entries one for one (findDeleted)
void Fs::markDeleted(dw::fs::UsageSink *sink, const DeletedSearch &ds) const {
    for (auto it = ds.byRecords.begin(); it != ds.byRecords.end(); ++it) {
        QVector<int> entries;
        for (const auto &d : ds.dels) if (d.second == it.key()) entries << d.first;
        if (it.value().isEmpty() || it.value().size() != entries.size()) continue;
        bool alone = true;
        for (const Candidate &c : it.value()) for (int s : c.sectors) if (ds.claims.value(s) > 1) alone = false;
        if (!alone) continue;
        QStringList names;
        for (int ei : std::as_const(entries))
            names << QString("%1:%2").arg(quint8(m_dir[ei][4])).arg(Cpm::Volume::nameFrom11(name11Of(m_dir[ei])));
        const QByteArray &first = m_dir[entries.first()];
        const dw::fs::Path path({Cpm::userLevel(quint8(first[4])), Cpm::Volume::nameFrom11(name11Of(first))});
        const int owner = sink->owner(path, names.join(" or ") + " (deleted)", true);
        for (const Candidate &c : it.value()) for (int s : c.sectors) markFree(sink, s, owner);
    }
}

// Each deleted entry's candidates are free sectors that walk, as an L3 index (or an L2 one, for more than 128 data
// sectors), as a whole file of its record count, every sector reached free and none twice.
Fs::DeletedSearch Fs::findDeleted(const SectorReader &read, const QVector<bool> &free) const {
    DeletedSearch ds;
    for (int i = 0; i < m_dir.size(); ++i) {
        const QByteArray &e = m_dir[i];
        if (!entryIsDeleted(e) || quint8(e[4]) > MaxUser) continue;
        QByteArray live = e;
        setWord(&live, 0, 0);
        if (!entryIsFile(live)) continue;
        ds.dels << qMakePair(i, qint64(word(e, 1)) + 1);
    }
    for (const auto &d : std::as_const(ds.dels)) {
        if (ds.byRecords.contains(d.second)) continue;
        QVector<Candidate> found;
        for (int n = Reserved; n < Sectors; ++n) {
            if (!free[n]) continue;
            for (quint16 l2 : {quint16(0), L2Flag}) {
                if (l2 && (d.second + 1) / 2 <= PtrsPerSector) continue;
                const quint16 addr = quint16(addrOf(n) | l2);
                const Walk w = walk(read, addr, d.second);
                if (!w.errors.isEmpty() || !w.warnings.isEmpty()) continue;
                const QVector<int> all = w.index + w.data;
                QSet<int> seen;
                bool ok = true;
                for (int s : all) if (!free[s] || seen.contains(s)) { ok = false; break; } else seen.insert(s);
                if (ok) found << Candidate{addr, all};
            }
        }
        ds.byRecords[d.second] = found;     // one index kind per record count: L2 only past 128 data sectors
    }
    // how many record counts' candidates reach each sector
    for (auto it = ds.byRecords.constBegin(); it != ds.byRecords.constEnd(); ++it)
        for (const Candidate &c : it.value()) for (int s : c.sectors) ds.claims[s]++;
    return ds;
}

// The sectors no file reaches and the map frees, and every sector read once (the disc is 400K).
QVector<bool> Fs::freeSectors(QVector<QByteArray> *secs, QVector<bool> *readable) const {
    secs->resize(Sectors);
    readable->fill(false, Sectors);
    for (int n = 0; n < Sectors; ++n) { QString e; (*readable)[n] = sector(n, &(*secs)[n], &e) && (*secs)[n].size() == SecLen; }
    const SectorReader read = [&](int n, QByteArray *out) {
        if (n < 0 || n >= Sectors || !(*readable)[n]) return false;
        *out = (*secs)[n];
        return true;
    };
    const QByteArray map = (*secs)[MapSector] + (*secs)[MapSector + 1];
    auto inMap = [&](int n) { return (*readable)[MapSector] && (*readable)[MapSector + 1] && (word(map, n / SecPerTrack) >> (n % SecPerTrack)) & 1; };
    QVector<bool> reached(Sectors, false), free(Sectors, false);
    for (int n = 0; n < Reserved; ++n) reached[n] = true;
    for (const Cpm::File &f : m_files) {
        const Walk w = walk(read, word(m_dir[f.entries.value(0)], 0), f.records);
        const auto sectors = w.index + w.data;
        for (int n : sectors) reached[n] = true;
    }
    for (int n = Reserved; n < Sectors; ++n) free[n] = !reached[n] && !inMap(n);
    return free;
}

// ------------------------------------------------------------------------------------------------ undelete

QVector<dw::fs::Deleted> Fs::deletedFiles() const {
    QVector<dw::fs::Deleted> out;
    if (!m_img) return out;
    QVector<QByteArray> secs;
    QVector<bool> readable;
    const QVector<bool> free = freeSectors(&secs, &readable);
    const SectorReader read = [&](int n, QByteArray *o) {
        if (n < 0 || n >= Sectors || !readable[n]) return false;
        *o = secs[n];
        return true;
    };
    const DeletedSearch ds = findDeleted(read, free);
    for (const auto &del : ds.dels) {
        const QByteArray &e = m_dir[del.first];
        const qint64 records = del.second;
        const QVector<Candidate> cands = ds.byRecords.value(records);
        int same = 0;
        for (const auto &x : ds.dels) if (x.second == records) ++same;
        dw::fs::Deleted d;
        d.user = quint8(e[4]);
        d.name = Cpm::Volume::nameFrom11(name11Of(e));
        d.dir = dw::fs::Path();                 // listed under the disc, as CP/M's are (its user area may have no file left)
        d.owner = dw::fs::Path({Cpm::userLevel(d.user), d.name});
        d.size = records * 128;
        d.sizeExact = false;
        if (cands.isEmpty()) {
            d.why = QString("no free index sector leads to a whole file of its %1 record%2: its index sector has been used "
                            "again, or some of its sectors").arg(records).arg(records == 1 ? "" : "s");
        } else if (cands.size() > 1 || same > 1) {
            d.why = QString("%1 free index sectors lead to a whole file of %2 records, for %3 deleted file%4 of that size: "
                            "which is its own can't be told").arg(cands.size()).arg(records).arg(same).arg(same == 1 ? "" : "s");
        } else {
            bool alone = true;
            for (int s : cands.first().sectors) if (ds.claims.value(s) > 1) alone = false;
            if (!alone) d.why = "the sectors its index sector leads to are also reached from another deleted file's";
        }
        d.restorable = d.why.isEmpty();
        d.units = d.restorable ? cands.first().sectors.size() : 0;
        d.key = QString("%1=%2@%3").arg(del.first).arg(QString::fromLatin1(e.toHex()))
                    .arg(d.restorable ? cands.first().addr : 0xFFFF, 4, 16, QChar('0'));
        out << d;
    }
    return out;
}

bool Fs::undelete(const QString &key, int user, const QString &nameIn, QString *err) {
    if (!m_img) { *err = "no disc"; return false; }
    const QString name = keepCase() ? nameIn : nameIn.toUpper();
    QString why;
    if (!Volume::validName(name, &why, m_extraNameChars)) { *err = name + ": " + why; return false; }
    bool ok = false;
    const int slot = key.section('=', 0, 0).toInt(&ok);
    if (!ok || slot < 0 || slot >= m_dir.size() || m_dir[slot] != QByteArray::fromHex(key.section('=', 1).section('@', 0, 0).toLatin1())) {
        *err = "its directory entry has changed since it was listed";
        return false;
    }
    dw::fs::Deleted d;
    const auto deleted = deletedFiles();
    for (const dw::fs::Deleted &x : deleted) if (x.key == key) d = x;
    if (d.key.isEmpty()) { *err = "it can't be restored now: its index sector is no longer the one it was"; return false; }
    if (!d.restorable) { *err = "it can't be restored: " + d.why; return false; }
    if (user < 0 || user > MaxUser) user = d.user;
    if (indexOf(user, name) >= 0) {
        *err = QString("%1 already exists in user %2").arg(name, QString::number(user));
        return false;
    }
    const quint16 addr = quint16(key.section('@', 1).toUInt(&ok, 16));
    const Walk w = walk(reader(), addr, qint64(word(m_dir[slot], 1)) + 1);
    if (!ok || !w.errors.isEmpty()) { *err = "its index sector can't be read"; return false; }
    auto fail = [err](const QString &e) { *err = e; return false; };
    QString er;
    QByteArray map;
    if (!readBytes(qint64(MapSector) * SecLen, 2 * SecLen, &map, &er)) return fail(er);
    markMap(&map, w.index + w.data, true);
    QByteArray e = m_dir[slot];
    setWord(&e, 0, addr);
    e[4] = char(user);
    putName(&e, Volume::name11(name), attrsOf(e));
    if (!writeBytes(qint64(MapSector) * SecLen, map, &er)) return fail(er);
    if (!writeBytes(qint64(slot) * EntrySize, e, &er)) return fail(er);
    if (!parse(&er)) return fail(er);
    return true;
}

bool Fs::eraseDeleted(int *entries, QString *err) {
    if (!m_img) { *err = "no disc"; return false; }
    int last = -1;
    for (int i = 0; i < m_dir.size(); ++i)
        if (!entryIsFree(m_dir[i])) last = i;
    for (int i = 0; i < m_dir.size(); ++i) {
        if (!entryIsDeleted(m_dir[i])) continue;
        QByteArray want(EntrySize, '\0');
        if (i < last) setWord(&want, 0, NoData);       // before a live entry: still marked deleted
        if (want == m_dir[i]) continue;
        if (!writeBytes(qint64(i) * EntrySize, want, err)) return false;
        m_dir[i] = want;
        ++*entries;
    }
    QString e;
    if (!parse(&e)) { *err = e; return false; }
    return true;
}

bool Fs::initDirectory(QString *err) {
    auto fail = [err](const QString &e) { *err = e; return false; };
    QString er;
    if (!writeBytes(0, QByteArray(DirSectors * SecLen, '\0'), &er) ||
        !writeBytes(qint64(MapSector) * SecLen, emptyMap(), &er) ||
        !writeBytes(qint64(FormatterSector) * SecLen, formatterSectors(), &er))
        return fail(er);
    if (!parse(&er)) return fail(er);
    return true;
}

} // namespace Torch
