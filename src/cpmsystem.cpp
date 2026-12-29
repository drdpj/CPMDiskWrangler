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
#include "cpmsystem.h"

#include <algorithm>

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

#include "cpmfs.h"
#include "detect.h"
#include <diskwrangler/app/clock.h>
#include <diskwrangler/xfer/hostname.h>

namespace Cpm {

namespace {

// CP/M 2.2 as Digital Research laid it out: the CCP, the BDOS straight after it, then the BIOS.
constexpr int CcpSize = 0x800, BdosSize = 0xE00, Record = 128;
constexpr int BiosCalls = 17;               // the jumps its table starts with: BOOT to SECTRAN

quint8 at(const QByteArray &d, int i) { return quint8(d[i]); }
int word16(const QByteArray &d, int i) { return at(d, i) | at(d, i + 1) << 8; }
bool jump(const QByteArray &d, int i) { return at(d, i) == 0xC3; }

// The address the BDOS at i runs at, or -1 if it isn't one: a serial number of 6 bytes, a jump to its page's byte
// 11H, then the addresses of its four error routines, in the same page.
int bdosAt(const QByteArray &d, int i) {
    if (i < 0 || i + 17 > d.size() || !jump(d, i + 6) || at(d, i + 7) != 0x11) return -1;
    const int page = at(d, i + 8);
    for (int k = 0; k < 4; ++k) if (at(d, i + 10 + 2 * k) != page) return -1;
    return page << 8;
}

// Whether the CCP that runs at address is at i: it starts with two jumps into itself.
bool ccpAt(const QByteArray &d, int i, int address) {
    const auto inside = [&](int target) { return target >= address && target < address + CcpSize; };
    return i >= 0 && i + 6 <= d.size() && jump(d, i) && jump(d, i + 3) &&
           inside(word16(d, i + 1)) && inside(word16(d, i + 4));
}

// Whether the BIOS that runs at address is at i: it starts with a table of jumps, none to what comes before it.
bool biosAt(const QByteArray &d, int i, int address) {
    if (i + 3 * BiosCalls > d.size()) return false;
    for (int k = 0; k < BiosCalls; ++k) if (!jump(d, i + 3 * k) || word16(d, i + 3 * k + 1) < address) return false;
    return true;
}

// Finds the BDOS in d and whichever of its neighbours are exactly where it says: true if that is more than s has.
bool findParts(const QByteArray &d, System *s) {
    bool better = false;
    for (int i = 0; i + BdosSize <= d.size(); i += Record) {
        const int address = bdosAt(d, i);
        if (address < 0) continue;
        s->state = System::Cpm;
        const bool ccp = ccpAt(d, i - CcpSize, address - CcpSize), bios = biosAt(d, i + BdosSize, address + BdosSize);
        if (int(ccp) + int(bios) <= int(!s->ccp.isEmpty()) + int(!s->bios.isEmpty())) continue;
        s->ccp = ccp ? d.mid(i - CcpSize, CcpSize) : QByteArray();
        s->bdos = d.mid(i, BdosSize);
        s->bios = bios ? d.mid(i + BdosSize) : QByteArray();
        s->address = address;
        better = true;
    }
    return better;
}

// A track's sectors, every step-th one: the order a boot loader reads them in is its own, so each is tried.
QByteArray inSteps(const QVector<QByteArray> &sectors, int step) {
    const int n = sectors.size();
    QVector<bool> used(n, false);
    QByteArray out;
    for (int k = 0, i = 0; k < n; ++k, i = (i + step) % n) {
        while (used[i]) i = (i + 1) % n;
        used[i] = true;
        out += sectors[i];
    }
    return out;
}

QString versionText(const QByteArray &d) {
    static const QRegularExpression re("(\\d+ ?k )?CP/M[ -~]{0,8}(vers?|version)[ -~]{1,16}",
        QRegularExpression::CaseInsensitiveOption);
    return re.match(QString::fromLatin1(d)).captured().trimmed();
}

} // namespace

QString System::word() const {
    return state == Cpm ? "CP/M" : state == Other ? "other" : state == Blank ? "none" : QString();
}

namespace {

// What these tracks hold. inverted: their bytes are stored so.
System readTracks(const dw::device::Container &img, const QVector<QPair<int, int>> &tracks, bool inverted) {
    System s;
    s.tracks = tracks;
    if (s.tracks.isEmpty()) return s;
    s.state = System::Blank;
    QVector<QVector<QByteArray>> data;
    int most = 1;
    for (const auto &t : std::as_const(s.tracks)) {
        QVector<QByteArray> sectors;
        const int n = img.sectorCount(t.first, t.second);
        if (n == 0) ++s.unread;                                          // (the whole track is missing)
        for (int i = 0; i < n; ++i) {
            const dw::device::Sector *x = img.sector(t.first, t.second, i);
            QByteArray b;
            const bool read = img.read(t.first, t.second, i, &b) && !b.isEmpty();
            if (!read || (x && x->crcError)) ++s.unread;
            // a lost sector keeps its place, so what follows stays where it was
            if (!read) { sectors << QByteArray(x ? x->size : 0, '\0'); continue; }
            if (inverted) invertBytes(&b);
            if (b.count(b[0]) != b.size()) s.state = System::Other;
            sectors << b;
        }
        most = qMax(most, int(sectors.size()));
        data << sectors;
    }
    if (s.state == System::Blank && s.unread > 0) s.state = System::Other;       // (can't be called blank)
    for (const QVector<QByteArray> &t : std::as_const(data)) for (const QByteArray &b : t) s.whole += b;
    if (s.state == System::Blank) return s;
    for (int step = 1; step <= qMax(1, most / 2); ++step) {
        QByteArray d;
        for (const QVector<QByteArray> &t : std::as_const(data)) d += inSteps(t, step);
        if (d.contains("DIR ERA TYPESAVE")) s.state = System::Cpm;               // the CCP's own commands
        const QString v = versionText(d);
        if (findParts(d, &s) ? !v.isEmpty() : s.version.isEmpty()) s.version = v;
        if (!s.ccp.isEmpty() && !s.bios.isEmpty()) break;
    }
    return s;
}

} // namespace

System readSystem(const dw::device::Container &img, const Format &f) {
    const SectorFinder finder(img, f);
    const auto tracksOver = [&](int from, int to) {
        QVector<QPair<int, int>> l;
        for (int lsec = qMax(0, from); lsec < to; ++lsec) {
            int c, h, i;
            if (finder.locate(lsec, &c, &h, &i) && !l.contains(qMakePair(c, h))) l << qMakePair(c, h);
        }
        return l;
    };
    QVector<QPair<int, int>> tracks = tracksOver(f.offsetSectors, f.dataStart);
    // A track shared with the directory, or with what comes before the disc in its image, isn't a system track: the
    // whole of a track is kept and put back.
    const auto shared = tracksOver(f.dataStart, f.dataStart + f.sectrk) + tracksOver(f.offsetSectors - f.sectrk,
        f.offsetSectors);
    for (const auto &t : shared) tracks.removeAll(t);
    return readTracks(img, tracks, f.complement);
}

QStringList systemText(const System &s) {
    if (s.state == System::NoTracks) return {"This disc's format has no system tracks."};
    const int n = s.tracks.size();
    const QString tracks = QString(n == 1 ? "%1 system track, %2 bytes"
        : "%1 system tracks, %2 bytes").arg(n).arg(s.whole.size());
    if (s.state == System::Blank) return {"No system", tracks + ", all blank."};
    QStringList l;
    const QString lost = QString("%1 of its sectors couldn't be read properly, so it isn't complete.").arg(s.unread);
    if (s.state == System::Cpm) l << "CP/M";
    else l << "Something, but not recognised as CP/M"
           << "It may be another kind of system, or only a program that says the disc can't be started from.";
    if (!s.version.isEmpty()) l << "It says: " + s.version;
    l << tracks + ".";
    if (s.unread > 0) l << lost;
    const auto part = [&l](const char *name, const QByteArray &d, int address) {
        const QString hex = QString::number(address, 16).toUpper().rightJustified(4, '0');
        l << QString("%1: %2 bytes, runs at %3H").arg(name).arg(d.size()).arg(hex);
    };
    if (!s.ccp.isEmpty()) part("CCP", s.ccp, s.address - s.ccp.size());
    if (!s.bdos.isEmpty()) part("BDOS", s.bdos, s.address);
    if (!s.bios.isEmpty()) {
        part("BIOS", s.bios, s.address + s.bdos.size());
        l.last() += " (all that follows: nothing says where it ends)";
    }
    if (s.state == System::Cpm && s.bdos.isEmpty()) l
        << "Its parts can't be told apart for sure: only the whole tracks can be extracted.";
    return l;
}

// The parts there are, by name.
static QVector<QPair<QString, QByteArray>> partsOf(const System &s) {
    QVector<QPair<QString, QByteArray>> out;
    if (!s.ccp.isEmpty()) out << qMakePair(QString("ccp"), s.ccp);
    if (!s.bdos.isEmpty()) out << qMakePair(QString("bdos"), s.bdos);
    if (!s.bios.isEmpty()) out << qMakePair(QString("bios"), s.bios);
    return out;
}

QVector<QPair<QString, QByteArray>> systemFiles(const System &s, const QString &disc) {
    QVector<QPair<QString, QByteArray>> out = partsOf(s);
    if (!s.whole.isEmpty()) out.prepend(qMakePair(QString("system"), s.whole));
    const QString base = QFileInfo(disc).completeBaseName();
    for (auto &p : out) p.first = QString("%1-%2.bin").arg(base, p.first);
    return out;
}

QStringList systemFilesThere(const System &s, const QString &disc, const QString &dir) {
    QStringList l;
    const auto files = systemFiles(s, disc);
    for (const auto &f : files) if (dw::hostNameTaken(QDir(dir).filePath(f.first))) l << f.first;
    return l;
}

bool extractSystem(const System &s, const QString &disc, const QString &dir, QString *err) {
    if (!QDir().mkpath(dir)) { *err = "cannot make " + dir; return false; }
    const auto files = systemFiles(s, disc);
    for (const auto &f : files) {
        QSaveFile out(QDir(dir).filePath(f.first));
        if (out.open(QIODevice::WriteOnly) && out.write(f.second) == f.second.size() && out.commit()) continue;
        *err = f.first + ": " + out.errorString();
        return false;
    }
    return true;
}

// ------------------------------------------------------------------------------------------- the archive

QString systemArchive() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/cpmdiskwrangler/systems";
}

// The file of a system of this name; empty (and why) if the name won't do. (One that starts with a dot is hidden.)
static QString pathOf(const QString &name, QString *err) {
    const QString n = name.trimmed();
    if (!n.isEmpty() && !n.startsWith('.') && dw::hostSafeName(n) == n) return systemArchive() + "/" + n + ".imd";
    *err = n.isEmpty() ? QString("it needs a name") : QString("\"%1\" can't be a file's name").arg(n);
    return QString();
}

// The one there of this name, whatever its capitals (two that differ only in them can't both be on Windows or a Mac).
static QString pathThere(const QString &name) {
    const auto files = QDir(systemArchive()).entryInfoList({"*.imd"}, QDir::Files, QDir::Name);
    for (const QFileInfo &i : files)
        if (i.completeBaseName().compare(name.trimmed(), Qt::CaseInsensitive) == 0) return i.filePath();
    return QString();
}

QString archivedSystemPath(const QString &name, QString *err) {
    const QString path = pathOf(name, err), there = pathThere(name);
    return path.isEmpty() || there.isEmpty() ? path : there;
}

const ArchivedSystem *findArchived(const QVector<ArchivedSystem> &archive, const QString &name) {
    for (const ArchivedSystem &a : archive) if (a.name == name.trimmed()) return &a;
    const ArchivedSystem *found = nullptr;
    for (const ArchivedSystem &a : archive) {
        if (a.name.compare(name.trimmed(), Qt::CaseInsensitive) != 0) continue;
        if (found) return nullptr;                                       // (which one?)
        found = &a;
    }
    return found;
}

namespace {

// The disc's system tracks as an ImageDisk image. What its container doesn't record comes from the format: the
// densities
// (a raw file, a DSK), and a raw file's sector numbers.
dw::device::Container systemImage(const dw::device::Container &img, const Format &f, const System &s,
    const QString &comment) {
    using dw::device::Kind;
    if (img.kind() == Kind::Imd || img.kind() == Kind::Td0) return img.onlyTracks(s.tracks, comment);
    return img.onlyTracks(s.tracks, comment, [&](dw::device::Track &t) {
        const int usual = defaultImdMode(f);
        SysTracks own;
        const bool odd = f.ownTrack(t.cyl, t.head, &own);
        t.mode = !odd ? usual : own.fm ? usual % 3 : 3 + usual % 3;          // (at the data rate of the others)
        if (img.kind() != Kind::Raw) return;
        const int first = odd && own.firstId >= 0 ? own.firstId : f.secbase >= 0 ? f.secbase : 1;
        for (int i = 0; i < t.secs.size(); ++i) t.secs[i].r = first + i;
    });
}

} // namespace

QVector<QPair<QString, QString>> partChecksums(const System &s) {
    QVector<QPair<QString, QString>> out;
    const auto parts = partsOf(s);
    for (const auto &p : parts) {
        const QByteArray sum = QCryptographicHash::hash(p.second, QCryptographicHash::Sha256);
        out << qMakePair(p.first, QString::fromLatin1(sum.toHex()));
    }
    return out;
}

static bool isFm(const dw::device::Track &t) { return t.mode >= 0 && t.mode < 3; }

QString systemChecksum(const dw::device::Container &img, QVector<QPair<int, int>> tracks) {
    std::sort(tracks.begin(), tracks.end());
    QCryptographicHash h(QCryptographicHash::Sha256);
    for (const auto &t : std::as_const(tracks)) {
        const dw::device::Track *track = img.track(t.first, t.second);
        if (!track) continue;
        h.addData(QString("track %1 %2 %3\n").arg(t.first).arg(t.second).arg(isFm(*track) ? "fm" : "mfm").toLatin1());
        for (int i = 0; i < track->secs.size(); ++i) {
            QByteArray d;
            const bool read = img.read(t.first, t.second, i, &d);
            const dw::device::Sector *x = img.sector(t.first, t.second, i);
            const QString line = QString("sector %1 %2%3\n").arg(x->r).arg(read ? d.size() : -1).arg(x->crcError
                ? " error" : "");
            h.addData(line.toLatin1());
            h.addData(d);
        }
    }
    return QString::fromLatin1(h.result().toHex());
}

namespace {

QStringList shapeOf(const dw::device::Container &img, const QVector<QPair<int, int>> &tracks) {
    QStringList l;
    for (const auto &t : tracks) {
        const dw::device::Track *track = img.track(t.first, t.second);
        if (!track) continue;
        QString s = QString("%1 %2 %3").arg(t.first).arg(t.second).arg(isFm(*track) ? "fm" : "mfm");
        for (int i = 0; i < track->secs.size(); ++i) {
            const dw::device::Sector *x = img.sector(t.first, t.second, i);
            s += QString(" %1x%2").arg(x->r).arg(x->size);
        }
        l << s;
    }
    l.sort();
    return l;
}

QVector<QPair<int, int>> tracksOf(const dw::device::Container &c) {
    QVector<QPair<int, int>> tracks;
    for (int cyl = 0; cyl < c.cylinders(); ++cyl)
        for (int head = 0; head < c.heads(); ++head) if (c.track(cyl, head)) tracks << qMakePair(cyl, head);
    return tracks;
}

// The comment a kept system has. (A ^Z would end it.)
QString commentFor(const ArchivedSystem &a) {
    QStringList c{"System tracks only, kept by CP/M Disk Wrangler"};
    const QVector<QPair<QString, QString>> lines{{"Format", a.format}, {"From", a.from}, {"Saved", a.saved},
                                                 {"Says", a.system.version}, {"Note", a.note}};
    for (const auto &l : lines) {
        const QString text = QString(l.second).remove(QChar(0x1A)).simplified();
        if (!text.isEmpty()) c << l.first + ": " + text;
    }
    return QString::fromLatin1(c.join("\n").toUtf8());                  // (an ImageDisk comment is bytes: UTF-8)
}

// Saves these tracks there, read back and compared before the file is kept.
bool saveTracks(dw::device::Container &&c, const QString &path, QString *err) {
    const QVector<QPair<int, int>> tracks = tracksOf(c);
    const QString sum = systemChecksum(c, tracks);
    return c.saveAs(path, dw::device::Kind::Imd, err, [&](dw::device::Container &written, QString *e) {
        if (systemChecksum(written, tracks) == sum) return true;
        *e = "the copy doesn't read back the same";
        return false;
    });
}

} // namespace

QStringList systemShape(const dw::device::Container &img, const Format &f, const System &s) {
    return shapeOf(systemImage(img, f, s, QString()), s.tracks);
}

QVector<ArchivedSystem> archivedSystems() {
    QVector<ArchivedSystem> out;
    const auto files = QDir(systemArchive()).entryInfoList({"*.imd"}, QDir::Files, QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo &i : files) {
        dw::device::Container c;
        QString err;
        if (!c.open(i.filePath(), &err)) continue;
        const QVector<QPair<int, int>> tracks = tracksOf(c);
        ArchivedSystem a;
        a.name = i.completeBaseName();
        a.path = i.filePath();
        a.checksum = systemChecksum(c, tracks);
        a.shape = shapeOf(c, tracks);
        const auto lines = QString::fromUtf8(c.comment().toLatin1()).split('\n');
        const QMap<QString, QString *> fields{{"Format", &a.format}, {"From", &a.from}, {"Saved", &a.saved}, {"Note",
            &a.note}};
        for (const QString &l : lines)
            if (QString *field = fields.value(l.section(": ", 0, 0))) *field = l.section(": ", 1).trimmed();
        for (const auto &t : tracks)
            for (const dw::device::Sector &x : c.track(t.first, t.second)->secs) a.complete = a.complete &&
                !x.missing && !x.crcError;
        a.system = readTracks(c, tracks, false);
        // (it may be from a disc that is stored inverted)
        if (a.system.state != System::Cpm) {
            const System other = readTracks(c, tracks, true);
            if (other.state == System::Cpm) a.system = other;
        }
        out << a;
    }
    return out;
}

QString sameArchivedSystem(const dw::device::Container &img, const Format &f, const System &s,
                           const QVector<ArchivedSystem> &archive, QStringList *alike) {
    if (archive.isEmpty() || s.whole.isEmpty()) return QString();
    const QString sum = systemChecksum(systemImage(img, f, s, QString()), s.tracks);
    for (const ArchivedSystem &a : archive) if (a.checksum == sum) return a.name;
    const QVector<QPair<QString, QString>> parts = partChecksums(s);
    for (const ArchivedSystem &a : archive) {
        QStringList same;
        const auto theirs = partChecksums(a.system);
        for (const auto &p : parts) if (theirs.contains(p)) same << p.first.toUpper();
        if (!alike || same.isEmpty()) continue;
        const QString last = same.takeLast();
        *alike << QString("\"%1\" in the archive has the same %2.")
                      .arg(a.name, same.isEmpty() ? last : same.join(", ") + " and " + last);
    }
    return QString();
}

bool archiveSystem(const dw::device::Container &img, const Format &f, const System &s, const QString &name,
                   const QString &note, QString *err) {
    if (s.state != System::Cpm && s.state != System::Other) { *err = "this disc has no system to keep"; return false; }
    ArchivedSystem a;
    a.path = archivedSystemPath(name, err);
    if (a.path.isEmpty()) return false;
    a.format = f.name;
    a.from = QFileInfo(img.path()).fileName();
    a.saved = dw::now().toString("d MMM yyyy");
    a.note = note;
    a.system = s;
    if (!QDir().mkpath(systemArchive())) { *err = "cannot make " + systemArchive(); return false; }
    return saveTracks(systemImage(img, f, s, commentFor(a)), a.path, err);
}

bool editArchivedSystem(const ArchivedSystem &old, const QString &name, const QString &note, QString *err) {
    const QString path = pathOf(name, err), there = pathThere(name);
    if (path.isEmpty()) return false;
    if (!there.isEmpty() && there != old.path) {                          // (its own capitals may change)
        *err = QString("there is a \"%1\" already").arg(QFileInfo(there).completeBaseName());
        return false;
    }
    // Only the note's line of the file changes: whatever else its header and comment say stays (it may be someone
    // else's file).
    QFile in(old.path);
    if (!in.open(QIODevice::ReadOnly)) { *err = in.errorString(); return false; }
    QByteArray bytes = in.readAll();
    in.close();
    const int end = bytes.indexOf(char(0x1A));
    if (end < 0) { *err = "not an ImageDisk file"; return false; }
    QByteArray head = bytes.left(end);
    const bool closed = head.endsWith("\r\n");
    if (closed) head.chop(2);
    QList<QByteArray> lines = head.split('\n');
    for (int i = lines.size() - 1; i > 0; --i) if (lines[i].startsWith("Note: ")) lines.removeAt(i);
    for (int i = 0; i + 1 < lines.size(); ++i) if (!lines[i].endsWith('\r')) lines[i] += '\r';
    QByteArray last = lines.takeLast();
    if (last.endsWith('\r')) last.chop(1);
    lines << last;
    const QString text = QString(note).remove(QChar(0x1A)).simplified();
    head = lines.join('\n');
    if (!text.isEmpty()) head += "\r\nNote: " + text.toUtf8();
    QSaveFile out(old.path);
    if (!out.open(QIODevice::WriteOnly) || out.write(head + "\r\n" + bytes.mid(end)) < 0 || !out.commit()) {
        *err = out.errorString();
        return false;
    }
    if (path == old.path || QFile::rename(old.path, path)) return true;
    *err = "cannot rename it";
    return false;
}

QString whyNotFit(const ArchivedSystem &a, const QStringList &shape) {
    if (shape.isEmpty()) return "this disc's format has no system tracks";
    if (!a.complete) return "it has sectors that couldn't be read when it was kept";
    if (a.shape == shape) return QString();
    // (the same but for where the sector numbers start, as "17x512 18x512" is to "1x512 2x512")
    const auto fromOne = [](QStringList l) {
        static const QRegularExpression number(" (\\d+)x");
        for (QString &t : l) {
            const int first = number.match(t).captured(1).toInt();
            QStringList parts = t.split(' ');
            for (int i = 3; i < parts.size(); ++i)
                parts[i] = QString("%1x%2").arg(parts[i].section('x', 0, 0).toInt() - first).arg(parts[i].section('x',
                    1));
            t = parts.join(' ');
        }
        return l;
    };
    if (fromOne(a.shape) == fromOne(shape)) return "its sectors are numbered differently from this disc's";
    return "its tracks aren't the same shape as this disc's system tracks";
}

bool putSystem(dw::device::Container *img, const Format &f, const ArchivedSystem &a, QString *err) {
    const System now = readSystem(*img, f);
    *err = whyNotFit(a, systemShape(*img, f, now));
    if (!err->isEmpty()) return false;
    const auto reading = [img] { dw::device::Container copy = *img; return Detect::detect(copy); };
    const Detect::Result before = reading();
    dw::device::Container c;
    if (!c.open(a.path, err)) return false;
    for (const auto &t : now.tracks)
        for (int i = 0; i < c.sectorCount(t.first, t.second); ++i) {
            QByteArray d;
            const dw::device::Sector *to = img->sector(t.first, t.second, i);
            if (!to || !c.read(t.first, t.second, i, &d) || d.size() != to->size) {
                *err = "its tracks don't match the disc's";
                return false;
            }
            if (!img->write(t.first, t.second, i, d, err)) return false;
        }
    if (before.confidence != "high") return true;
    const Detect::Result after = reading();
    if (!after.ranked.isEmpty() && after.ranked[0].fmt.sameLayout(before.ranked[0].fmt)) return true;
    *err = QString("with it, the disc would no longer be recognised as %1").arg(before.ranked[0].fmt.name);
    return false;
}

} // namespace Cpm
