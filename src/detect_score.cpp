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
#include "detect_p.h"
#include "torchfs.h"

#include <QCryptographicHash>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace Detect {

// ------------------------------------------------------------------------------------------- reading

bool readLogical(const dw::device::Container &img, const Cpm::Format &f, qint64 off, int len, QByteArray *out) {
    out->clear();
    out->reserve(len);
    const int sl = f.seclen;
    const Cpm::SectorFinder finder(img, f);
    qint64 abs = qint64(f.dataStart) * sl + off;
    QByteArray s;
    while (len > 0) {
        int lsec = int(abs / sl), within = int(abs % sl);
        int c, h, i;
        if (!finder.locate(lsec, &c, &h, &i) || c >= img.cylinders() || h >= img.heads()) return false;
        if (!img.read(c, h, i, &s) || s.size() != sl) return false;
        if (f.complement) Cpm::invertBytes(&s);
        int n = qMin(len, sl - within);
        out->append(s.constData() + within, n);
        abs += n;
        len -= n;
    }
    return true;
}

// ------------------------------------------------------------------------------------------- entries

namespace {

bool nameOk(const unsigned char *e) {
    if ((e[1] & 0x7F) == ' ') return false;
    for (int k = 1; k <= 11; ++k) {
        int c = e[k] & 0x7F;
        if (c < 0x20 || c == 0x7F) return false;
        // [ ] | are letters in the national 7-bit sets (Danish, Norwegian, Swedish: ÆØÅ are [ \ ], æøå are { | }; the
        // German set has Ä Ö Ü there), so a name may hold them. A disc from Denmark has lonseddel written l|nseddel.
        if (strchr("<>,;:=?*", c)) return false;
    }
    return true;
}

// Names nothing can type but the BDOS keeps like any other. An extension with no base name (".HEX", ".PRN": the
// assembler leaves them when it is run without a file name, usually empty): fine when the extension's characters are.
// A name of eleven spaces (the Tatung Einstein Jet Set Willy disc has one): taken as a file only when it holds blocks,
// so a run of spaces in text that is not a directory doesn't pass for one.
bool blankNamedFile(const unsigned char *e) {
    for (int k = 1; k <= 8; ++k) if ((e[k] & 0x7F) != ' ') return false;
    if ((e[9] & 0x7F) != ' ') {
        for (int k = 9; k <= 11; ++k) {
            int c = e[k] & 0x7F;
            if (c < 0x20 || c == 0x7F || strchr("<>,;:=?*", c)) return false;
        }
        return true;
    }
    if ((e[10] & 0x7F) != ' ' || (e[11] & 0x7F) != ' ') return false;
    for (int k = 16; k < 32; ++k) if (e[k]) return e[15] != 0;
    return false;
}

EInfo classify(const unsigned char *e, int index) {
    EInfo x;
    x.raw = e;
    int st = e[0];
    if (st == 0xE5) { x.k = KEmpty; return x; }
    if (st == 0x21) { x.k = (index & 3) == 3 ? KStamp : KBad; return x; }
    if (st == 0x20) { x.k = nameOk(e) && (e[12] & 0x0E) == 0 ? KLabel : KBad; return x; }
    if (st > 31) { x.k = KBad; return x; }
    if (!(nameOk(e) || blankNamedFile(e)) || e[15] > 0x80 || (e[12] & 0xE0) || (e[14] & 0x40) || e[13] > 0x80) {      // (S2 bit 7: BDOS's "written to" flag, left in some real directories)
        x.k = KBad;
        if (st <= 15 && e[15] == 0) {
            bool empty = true, control = false, anyName = false;
            for (int k = 16; k < 32; ++k) if (e[k]) empty = false;
            for (int k = 1; k <= 11; ++k) {
                if ((e[k] & 0x7F) < 0x20) control = true;
                if (e[k]) anyName = true;
            }
            if (empty && control && anyName) x.k = KInert;      // (an all-zero entry is not: zeroed sectors stay bad)
        }
        return x;
    }
    x.k = st <= 15 ? KFile : KOther;
    x.user = st;
    x.ex = e[12];
    x.s2 = e[14] & 0x3F;
    x.rc = e[15];
    x.name = QByteArray(reinterpret_cast<const char *>(e + 1), 11);
    for (char &c : x.name) c = char(c & 0x7F);
    return x;
}

} // namespace

namespace {

// Two-byte pointers read as one-byte ones come out as block, 0, block, 0, ...: read as words, at least two small
// numbers in a row, then zeros, as many as the records need. A disc that really has one-byte pointers has a nonzero
// byte next to each of them, so its words are 256 or more. p: the entry's 16 bytes of pointers.
bool pointersLookWide(const unsigned char *p, int need) {
    int words = 0;
    for (int k = 0; k < 8; ++k) {
        const int w = p[2 * k] | p[2 * k + 1] << 8;
        if (w == 0) break;
        if (w > 255) return false;
        ++words;
    }
    for (int k = 2 * words; k < 16; ++k) if (p[k]) return false;
    return words >= 2 && words == need;
}

// What the file entries of a directory have in common.
struct FilesSeen {
    QSet<int> blocks;
    QSet<QByteArray> extents, names;
    int dupExt = 0, sparse = 0;
};

void scoreFileEntry(const Cpm::Format &f, const EInfo &x, DirScore *d, FilesSeen *seen) {
    d->fileEntries++;
    const int lext = (x.s2 & 0x3F) * 32 + (x.ex & 0x1F);
    const int recs = (x.ex & f.exm) * 128 + qMin(x.rc, 128);
    // The part of the file the entry has, by the first of the 16K extents it may hold (f.exm + 1 of them): only one entry can have
    // it. Two that do, for extents 0 and 1, say, were written by a system with less to an entry than f gives it.
    const QByteArray name = QByteArray(1, char(x.user)) + x.name, extent = name + QByteArray::number(lext & ~f.exm);
    const int faults = d->badPtr + d->cross + d->mismatch + seen->dupExt + seen->sparse;
    seen->names.insert(name);
    if (seen->extents.contains(extent)) seen->dupExt++;
    seen->extents.insert(extent);
    int nz = 0;
    bool zeroSeen = false;
    for (int k = 0; k < f.ptrsPerEntry; ++k) {
        const int b = f.ptr16 ? (x.raw[16 + 2 * k] | x.raw[17 + 2 * k] << 8) : x.raw[16 + k];
        if (!b) { zeroSeen = true; continue; }
        if (zeroSeen) seen->sparse++;
        ++nz;
        if (b > f.dsm || b < f.dirBlocks) { d->badPtr++; continue; }
        if (seen->blocks.contains(b)) d->cross++;
        seen->blocks.insert(b);
        d->lowest = qMin(d->lowest, b);
    }
    const int need = (recs * 128 + f.blocksize - 1) / f.blocksize;
    if (nz == need) d->exact++; else d->mismatch++;
    if (!f.ptr16 && pointersLookWide(x.raw + 16, need)) d->widePtr++;
    if (d->badPtr + d->cross + d->mismatch + seen->dupExt + seen->sparse > faults) d->faulty.insert(name);
}

} // namespace

DirScore scoreDir(const Cpm::Format &f, const QVector<EInfo> &ent) {
    DirScore d;
    FilesSeen seen;
    const int n = qMin(f.maxdir, ent.size());
    for (int i = 0; i < n; ++i) {
        const EInfo &x = ent[i];
        switch (x.k) {
        case KEmpty: break;
        case KBad: d.bad++; break;
        case KInert: if (++d.inert > 1) d.bad++; break;
        case KOther: d.score += 1; break;
        case KLabel: if (++d.labels > 1) d.bad++; break;
        case KStamp: d.stamps++; break;
        case KFile: scoreFileEntry(f, x, &d, &seen); break;
        }
    }
    d.files = seen.names.size();
    d.score += 4.0 * d.fileEntries + 2.0 * d.exact - 3.0 * d.mismatch - 15.0 * d.bad - 8.0 * d.badPtr - 8.0 * d.cross -
               8.0 * seen.dupExt - 1.0 * seen.sparse + 1.0 * qMin(d.labels, 1) + 0.5 * d.stamps;
    if (d.fileEntries > 0 && d.lowest == f.dirBlocks) d.score += 6;
    return d;
}

QVector<EInfo> classifyAll(const QByteArray &dir) {
    QVector<EInfo> v;
    const unsigned char *p = reinterpret_cast<const unsigned char *>(dir.constData());
    for (int i = 0; i + 32 <= dir.size(); i += 32) v.append(classify(p + i, i / 32));
    return v;
}

// ------------------------------------------------------------------------------------------- contents

namespace {

bool isTextByte(unsigned char c) {
    c &= 0x7F;                          // WordStar sets bit 7 on some characters
    if (c == 0x7F) return false;        // (delete: an FF, as in a font or an empty ROM, is not a letter)
    return c >= 0x20 || c == '\r' || c == '\n' || c == '\t' || c == 0x0C || c == 0x1A || c == 0x08;
}

double printable(const QByteArray &r) {
    if (r.isEmpty()) return 0;
    int n = 0;
    for (char c : r) if (isTextByte(quint8(c))) ++n;
    return double(n) / r.size();
}

bool textExtension(const QByteArray &n11) {
    static const QSet<QByteArray> exts = {"TXT", "DOC", "ASM", "MAC", "Z80", "PRN", "LST", "SUB", "ME ", "C  ",
                                          "H  ", "PAS", "FOR", "PLI", "INF", "MSG", "DOK", "TEX", "MAN"};
    return exts.contains(n11.mid(8, 3));
}

// Up to 8K of a file's first extent, block by block, cut at the file's end. extents: (logical extent, entry), in order.
// Empty: nothing to judge (it holds nothing, or can't be read).
QByteArray startOfFile(const dw::device::Container &img, const Cpm::Format &f, const QVector<QPair<int, int>> &extents,
                       const EInfo &x) {
    const int bytes = ((x.ex & f.exm) * 128 + qMin(x.rc, 128)) * 128;
    auto block = [&](int k) { return f.ptr16 ? (x.raw[16 + 2 * k] | x.raw[17 + 2 * k] << 8) : int(x.raw[16 + k]); };
    if (bytes == 0 || block(0) == 0 || block(0) > f.dsm || block(0) < f.dirBlocks) return QByteArray();
    QByteArray data;
    for (int k = 0; k < f.ptrsPerEntry && data.size() < 8192 && data.size() < bytes; ++k) {
        const int b = block(k);
        if (b == 0 || b > f.dsm) break;
        QByteArray chunk;
        const int want = qMin(f.blocksize, bytes - int(data.size()));
        if (!readLogical(img, f, qint64(b) * f.blocksize, want, &chunk)) return QByteArray();
        data += chunk;
    }
    if (data.size() < 128) return QByteArray();
    if (extents.size() != 1 || data.size() != bytes) return data;
    // the file's real end: the last record's byte count (cpmtools, CP/M 3), else trailing NUL / E5 padding
    if (x.raw[13] > 0 && x.raw[13] < 128) data.chop(128 - x.raw[13]);
    else if (data.indexOf(char(0x1A)) < 0) {
        int n = data.size();
        while (n > 0 && (data[n - 1] == char(0) || data[n - 1] == char(0xE5))) --n;
        if (n > 0) data.truncate(n);                             // (nothing but padding: left for holdsNothing to see)
    }
    return data;
}

// Whether some of a file was never written (all E5), or it is nothing but zeros: its blocks came from the wrong place,
// as a wrong side order or number of reserved tracks gives. (Real files have the odd one: Osborne's diagnostic discs.)
bool holdsNothing(const QByteArray &data, int seclen) {
    return Cpm::neverWrittenAt(data, seclen) >= 0 || (data.size() >= seclen && data.count(char(0)) == data.size());
}

// Whether every byte is 1 to 127, as in text with control codes or screen characters among it. A program nearly always
// has zeros, and bytes of 128 or more.
bool allSevenBit(const QByteArray &r) {
    return std::all_of(r.begin(), r.end(), [](char c) { return c != 0 && quint8(c) < 0x80; });
}

// A text file should be text record after record until its end-of-file mark.
bool staysText(const QByteArray &data) {
    const int eof = data.indexOf(char(0x1A)), records = (data.size() + 127) / 128;
    for (int r = 0; r < records; ++r) {
        if (eof >= 0 && r * 128 > eof) break;
        QByteArray rec = data.mid(r * 128, 128);
        if (eof >= 0 && eof < r * 128 + 128) rec = rec.left(eof - r * 128);
        if (rec.size() >= 16 && printable(rec) < 0.85 && !allSevenBit(rec)) return false;
    }
    return true;
}

// Whether a file plainly isn't what it should be. (No: it looks right, or nothing can be told.) name11: its name;
// data: its
// start, not empty.
bool looksWrong(const QByteArray &name11, const QByteArray &data, int seclen) {
    if (holdsNothing(data, seclen)) return true;
    const QByteArray first = data.left(128), ext = name11.mid(8, 3);
    // a text file shorter than a record is its text, a ^Z, then padding: judge the text only
    const int z = first.indexOf(char(0x1A));
    const QByteArray head = z >= 16 ? first.left(z) : first;
    // (it may start with a jump and a message that ends in ^Z)
    if (ext == "COM") return false;
    if (!(textExtension(name11) || printable(head) >= 0.97) || printable(head) < 0.80) {
        static const QSet<QByteArray> sure = {"TXT", "ASM", "MAC", "Z80", "SUB", "PRN", "LST"};
        return sure.contains(ext) && printable(head) < 0.5;
    }
    return !staysText(data);
}

// Judges a reading's files, up to 32 of them, and collects their joins. wrong: those already known not to be right.
void judgeFiles(const dw::device::Container &img, const QVector<EInfo> &ent, QSet<QByteArray> wrong, Candidate *c) {
    const Cpm::Format &f = c->fmt;
    QMap<QByteArray, QVector<QPair<int, int>>> files;                  // user and name -> (logical extent, entry)
    for (int i = 0; i < qMin(f.maxdir, ent.size()); ++i)
        if (ent[i].k == KFile) {
            const EInfo &x = ent[i];
            files[QByteArray(1, char(x.user)) + x.name].append(qMakePair((x.s2 & 0x3F) * 32 + (x.ex & 0x1F), i));
        }
    int examined = 0;
    QByteArray tracks;
    for (auto it = files.begin(); it != files.end() && examined < 32; ++it) {
        std::sort(it->begin(), it->end());
        const EInfo &x = ent[it->first().second];
        // its beginning isn't there
        if ((it->first().first & ~f.exm) != 0) { wrong.insert(it.key()); continue; }
        const QByteArray data = startOfFile(img, f, *it, x);
        if (data.isEmpty()) continue;
        ++examined;
        if (looksWrong(x.name, data, f.seclen)) wrong.insert(it.key());
        QByteArray seams, records;
        const auto track = [&](int at) {                                // the logical track of the file's byte at
            const int k = at / f.blocksize;
            const qint64 b = f.ptr16 ? (x.raw[16 + 2 * k] | x.raw[17 + 2 * k] << 8) : x.raw[16 + k];
            return (b * f.blocksize + at % f.blocksize) / (qint64(f.sectrk) * f.seclen);
        };
        for (int at = 128; at + 1 < data.size(); at += 128) {
            QByteArray &joins = at % f.seclen ? records : track(at) == track(at - 1) ? seams : tracks;
            joins.append(data.constData() + at - 1, 3);
        }
        if (f.complement) {                                             // the disc's own bytes, as JoinModel learns them
            Cpm::invertBytes(&seams);
            Cpm::invertBytes(&records);
        }
        if (seams.size() > 3) c->seams << seams;                        // (one seam has no other order)
        if (records.size() > 3) c->records << records;
    }
    if (f.complement) Cpm::invertBytes(&tracks);
    if (tracks.size() > 3) c->tracks << tracks;
    c->wrong = wrong.size();
    c->evidence << QString("%1 of %2 files look right").arg(c->files - c->wrong).arg(c->files);
    QStringList names;
    for (const QByteArray &n : std::as_const(wrong))
        names << (QString::fromLatin1(n.mid(1, 8)).trimmed() + "." + QString::fromLatin1(n.mid(9)).trimmed());
    names.sort();
    if (!names.isEmpty()) c->evidence << "these don't: " + names.join(", ");
}

} // namespace

JoinModel::JoinModel(const dw::device::Container &img) : m_pairs(65536), m_first(256), m_second(256) {
    QByteArray s;
    for (int c = 0; c < img.cylinders(); ++c)
        for (int h = 0; h < img.heads(); ++h)
            for (int i = 0; i < img.sectorCount(c, h); ++i) {
                if (!img.read(c, h, i, &s)) continue;
                for (int r = 0; r + 128 <= s.size(); r += 128) {
                    const auto *p = reinterpret_cast<const unsigned char *>(s.constData()) + r;
                    if (std::all_of(p, p + 128, [p](unsigned char b) { return b == p[0]; })) continue;       // filler
                    for (int k = 1; k < 128; ++k) {
                        m_pairs[p[k - 1] << 8 | p[k]]++;
                        m_first[p[k - 1]]++;
                        m_second[p[k]]++;
                        ++m_total;
                    }
                }
            }
}

// counted: this very pair is one of those learnt from, and is left out, or in random bytes every pair would look likely for
// having been seen once, as itself.
double JoinModel::likelier(int first, int second, bool counted) const {
    const int self = counted && m_pairs[first << 8 | second] > 0 ? 1 : 0;
    const double anywhere = (m_second[second] - self + 1.0) / (m_total - self + 256.0);
    // (a byte seldom seen: as anywhere)
    const double after = (m_pairs[first << 8 | second] - self + 4 * anywhere) / (m_first[first] - self + 4.0);
    return std::log(after / anywhere);
}

std::optional<double> JoinModel::readsOn(const QVector<QByteArray> &files) const {
    double across = 0, inside = 0;                               // both: over what any order of the sectors would give
    double variance = 0;                                         // of across, over all the orders
    double reachable = 0;                                        // no order gives more across than this
    for (const QByteArray &seams : files) {
        const auto *p = reinterpret_cast<const unsigned char *>(seams.constData());
        const int n = seams.size() / 3;
        QVector<double> l(n * n), row(n), column(n);             // each sector's end before each one's start, and the means
        double mean = 0;
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j) {
                const double v = l[i * n + j] = likelier(p[3 * i], p[3 * j + 1]);
                row[i] += v / n;
                column[j] += v / n;
                mean += v / n / n;
            }
        double spread = 0;
        for (int i = 0; i < n; ++i) {
            across += l[i * n + i] - row[i];
            inside += likelier(p[3 * i + 1], p[3 * i + 2], true) - row[i];
            double most = 0;                                     // (what is left of l without the means: some are above 0)
            for (int j = 0; j < n; ++j) {
                const double own = l[i * n + j] - row[i] - column[j] + mean;
                spread += own * own;
                most = qMax(most, own);
            }
            reachable += most;
        }
        variance += spread / (n - 1);
    }
    // Half of the scale is what tells readings apart, so it must be more than chance moves the sum (three standard
    // deviations). It isn't where bytes don't go together even inside (compressed files), nor with a few seams only.
    // And some order must be able to reach that half, or being near 0 says nothing: two seams alike are as good either way.
    if (inside / 2 <= 3 * std::sqrt(variance) || inside / 2 >= reachable || inside <= 0) return std::nullopt;
    return across / inside;
}

namespace {

QString listingSignature(const Cpm::Format &f, const QVector<EInfo> &ent) {
    QStringList l;
    for (int i = 0; i < qMin(f.maxdir, ent.size()); ++i)
        if (ent[i].k == KFile) {
            const EInfo &x = ent[i];
            l << QString("%1:%2:%3:%4")
                     .arg(QString::number(x.user), QString::fromLatin1(x.name), QString::number(x.ex),
                          QString::number(x.rc));
        }
    l.sort();
    return l.join('|');
}

} // namespace

// The disc's first n bytes: a raw file's start, or cylinder 0 head 0's sectors in ID order.
QByteArray discStart(const dw::device::Container &img, int n, int *seclen) {
    QByteArray out, s;
    *seclen = 0;
    if (img.kind() == dw::device::Kind::Raw) return img.rawBytes().left(int(qMin<qint64>(n, img.rawFileSize())));
    const dw::device::Track *t = img.track(0, 0);
    if (!t || t->secs.isEmpty()) return out;
    *seclen = t->secs[t->byId.value(0)].size;
    for (int i = 0; i < t->byId.size() && out.size() < n; ++i) {
        if (!img.read(0, 0, i, &s)) break;
        out += s;
    }
    return out.left(n);
}

namespace {

// True when the directory area is a single repeated byte (a freshly formatted directory, not one of deleted files).
bool directoryBlank(const dw::device::Container &img, const Cpm::Format &f) {
    QByteArray d;
    if (!readLogical(img, f, 0, f.maxdir * 32, &d) || d.isEmpty()) return false;
    return d.count(d[0]) == d.size();
}

// 128-byte records anywhere on the disc, outside the format's boot tracks, that hold anything but one repeated
// byte. Formatting writes every track, so a freshly formatted disc has none; a disc with an empty directory and
// data elsewhere is another kind of disc. (Data before a format's offset counts too: it is another partition,
// and reading an empty one of a disc that holds data says nothing.)
int strayRecords(const dw::device::Container &img, const Cpm::Format &f) {
    QSet<quint32> boot;
    auto key = [](int c, int h, int i) { return quint32(c) << 16 | quint32(h) << 8 | quint32(i); };
    for (int side = 0; side < (f.separateSides ? 2 : 1); ++side) {
        Cpm::Format g = f;
        if (f.separateSides) {
            g.fixedHead = side;
            g.derived = false;
            QString e;
            if (!g.derive(&e)) continue;
        }
        const Cpm::SectorFinder finder(img, g);
        int c, h, i;
        for (int l = g.offsetSectors; l < g.dataStart; ++l)
            if (finder.locate(l, &c, &h, &i)) boot.insert(key(c, h, i));
    }
    const Cpm::Numbering numbers = Cpm::numberingOn(img, f);
    const auto leftOut = [&](int c, int h, int i) {              // a sector that isn't the format's: junk
        const dw::device::Track *t = img.track(c, h);
        return t && numbers.covers(*t) && !numbers.has(h, t->secs[t->byId[i]].r);
    };
    int n = 0;
    QByteArray s;
    for (int c = 0; c < img.cylinders(); ++c)
        for (int h = 0; h < img.heads(); ++h)
            for (int i = 0; i < img.sectorCount(c, h); ++i) {
                if (leftOut(c, h, i) || boot.contains(key(c, h, i)) || !img.read(c, h, i, &s)) continue;
                for (int r = 0; r + 128 <= s.size(); r += 128)
                    if (s.mid(r, 128).count(s[r]) != 128) ++n;
            }
    return n;
}

Candidate evaluateSide(const dw::device::Container &img, const Cpm::Format &f, int head);

} // namespace

// An empty reading (a blank directory, and no files on the other side of a disc with a filesystem per side) of a
// disc that holds data. A few records are tolerated (a boot loader spilling past its tracks, say).
bool emptyButUsed(const dw::device::Container &img, const Cpm::Format &f) {
    if (!directoryBlank(img, f)) return false;
    if (f.separateSides && evaluateSide(img, f, 1 - f.fixedHead).files > 0) return false;
    return strayRecords(img, f) >= 4;
}

const Cpm::Format *libraryMatch(const Cpm::Format &f, int firstId, bool haveIds) {
    const Cpm::Format *best = nullptr;
    for (const Cpm::Format &l : Cpm::library())
        if (l.sameLayout(f)) {
            if (haveIds && l.secbase >= 0 && l.secbase != firstId) continue;
            if (!best || (haveIds && l.secbase == firstId && best->secbase != firstId) ||
                (best->desc.isEmpty() && !l.desc.isEmpty() && (!haveIds || best->secbase != firstId)))
                best = &l;
        }
    return best;
}

namespace {

// Torch CP/N (format key "torchcpn"): its own directory, not a CP/M one. A reading needs the map's fixed bits;
// then +4 a file, +2 a file whose index chain is sound, -15 an entry that isn't a file, -8 a broken chain or a sector
// used twice, +10 for the map and +6 for the formatter's two sectors.
Candidate evaluateTorch(const dw::device::Container &img, Candidate c) {
    Torch::Scan s = Torch::scan([&](int n, QByteArray *out) { return readLogical(img, c.fmt, qint64(n) * Torch::SecLen, Torch::SecLen, out); });
    if (!s.readable || !s.mapOk) {
        c.directory = -1e9;
        c.evidence << (s.readable ? "no Torch CP/N allocation map here (its fixed bits are missing)"
                                  : "the Torch CP/N directory tracks can't be read with this layout");
        return c;
    }
    c.files = s.files;
    c.fileEntries = s.files;
    c.badEntries = s.bad;
    c.badPointers = s.badPtr;
    c.crossLinks = s.cross;
    c.wrong = qMin(s.badPtr + s.cross, s.files);
    c.directory = 10 + 4.0 * s.files + 2.0 * s.exact - 15.0 * s.bad - 8.0 * (s.badPtr + s.cross);
    c.evidence << QString("%1 files in %2 directory entries (Torch CP/N)").arg(s.files).arg(s.files + s.bad);
    c.evidence << "a Torch CP/N allocation map (its fixed bits set, the directory tracks in use)";
    if (s.signature) { ++c.agrees; c.evidence << "track 1 sectors 8-9 hold the bytes Torch's formatter writes"; }
    if (s.bad) c.evidence << QString("%1 directory entries make no sense").arg(s.bad);
    if (s.badPtr) c.evidence << QString("%1 files whose index sectors don't hold together").arg(s.badPtr);
    if (s.cross) c.evidence << QString("%1 sectors used twice").arg(s.cross);
    if (s.files) c.evidence << QString("index chains match the record counts in %1 of %2 files").arg(s.exact).arg(s.files);
    c.evidence.prepend("signature:" + QString(QCryptographicHash::hash(("torch|" + s.names.join('|')).toUtf8(), QCryptographicHash::Md5).toHex()));
    c.baseLines = c.evidence.size();
    return c;
}

} // namespace

QString Candidate::key() const {
    const Cpm::Format &f = fmt;
    QString sk, own;
    for (int v : f.xlat) sk += QString::number(v) + ",";
    for (const auto &t : raw.own) own += QString("%1/%2:%3x%4|").arg(t.cyl).arg(t.head).arg(t.sectrk).arg(t.seclen);
    return QString(f.complement ? "inv|" : "") + QString("%1x%2x%3x%4x%5|").arg(raw.seclen).arg(raw.sectrk).arg(raw.heads).arg(raw.t0sectrk).arg(raw.sideBySide) + own +
           QString("%1|%2|%3|%4|%5|").arg(f.seclen).arg(f.sectrk).arg(f.tracks).arg(f.separateSides ? 9 : f.physHeads == 1 ? 0 : int(f.sides)).arg(f.dataStart) +
           QString("%1|%2|%3|%4%5|%6").arg(f.blocksize).arg(f.maxdir).arg(f.dirBlocks).arg(sk).arg(f.torch ? "|torch" : "").arg(f.dsm);
}

Candidate evaluate(const dw::device::Container &img, const Cpm::Format &fIn, bool deep) {
    Candidate c;
    c.fmt = fIn;
    QString e;
    if (!c.fmt.derived && !c.fmt.derive(&e)) { c.directory = -1e9; c.evidence << "invalid: " + e; return c; }
    if (img.kind() == dw::device::Kind::Raw) c.raw = img.rawLayout();
    if (c.fmt.torch) return evaluateTorch(img, c);
    QByteArray dir;
    if (!readLogical(img, c.fmt, 0, c.fmt.maxdir * 32, &dir)) {
        c.directory = -1e9;
        c.evidence << "the directory area can't be read with this layout";
        return c;
    }
    QVector<EInfo> ent = classifyAll(dir);
    DirScore d = scoreDir(c.fmt, ent);
    c.directory = d.score;
    c.files = d.files;
    c.fileEntries = d.fileEntries;
    c.badEntries = d.bad;
    c.badPointers = d.badPtr;
    c.crossLinks = d.cross;
    c.widePointers = d.widePtr;
    c.evidence << QString("%1 files in %2 directory entries").arg(d.files).arg(d.fileEntries);
    if (d.bad) c.evidence << QString("%1 directory entries make no sense").arg(d.bad);
    if (d.badPtr) c.evidence << QString("%1 block pointers out of range").arg(d.badPtr);
    if (d.cross) c.evidence << QString("%1 blocks claimed twice").arg(d.cross);
    if (d.fileEntries) c.evidence << QString("block counts match record counts in %1 of %2 entries").arg(d.exact).arg(d.fileEntries);
    c.filesFollow = d.fileEntries && d.lowest == c.fmt.dirBlocks;
    if (c.filesFollow) c.evidence << "the first file block follows the directory";
    if (d.inert) c.evidence << QString("%1 directory entr%2 holding nothing, with a name no CP/M would make (not a file)")
                                   .arg(d.inert).arg(d.inert == 1 ? "y" : "ies");
    if (d.labels) c.evidence << "has a CP/M 3 disc label";
    if (d.stamps) {
        c.evidence << "has CP/M 3 / P2DOS time stamp entries";
        if (c.fmt.os == Cpm::Os::V22) c.fmt.os = Cpm::Os::V3;
    }
    c.wrong = d.faulty.size();
    if (deep && d.fileEntries) judgeFiles(img, ent, d.faulty, &c);
    c.evidence.prepend("signature:" + QString(QCryptographicHash::hash(listingSignature(c.fmt, ent).toUtf8(), QCryptographicHash::Md5).toHex()));
    c.baseLines = c.evidence.size();
    return c;
}

Candidate reevaluate(const dw::device::Container &img, const Candidate &old) {
    Candidate c = evaluate(img, old.fmt, true);
    if (c.directory < -1e8) return old;
    c.fmt = old.fmt;
    c.perSide = old.perSide;
    c.raw = old.raw;
    c.sides = old.sides;
    c.agrees = old.agrees; c.oddness = old.oddness;
    c.fromLibrary = old.fromLibrary; c.remembered = old.remembered; c.described = old.described;
    const int lines = c.evidence.size();
    c.evidence += old.evidence.mid(old.baseLines);
    c.baseLines = lines;
    return c;
}

// How well a reading's files read on, over the seams between its sectors, between the 128-byte records inside them, and
// from track to track: the worst of the three, as a layout can have the others right (a wrong side order has). A known
// format has the benefit of the doubt: the better of sectors and tracks. (Inside a sector any layout with sectors of the
// right size reads on.)
static std::optional<double> filesReadOn(const JoinModel &model, const Candidate &c) {
    std::optional<double> of;
    for (const QVector<QByteArray> *joins : {&c.seams, &c.records, &c.tracks}) {
        if (c.fromLibrary && joins == &c.records) continue;
        if (const std::optional<double> r = model.readsOn(*joins))
            of = !of ? *r : c.fromLibrary ? std::max(*of, *r) : std::min(*of, *r);
    }
    return of;
}

// A reading can list the right files and take their sectors in the wrong order. Where another, with as many files or more
// (listed, and long enough to look at), has them read on better by over half of the way from any order to the right one,
// none of the reading's files looks right. (Never judged alone: some files' sectors have
// nothing to do with each other.)
void scoreSeams(const dw::device::Container &img, QVector<Candidate> *all) {
    const auto judged = [](const Candidate &c) {
        return !(c.seams.isEmpty() && c.records.isEmpty()) && !readsAsNonsense(c);
    };
    if (std::none_of(all->cbegin(), all->cend(), judged)) return;
    const JoinModel model(img);
    for (Candidate &c : *all) {
        if (judged(c)) c.readsOn = filesReadOn(model, c);
    }
    const bool anyReadsOn = std::any_of(all->cbegin(), all->cend(),
                                        [](const Candidate &c) { return c.readsOn && !c.scrambled(); });
    QVector<int> scores;                                         // before any of them loses by it
    for (const Candidate &c : std::as_const(*all)) scores << c.score();
    for (int i = 0; i < all->size(); ++i) {
        Candidate &c = (*all)[i];
        if (!c.readsOn || c.remembered) continue;
        double another = *c.readsOn;
        for (int k = 0; k < all->size(); ++k)
            if (all->at(k).readsOn && scores[k] >= scores[i]) another = qMax(another, *all->at(k).readsOn);
        // (a guess that is nearer to any order than to the right one needs only that something here reads on)
        if (another - *c.readsOn <= 0.5 && !(c.guessed() && c.scrambled() && anyReadsOn)) continue;
        c.wrong = c.files;
        c.evidence << "but none of the files read on from sector to sector, as another layout's do";
    }
}

namespace {
Candidate evaluateSide(const dw::device::Container &img, const Cpm::Format &f, int head) {
    Cpm::Format g = f;
    g.fixedHead = head;
    g.derived = false;
    return evaluate(img, g, false);
}
} // namespace

// Whether a track has the shape a format gives it (its density too, where the image records that).
static bool hasShape(const dw::device::Track *t, const Cpm::SysTracks &own) {
    return t && t->secs.size() == own.sectrk && !t->secs.isEmpty() && t->secs[0].size == own.seclen &&
           (t->mode < 0 || (t->mode <= 2) == own.fm);
}

void scoreKnownFormat(Candidate *cp, const Cpm::Format &lib, const dw::device::Container &img) {
    Candidate &c = *cp;
    const bool haveIds = img.kind() != dw::device::Kind::Raw;
    const dw::device::Shape sh = Cpm::shapeFor(img, lib);
    c.fromLibrary = true;
    c.evidence << "a known format (" + lib.origin + (lib.untried ? ", not tried on a real disc)" : ")");
    Cpm::SysTracks own, second;
    const bool secondOwn = lib.physHeads == 2 && lib.ownTrack(0, 1, &second);
    if (lib.ownTrack(0, 0, &own)) {
        const dw::device::Track *t0 = img.track(0, 0);
        const bool same = hasShape(t0, own) && (!secondOwn || hasShape(img.track(0, 1), second));
        // A raw image may keep track 0 padded to a full track. Nothing in the bytes tells padding from empty sectors,
        // and a raw file has no IDs or density, so a track 0 of full size counts neither for nor against the format.
        const bool padded = !same && !haveIds && img.rawLayout().everyTrackAlike() && t0 && !t0->secs.isEmpty() &&
                            qint64(t0->secs.size()) * t0->secs[0].size >= qint64(own.sectrk) * own.seclen;
        if (same) { ++c.agrees; c.evidence << QString("track 0 is %1, as this format's is").arg(own.shape()); }
        else if (padded) c.evidence << QString("track 0 is a full track: this format's %1 x %2 bytes, padded, or not this format").arg(own.sectrk).arg(own.seclen);
        else { --c.agrees; c.evidence << "track 0 is not the shape this format gives it"; }
    }
    if (lib.acornDfs) {
        int sl = 0;
        if (Cpm::isAcornDfsCatalogue(discStart(img, 512, &sl))) {
            ++c.agrees;
            c.evidence << "track 0 holds the DFS catalogue Acorn's CP/M writes ($.CPMDISC)";
        }
    }
    if (haveIds && lib.secbase >= 0) {
        const bool same = lib.secbase == sh.firstId;
        c.agrees += same ? 1 : -1;
        c.evidence << (same ? QString("sector IDs start at %1, as this format's do").arg(lib.secbase)
                            : QString("sector IDs start at %1, this format's at %2").arg(sh.firstId).arg(lib.secbase));
    }
}

} // namespace Detect
