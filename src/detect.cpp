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
#include "detect.h"
#include "torchfs.h"

#include <QCryptographicHash>
#include <QHash>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <climits>

namespace Detect {

namespace {

// ------------------------------------------------------------------------------------------- reading

bool readLogical(const dw::device::Container &img, const Cpm::Format &f, qint64 off, int len, QByteArray *out) {
    out->clear();
    out->reserve(len);
    const int sl = f.seclen;
    qint64 abs = qint64(f.dataStart) * sl + off;
    QByteArray s;
    while (len > 0) {
        int lsec = int(abs / sl), within = int(abs % sl);
        int c, h, i;
        if (!f.locate(lsec, &c, &h, &i) || c >= img.cylinders() || h >= img.heads()) return false;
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

// KInert: a user entry that holds nothing and has a name no CP/M could have made (see Cpm::Volume::inertEntry);
// one is tolerated (a real Acorn Z80 disc has one), more count as nonsense.
enum Kind { KEmpty, KFile, KOther, KLabel, KStamp, KBad, KInert };

struct EInfo {
    Kind k = KEmpty;
    int user = 0, ex = 0, s2 = 0, rc = 0;
    QByteArray name;            // 11 bytes, attribute bits cleared
    const unsigned char *raw = nullptr;
};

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

struct DirScore {
    double score = 0;
    int fileEntries = 0, bad = 0, badPtr = 0, cross = 0, exact = 0, mismatch = 0, widePtr = 0, labels = 0, stamps = 0, inert = 0;
    int files = 0, lowest = INT_MAX;
};

DirScore scoreDir(const Cpm::Format &f, const QVector<EInfo> &ent) {
    DirScore d;
    QSet<int> used;
    QSet<QByteArray> extKeys, names;
    int dupExt = 0, sparse = 0;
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
        case KFile: {
            d.fileEntries++;
            int lext = (x.s2 & 0x3F) * 32 + (x.ex & 0x1F);
            int recs = (x.ex & f.exm) * 128 + qMin(x.rc, 128);
            QByteArray key = QByteArray(1, char(x.user)) + x.name;
            names.insert(key);
            QByteArray ek = key + QByteArray::number(lext);
            if (extKeys.contains(ek)) dupExt++;
            extKeys.insert(ek);
            int nz = 0;
            bool zeroSeen = false;
            for (int k = 0; k < f.ptrsPerEntry; ++k) {
                int b = f.ptr16 ? (x.raw[16 + 2 * k] | x.raw[17 + 2 * k] << 8) : x.raw[16 + k];
                if (!b) { zeroSeen = true; continue; }
                if (zeroSeen) sparse++;
                ++nz;
                if (b > f.dsm || b < f.dirBlocks) { d.badPtr++; continue; }
                if (used.contains(b)) d.cross++;
                used.insert(b);
                d.lowest = qMin(d.lowest, b);
            }
            int need = (recs * 128 + f.blocksize - 1) / f.blocksize;
            if (nz == need) d.exact++; else d.mismatch++;
            // Two-byte pointers read as one-byte ones come out as block, 0, block, 0, ...: read as words, at least two
            // small numbers in a row, then zeros, as many as the records need. A disc that really has one-byte
            // pointers has a nonzero byte next to each of them, so its words are 256 or more.
            if (!f.ptr16) {
                int words = 0;
                for (int k = 0; k < 8; ++k) {
                    int w = x.raw[16 + 2 * k] | x.raw[17 + 2 * k] << 8;
                    if (w == 0) break;
                    if (w > 255) { words = 0; break; }
                    ++words;
                }
                bool tail = true;
                for (int k = 2 * words; k < 16; ++k) if (x.raw[16 + k]) tail = false;
                if (words >= 2 && tail && words == need) d.widePtr++;
            }
            break;
        }
        }
    }
    d.files = names.size();
    d.score += 4.0 * d.fileEntries + 2.0 * d.exact - 3.0 * d.mismatch - 15.0 * d.bad - 8.0 * d.badPtr - 8.0 * d.cross -
               8.0 * dupExt - 1.0 * sparse + 1.0 * qMin(d.labels, 1) + 0.5 * d.stamps;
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

bool isTextByte(unsigned char c) {
    c &= 0x7F;                          // WordStar sets bit 7 on some characters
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

struct ContentScore { int textGood = 0, textBad = 0, startsBlank = 0, comGood = 0, comBad = 0, blankSectors = 0, zeroFiles = 0; };

ContentScore scoreContents(const dw::device::Container &img, const Cpm::Format &f, const QVector<EInfo> &ent) {
    ContentScore cs;
    // gather files: key -> (lext, entry index)
    QMap<QByteArray, QVector<QPair<int, int>>> files;
    for (int i = 0; i < qMin(f.maxdir, ent.size()); ++i)
        if (ent[i].k == KFile) {
            const EInfo &x = ent[i];
            files[QByteArray(1, char(x.user)) + x.name].append(qMakePair((x.s2 & 0x3F) * 32 + (x.ex & 0x1F), i));
        }
    int examined = 0;
    for (auto it = files.begin(); it != files.end() && examined < 32; ++it) {
        auto l = it.value();
        std::sort(l.begin(), l.end());
        const EInfo &x0 = ent[l.first().second];
        if ((l.first().first & ~f.exm) != 0) continue;            // starts with a hole: skip
        int recs0 = (x0.ex & f.exm) * 128 + qMin(x0.rc, 128);
        if (recs0 == 0) continue;
        int firstBlock = f.ptr16 ? (x0.raw[16] | x0.raw[17] << 8) : x0.raw[16];
        if (firstBlock == 0 || firstBlock > f.dsm || firstBlock < f.dirBlocks) continue;
        // read up to 8K of the first extent, block by block
        QByteArray data;
        bool ok = true;
        for (int k = 0; k < f.ptrsPerEntry && data.size() < 8192 && data.size() < recs0 * 128; ++k) {
            int b = f.ptr16 ? (x0.raw[16 + 2 * k] | x0.raw[17 + 2 * k] << 8) : x0.raw[16 + k];
            if (b == 0 || b > f.dsm) break;
            QByteArray chunk;
            int want = qMin(f.blocksize, recs0 * 128 - data.size());
            if (!readLogical(img, f, qint64(b) * f.blocksize, want, &chunk)) { ok = false; break; }
            data += chunk;
        }
        if (!ok || data.size() < 128) continue;
        // the file's real end: the last record's byte count (cpmtools, CP/M 3), else trailing NUL / E5 padding
        if (l.size() == 1 && x0.raw[13] > 0 && x0.raw[13] < 128 && data.size() == recs0 * 128)
            data.truncate(data.size() - (128 - x0.raw[13]));
        else if (l.size() == 1 && data.size() == recs0 * 128 && data.indexOf(char(0x1A)) < 0)
            while (!data.isEmpty() && (data.endsWith(char(0)) || data.endsWith(char(0xE5)))) data.chop(1);
        if (data.isEmpty()) continue;
        ++examined;
        // Sectors that were never written (all E5) inside a file, and files of nothing but zeros, mean the blocks came
        // from the wrong place: a wrong side order or reserved-track count lands file blocks on unwritten sectors.
        // Real files have the odd one (Osborne's diagnostic discs have a few), so this only ranks rival readings.
        {
            const int ss = f.seclen;
            bool allZero = data.size() >= ss;
            for (int o = 0; o + ss <= data.size(); o += ss) {
                const QByteArray sct = data.mid(o, ss);
                if (sct.count(char(0xE5)) == ss) cs.blankSectors++;
                if (sct.count(char(0)) != ss) allZero = false;
            }
            if (allZero) cs.zeroFiles++;
        }
        QByteArray first = data.left(128);
        if (first.size() == 128 && first.count(char(0xE5)) == 128) { cs.startsBlank++; continue; }
        QByteArray ext = x0.name.mid(8, 3);
        if (ext == "COM") {
            static const QByteArray starts = QByteArray::fromHex("c3312111013e0e2acd3aaff318eddd fd06c5d5e5f5 2232 00");
            if (starts.contains(first[0])) cs.comGood++; else cs.comBad++;
            continue;
        }
        // a text file shorter than a record is its text, a ^Z, then padding: judge the text only
        const int z = first.indexOf(char(0x1A));
        const QByteArray head = z >= 16 ? first.left(z) : first;
        bool textual = textExtension(x0.name) || printable(head) >= 0.97;
        if (!textual || printable(head) < 0.80) {
            static const QSet<QByteArray> sure = {"TXT", "ASM", "MAC", "Z80", "SUB", "PRN", "LST"};
            if (sure.contains(x0.name.mid(8, 3)) && printable(head) < 0.5) cs.textBad++;
            continue;
        }
        // a text file should be text record after record until its end-of-file mark
        bool good = true;
        int eof = data.indexOf(char(0x1A));
        int records = (data.size() + 127) / 128;
        for (int r = 0; r < records; ++r) {
            if (eof >= 0 && r * 128 > eof) break;
            QByteArray rec = data.mid(r * 128, 128);
            if (eof >= 0 && eof < r * 128 + 128) rec = rec.left(eof - r * 128);
            if (rec.size() >= 16 && printable(rec) < 0.85) { good = false; break; }
        }
        if (good) cs.textGood++; else cs.textBad++;
    }
    return cs;
}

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

bool physicallyFits(const Cpm::Format &f, const dw::device::Container &img, const dw::device::Shape &sh) {
    if (img.kind() == dw::device::Kind::Raw) {
        const dw::device::RawLayout &l = img.rawLayout();
        if (f.t0sectrk > 0 && l.t0sectrk > 0 && (f.t0sectrk != l.t0sectrk || f.t0seclen != l.t0seclen)) return false;
        // side after side: a disc with a filesystem per side (each with its own track 0), or a two-sided outback one
        if (l.sideBySide && l.heads == 2) {
            // (every track alike: an outback disc, or one per side whose track 0 is padded to a full track or, a format
            // that exists with a disc on each side, has no track 0 of its own: rm-sd)
            if (l.t0sectrk > 0) { if (!f.separateSides) return false; }
            else if (f.separateSides ? (f.t0sectrk == 0 && !f.twoSidedOk) : (f.physHeads != 2 || f.sides != Cpm::SideOrder::OutBack)) return false;
        }
        if (f.separateSides) return f.seclen == l.seclen && f.sectrk == l.sectrk && l.heads == 2 && f.cylinders <= l.cyls;
        return f.seclen == l.seclen && f.sectrk == l.sectrk && f.physHeads == l.heads && f.cylinders <= l.cyls &&
               qint64(f.tracks) * f.sectrk + f.offsetSectors <= qint64(l.cyls) * l.heads * l.sectrk;
    }
    if (f.seclen != sh.seclen || f.sectrk != sh.sectrk) return false;
    if (f.physHeads != sh.heads) return false;
    if (f.offsetSectors) return false;
    return f.cylinders <= sh.cyls + 1 && f.cylinders >= sh.cyls - 4;
}

// ------------------------------------------------------------------------------------------- not CP/M at all

// An empty CP/M directory says nothing about the format, so every layout of the right shape reads one on a blank
// disc - and on any disc whose directory area happens to be E5 (an Acorn DFS disc formatted by Acorn's FORM, for
// one). Two checks stop such a disc being read as an empty CP/M disc: the data area must not hold data that no
// directory entry accounts for, and the disc must not carry another filesystem's own structures.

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
        int c, h, i;
        for (int l = g.offsetSectors; l < g.dataStart; ++l)
            if (g.locate(l, &c, &h, &i)) boot.insert(key(c, h, i));
    }
    int n = 0;
    QByteArray s;
    for (int c = 0; c < img.cylinders(); ++c)
        for (int h = 0; h < img.heads(); ++h)
            for (int i = 0; i < img.sectorCount(c, h); ++i) {
                if (boot.contains(key(c, h, i)) || !img.read(c, h, i, &s)) continue;
                for (int r = 0; r + 128 <= s.size(); r += 128)
                    if (s.mid(r, 128).count(s[r]) != 128) ++n;
            }
    return n;
}

Candidate evaluateSide(const dw::device::Container &img, const Cpm::Format &f, int head);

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

// Torch CP/N (format key "torchcpn"): its own directory, not a CP/M one. A reading needs the map's fixed bits;
// then +4 a file, +2 a file whose index chain is sound, -15 an entry that isn't a file, -8 a broken chain or a sector
// used twice, +10 for the map and +6 for the formatter's two sectors.
Candidate evaluateTorch(const dw::device::Container &img, Candidate c) {
    Torch::Scan s = Torch::scan([&](int n, QByteArray *out) { return readLogical(img, c.fmt, qint64(n) * Torch::SecLen, Torch::SecLen, out); });
    if (!s.readable) { c.score = -1e9; c.evidence << "the Torch CP/N directory tracks can't be read with this layout"; return c; }
    if (!s.mapOk) { c.score = -1e9; c.evidence << "no Torch CP/N allocation map here (its fixed bits are missing)"; return c; }
    c.files = s.files;
    c.fileEntries = s.files;
    c.badEntries = s.bad;
    c.badPointers = s.badPtr;
    c.crossLinks = s.cross;
    c.exactCounts = s.exact;
    c.score = 10 + 4.0 * s.files + 2.0 * s.exact - 15.0 * s.bad - 8.0 * (s.badPtr + s.cross);
    c.evidence << QString("%1 files in %2 directory entries (Torch CP/N)").arg(s.files).arg(s.files + s.bad);
    c.evidence << "a Torch CP/N allocation map (its fixed bits set, the directory tracks in use)";
    if (s.signature) { c.score += 6; c.evidence << "track 1 sectors 8-9 hold the bytes Torch's formatter writes"; }
    if (s.bad) c.evidence << QString("%1 directory entries make no sense").arg(s.bad);
    if (s.badPtr) c.evidence << QString("%1 files whose index sectors don't hold together").arg(s.badPtr);
    if (s.cross) c.evidence << QString("%1 sectors used twice").arg(s.cross);
    if (s.files) c.evidence << QString("index chains match the record counts in %1 of %2 files").arg(s.exact).arg(s.files);
    c.evidence.prepend("signature:" + QString(QCryptographicHash::hash(("torch|" + s.names.join('|')).toUtf8(), QCryptographicHash::Md5).toHex()));
    c.base = c.score;
    c.baseLines = c.evidence.size();
    return c;
}

} // namespace

QString otherFilesystem(const dw::device::Container &img) { return foreignFilesystem(img); }

QString Candidate::key() const {
    const Cpm::Format &f = fmt;
    QString sk;
    for (int v : f.xlat) sk += QString::number(v) + ",";
    return QString(f.complement ? "inv|" : "") + QString("%1x%2x%3x%4x%5|").arg(raw.seclen).arg(raw.sectrk).arg(raw.heads).arg(raw.t0sectrk).arg(raw.sideBySide) +
           QString("%1|%2|%3|%4|%5|").arg(f.seclen).arg(f.sectrk).arg(f.tracks).arg(f.separateSides ? 9 : f.physHeads == 1 ? 0 : int(f.sides)).arg(f.dataStart) +
           QString("%1|%2|%3|%4%5|%6").arg(f.blocksize).arg(f.maxdir).arg(f.dirBlocks).arg(sk).arg(f.torch ? "|torch" : "").arg(f.dsm);
}

Candidate evaluate(const dw::device::Container &img, const Cpm::Format &fIn, bool deep) {
    Candidate c;
    c.fmt = fIn;
    QString e;
    if (!c.fmt.derived && !c.fmt.derive(&e)) { c.score = -1e9; c.evidence << "invalid: " + e; return c; }
    if (img.kind() == dw::device::Kind::Raw) c.raw = img.rawLayout();
    if (c.fmt.torch) return evaluateTorch(img, c);
    QByteArray dir;
    if (!readLogical(img, c.fmt, 0, c.fmt.maxdir * 32, &dir)) {
        c.score = -1e9;
        c.evidence << "the directory area can't be read with this layout";
        return c;
    }
    QVector<EInfo> ent = classifyAll(dir);
    DirScore d = scoreDir(c.fmt, ent);
    c.score = d.score;
    c.files = d.files;
    c.fileEntries = d.fileEntries;
    c.badEntries = d.bad;
    c.badPointers = d.badPtr;
    c.crossLinks = d.cross;
    c.exactCounts = d.exact;
    c.widePointers = d.widePtr;
    c.evidence << QString("%1 files in %2 directory entries").arg(d.files).arg(d.fileEntries);
    if (d.bad) c.evidence << QString("%1 directory entries make no sense").arg(d.bad);
    if (d.badPtr) c.evidence << QString("%1 block pointers out of range").arg(d.badPtr);
    if (d.cross) c.evidence << QString("%1 blocks claimed twice").arg(d.cross);
    if (d.fileEntries) c.evidence << QString("block counts match record counts in %1 of %2 entries").arg(d.exact).arg(d.fileEntries);
    if (d.fileEntries && d.lowest == c.fmt.dirBlocks) c.evidence << "the first file block follows the directory";
    if (d.inert) c.evidence << QString("%1 directory entr%2 holding nothing, with a name no CP/M would make (not a file)")
                                   .arg(d.inert).arg(d.inert == 1 ? "y" : "ies");
    if (d.labels) c.evidence << "has a CP/M 3 disc label";
    if (d.stamps) {
        c.evidence << "has CP/M 3 / P2DOS time stamp entries";
        if (c.fmt.os == Cpm::Os::V22) c.fmt.os = Cpm::Os::V3;
    }
    if (deep && d.fileEntries) {
        ContentScore cs = scoreContents(img, c.fmt, ent);
        c.textGood = cs.textGood;
        c.textBad = cs.textBad;
        c.startsBlank = cs.startsBlank;
        c.score += 3.0 * cs.textGood - 8.0 * cs.textBad - 4.0 * cs.startsBlank + 1.0 * cs.comGood - 1.0 * cs.comBad -
                   1.0 * cs.blankSectors - 4.0 * cs.zeroFiles;
        if (cs.blankSectors) c.evidence << QString("%1 never-written sector%2 inside files").arg(cs.blankSectors).arg(cs.blankSectors == 1 ? "" : "s");
        if (cs.zeroFiles) c.evidence << QString("%1 file%2 of nothing but zeros").arg(cs.zeroFiles).arg(cs.zeroFiles == 1 ? "" : "s");
        if (cs.textGood || cs.textBad) c.evidence << QString("text files read as text: %1 of %2").arg(cs.textGood).arg(cs.textGood + cs.textBad);
        if (cs.comGood || cs.comBad) c.evidence << QString(".COM files starting with a likely instruction: %1 of %2").arg(cs.comGood).arg(cs.comGood + cs.comBad);
        if (cs.startsBlank) c.evidence << QString("%1 files start in never-written (E5) space").arg(cs.startsBlank);
    }
    c.evidence.prepend("signature:" + QString(QCryptographicHash::hash(listingSignature(c.fmt, ent).toUtf8(), QCryptographicHash::Md5).toHex()));
    c.base = c.score;
    c.baseLines = c.evidence.size();
    return c;
}

Candidate reevaluate(const dw::device::Container &img, const Candidate &old) {
    Candidate fresh = evaluate(img, old.fmt, true);
    if (fresh.score < -1e8) return old;
    Candidate c = old;
    c.score = old.score - old.base + fresh.score;
    c.base = fresh.score;
    c.files = fresh.files; c.fileEntries = fresh.fileEntries; c.badEntries = fresh.badEntries;
    c.badPointers = fresh.badPointers; c.crossLinks = fresh.crossLinks; c.exactCounts = fresh.exactCounts; c.widePointers = fresh.widePointers;
    c.textGood = fresh.textGood; c.textBad = fresh.textBad; c.startsBlank = fresh.startsBlank;
    c.evidence = fresh.evidence + old.evidence.mid(old.baseLines);
    c.baseLines = fresh.baseLines;
    return c;
}

namespace {
Candidate evaluateSide(const dw::device::Container &img, const Cpm::Format &f, int head) {
    Cpm::Format g = f;
    g.fixedHead = head;
    g.derived = false;
    return evaluate(img, g, false);
}
} // namespace

void scoreKnownFormat(Candidate *cp, const Cpm::Format &lib, const dw::device::Container &img) {
    Candidate &c = *cp;
    const bool haveIds = img.kind() != dw::device::Kind::Raw;
    const dw::device::Shape sh = img.shape();
    c.fromLibrary = true;
    c.score += 3;
    c.evidence << "a known format (" + lib.origin + ")";
    if (lib.t0sectrk > 0) {
        const dw::device::Track *t0 = img.track(0, 0);
        bool same = t0 && t0->secs.size() == lib.t0sectrk && !t0->secs.isEmpty() && t0->secs[0].size == lib.t0seclen &&
                    (t0->mode < 0 || (t0->mode <= 2) == lib.t0fm);
        // A raw image may keep track 0 padded to a full track. Nothing in the bytes tells padding from empty sectors,
        // and a raw file has no IDs or density, so a track 0 of full size counts neither for nor against the format.
        const bool padded = !same && !haveIds && img.rawLayout().t0sectrk == 0 && t0 && !t0->secs.isEmpty() &&
                            qint64(t0->secs.size()) * t0->secs[0].size >= qint64(lib.t0sectrk) * lib.t0seclen;
        if (same) { c.score += 3; c.evidence << QString("track 0 is %1 x %2 %3, as this format's is").arg(lib.t0sectrk).arg(lib.t0seclen).arg(lib.t0fm ? "FM" : "MFM"); }
        else if (padded) c.evidence << QString("track 0 is a full track: this format's %1 x %2 bytes, padded, or not this format").arg(lib.t0sectrk).arg(lib.t0seclen);
        else { c.score -= 3; c.evidence << "track 0 is not the shape this format gives it"; }
    }
    if (lib.acornDfs) {
        int sl = 0;
        if (Cpm::isAcornDfsCatalogue(discStart(img, 512, &sl))) {
            c.score += 6;
            c.evidence << "track 0 holds the DFS catalogue Acorn's CP/M writes ($.CPMDISC)";
        }
    }
    if (haveIds && lib.secbase >= 0) {
        if (lib.secbase == sh.firstId) { c.score += 4; c.evidence << QString("sector IDs start at %1, as this format's do").arg(lib.secbase); }
        else { c.score -= 6; c.evidence << QString("sector IDs start at %1, this format's at %2").arg(sh.firstId).arg(lib.secbase); }
    }
}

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
    double p = 0;
    for (int t = reserved; t < f.tracks; ++t) {
        int c, h, i;
        if (!f.locate(t * f.sectrk, &c, &h, &i)) continue;
        const dw::device::Track *tr = img.track(c, h);
        if (tr && int(tr->secs.size()) == f.sectrk && tr->secs[0].size == f.seclen) continue;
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
    if (c.fromLibrary || c.fmt.torch || c.raw.t0sectrk > 0) return QString();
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

// A format with a track 0 of its own size: one side, or two sides, each side with its own track 0 - a disc with a
// filesystem per side, or one over both sides.
static void addOwnTrack0Layouts(QVector<RawLayout> *layouts, const Cpm::Format &f, qint64 size) {
    RawLayout l;
    l.seclen = f.seclen; l.sectrk = f.sectrk; l.t0sectrk = f.t0sectrk; l.t0seclen = f.t0seclen;
    l.cyls = f.physHeads == 1 ? f.tracks : f.cylinders;
    addSidedLayouts(layouts, l, f.physHeads == 1, size);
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
    // An outback disc (side 0 out, side 1 back) is sometimes kept as all of side 0, then all of side 1: Acorn
    // Z80 discs saved that way (installation and application discs). No search over the cylinder-by-cylinder
    // layout can read that, so the whole-size image is tried side after side as well.
    if (f.physHeads == 2 && f.sides == Cpm::SideOrder::OutBack && !f.offsetSectors && size == full) {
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
        if (f.t0sectrk > 0 && !f.offsetSectors) addOwnTrack0Layouts(&layouts, f, size);
        else addEvenLayouts(&layouts, f, size);
    }
    addCommonLayouts(&layouts, size);
    addShortTrack0Layouts(&layouts, size);
    return layouts;
}

// ------------------------------------------------------------- detection, stage 2: the known formats

// Reads a raw image with this layout, its sector IDs from firstId.
static bool useLayout(dw::device::Container &img, RawLayout l, int firstId = 1) {
    QString e;
    l.firstId = firstId;
    return img.setRawLayout(l, &e);
}

namespace {
// The image as one physical layout reads it: a raw image's layout being tried, or the container's own shape.
struct Attempt {
    Attempt(const dw::device::Container &image, const RawLayout &l)
        : img(image), shape(image.shape()), raw(image.kind() == dw::device::Kind::Raw), heads(raw ? l.heads : shape.heads),
          cyls(raw ? l.cyls : shape.cyls), seclen(raw ? l.seclen : shape.seclen), sectrk(raw ? l.sectrk : shape.sectrk),
          sideAfterSide(raw && l.sideBySide && l.heads == 2 && l.t0sectrk == 0) {}
    bool fits(const Cpm::Format &f) const { return physicallyFits(f, img, shape); }

    const dw::device::Container &img;
    const dw::device::Shape shape;
    const bool raw;
    const int heads, cyls, seclen, sectrk;
    // a raw file read side after side for an outback format (addEvenLayouts): only the known formats are tried on it
    const bool sideAfterSide;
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

// The points for a separate disc on each side: whether side 1 reads as one too, and track 0's shape.
static void scoreSeparateSides(Candidate *c, const Candidate &side1, const Cpm::Format &lib, const dw::device::Container &img) {
    c->fromLibrary = true;
    c->score += 3;
    c->evidence << "a known format (" + lib.origin + "), a separate disc on each side";
    if (side1.score > -5) {
        c->score += 2 + qMax(0.0, side1.score) * 0.5;
        c->evidence << QString("side 1: %1 files, %2").arg(side1.files).arg(side1.badEntries ? "with nonsense entries" : "a sensible directory");
    } else {
        c->score -= 4;
        c->evidence << "side 1 doesn't read as a disc of this format";
    }
    if (lib.t0sectrk > 0 && track0OnBothSides(img, lib)) {
        c->score += 3;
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
    if (c.score <= -1e8) return;
    Cpm::Format s1 = c.fmt;
    s1.fixedHead = 1;
    s1.derived = false;
    scoreSeparateSides(&c, evaluate(a.img, s1, true), lib, a.img);
    all->append(c);
}

// A library format as this disc could have it: a definition that doesn't say how many sides is tried both ways.
static bool fitToDisc(const Attempt &a, Cpm::Format *f) {
    if (a.fits(*f)) return true;
    if (f->heads != 0 || f->tracks % 2 != 0) return false;
    f->heads = f->physHeads == 1 ? 2 : 1;
    QString e;
    return f->derive(&e) && a.fits(*f);
}

static void tryKnownFormats(const Attempt &a, QVector<Candidate> *all) {
    for (const Cpm::Format &lib : Cpm::library()) {
        trySeparateSides(a, lib, all);
        Cpm::Format f = lib;
        if (!fitToDisc(a, &f)) continue;
        Candidate c = evaluate(a.img, f, true);
        if (c.score < -1e8) continue;
        scoreKnownFormat(&c, f, a.img);
        noteSideAfterSide(a, &c);
        all->append(c);
    }
}

static void tryBootSectorSpec(const Attempt &a, QVector<Candidate> *all) {
    Cpm::Format spec;
    if (!pcwSpec(a.img, &spec) || !a.fits(spec)) return;
    Candidate c = evaluate(a.img, spec, true);
    if (c.score <= -1e8) return;
    c.score += 15;
    c.evidence << "described by the Amstrad boot sector spec";
    all->append(c);
}

// The format the user chose for this image before.
static void tryRememberedFormat(const Attempt &a, const Cpm::Format &f, QVector<Candidate> *all) {
    if (!a.fits(f)) return;
    Candidate c = evaluate(a.img, f, true);
    if (c.score <= -1e8) return;
    c.remembered = true;
    c.score += 20;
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
    if (a.sideAfterSide) return {};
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
            c.score = d.score;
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
    std::sort(found.begin(), found.end(), [](const Candidate &x, const Candidate &y) { return x.score > y.score; });
    return found;
}

// The best 16 found by searching, scored on the files too; one whose layout a known format has is given its name.
static void addBestFound(const Attempt &a, const QVector<Candidate> &found, QVector<Candidate> *all) {
    for (int i = 0; i < found.size() && i < 16; ++i) {
        Candidate c = evaluate(a.img, found[i].fmt, true);
        if (const Cpm::Format *known = libraryMatch(c.fmt, a.shape.firstId, !a.raw)) {
            Cpm::Format named = *known;
            QString e;
            named.derive(&e);
            c.fmt = named;
            if (c.evidence.join(' ').contains("time stamp") && c.fmt.os == Cpm::Os::V22) c.fmt.os = Cpm::Os::V3;
            c.fromLibrary = true;
            c.score += 3;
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
    if (f.torch || f.t0sectrk > 0 || f.offsetSectors || f.separateSides || f.boottrk < 1) return;
    int n = 0, len = 0;
    bool fm = true;
    if (img.kind() == dw::device::Kind::Raw) {
        n = c->raw.t0sectrk;
        len = c->raw.t0seclen;
    } else if (const dw::device::Track *t0 = img.track(0, 0)) {
        const dw::device::Shape sh = img.shape();
        bool oneSize = !t0->secs.isEmpty();
        for (const auto &x : t0->secs) oneSize = oneSize && x.size == t0->secs[0].size;
        if (oneSize && (t0->secs.size() != sh.sectrk || t0->secs[0].size != sh.seclen)) {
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
        if (c.files != 0 || c.remembered || c.score < -1e8 || c.fmt.torch) return false;   // Torch: its map says
        if (raw && !img.rawLayout().sameShape(c.raw) && !useLayout(img, c.raw)) return false;
        return emptyButUsed(img, c.fmt);
    };
    Dropped dropped;
    double bestScore = -1e9;
    QVector<Candidate> kept;
    for (const Candidate &c : std::as_const(*all)) {
        if (!usedButEmpty(c)) { kept.append(c); continue; }
        if (c.score > bestScore) { bestScore = c.score; dropped.layout = c.raw; }
        ++dropped.count;
    }
    *all = kept;
    return dropped;
}

// What tells apart readings that the directory and files score alike.
static void adjustScore(const dw::device::Container &img, Candidate *c) {
    if (img.kind() == dw::device::Kind::Raw) {
        if (!c->fromLibrary) c->score += plausibleGeometry(c->raw);      // only breaks ties between readings that are the same bytes
        if (c->raw.bytes() > img.rawFileSize()) {
            c->score -= 3;
            c->evidence << QString("needs the image to be %1 bytes; it is %2 (padded)").arg(c->raw.bytes()).arg(img.rawFileSize());
        }
    } else {
        QString note;
        const double pen = oddTrackPenalty(img, c->fmt, &note);
        if (pen > 0) { c->score -= pen; c->evidence << note; }
    }
    if (c->fromLibrary) {
        QStringList same;
        for (const Cpm::Format &l : Cpm::library())
            if (l.name != c->fmt.name && l.sameLayout(c->fmt)) same << l.name;
        if (!same.isEmpty()) c->evidence << "the same layout is also defined as " + same.join(", ");
    }
}

static bool ranksBefore(const Candidate &a, const Candidate &b) {
    if (a.score != b.score) return a.score > b.score;
    if (a.fromLibrary != b.fromLibrary) return a.fromLibrary;
    if (a.fmt.desc.isEmpty() != b.fmt.desc.isEmpty()) return !a.fmt.desc.isEmpty();
    return a.fmt.maxdir < b.fmt.maxdir;
}

static QString layoutInWords(const RawLayout &l) {
    return QString("%1 x %2, %3 cylinder%4, %5").arg(l.sectrk).arg(l.seclen).arg(l.cyls)
        .arg(l.cyls == 1 ? "" : "s", l.heads == 2 ? "two sides" : "one side");
}

// The best readings, at most keep, one per layout.
static QVector<Candidate> rankReadings(QVector<Candidate> all, bool raw, int keep) {
    std::stable_sort(all.begin(), all.end(), ranksBefore);
    QVector<Candidate> ranked;
    QSet<QString> seen;
    QHash<QString, int> sigRow;
    QHash<QString, QStringList> alsoReads;
    for (const Candidate &c : std::as_const(all)) {
        // a reading whose "directory" is mostly nonsense is no reading at all
        if (c.badEntries > 0 && c.badEntries * 2 >= c.fileEntries) continue;
        if (c.score < -5) continue;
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

// Every reading any stage finds, unranked. A raw image is left with the last layout tried.
static QVector<Candidate> findReadings(dw::device::Container &img, const QVector<RawLayout> &layouts, const QString &remembered) {
    const bool raw = img.kind() == dw::device::Kind::Raw;
    const QVector<Cpm::Format> chosenBefore = remembered.isEmpty() ? QVector<Cpm::Format>() : Cpm::parseDiskdefs(remembered, "remembered", nullptr);
    QVector<Candidate> all;
    for (const RawLayout &layout : layouts) {
        if (raw && !useLayout(img, layout)) continue;
        const Attempt a(img, layout);
        if (a.seclen <= 0 || a.sectrk <= 0) continue;
        tryKnownFormats(a, &all);
        tryBootSectorSpec(a, &all);
        if (!chosenBefore.isEmpty()) tryRememberedFormat(a, chosenBefore.first(), &all);
        addBestFound(a, searchLayouts(a, raw ? img.rawLayout() : RawLayout()), &all);
    }
    return all;
}

// ------------------------------------------------------------- detection, stage 5: the report

static QString physicalInWords(const dw::device::Container &img) {
    const bool raw = img.kind() == dw::device::Kind::Raw;
    const dw::device::Shape sh = img.shape();
    QString s = QString("%1: %2 cylinder%3, %4 side%5, %6 x %7-byte sectors per track")
                    .arg(dw::device::kindName(img.kind())).arg(sh.cyls).arg(sh.cyls == 1 ? "" : "s").arg(sh.heads)
                    .arg(sh.heads == 1 ? "" : "s").arg(sh.sectrk).arg(sh.seclen);
    if (!raw) s += QString(", sector IDs from %1").arg(sh.firstId);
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
// The readings that score nearly as well as the best: one that reads another directory, and a known format that reads
// the same files.
struct Rivals {
    const Candidate *other = nullptr, *sameFiles = nullptr;
};
} // namespace

static Rivals findRivals(const QVector<Candidate> &ranked) {
    const Candidate &best = ranked.first();
    Rivals r;
    for (int i = 1; i < ranked.size(); ++i) {
        const Candidate &o = ranked[i];
        if (o.score < best.score - 6) break;
        if (o.evidence.first() != best.evidence.first()) { if (!r.other) r.other = &o; }
        else if (!r.sameFiles && o.fromLibrary) r.sameFiles = &o;
    }
    return r;
}

// block, 0, block, 0, ... in most entries: two-byte pointers read as one-byte ones (the Tatung Einstein's)
static bool hasWidePointers(const Candidate &c) { return c.widePointers > 0 && c.widePointers * 2 >= c.fileEntries; }

static bool isClean(const Candidate &c) {
    // Pointers that don't add up to the records (more than a quarter of the file entries) mean the layout is wrong
    // - block size, pointer width - even when nothing else is: a two-byte-pointer directory read with one-byte
    // pointers lists every file at the right size with half its blocks missing. None of the real discs we test on has one.
    const int unevenEntries = c.fileEntries - c.exactCounts;
    return c.badEntries == 0 && c.badPointers == 0 && c.crossLinks == 0 && c.textBad * 4 <= c.textGood &&
           unevenEntries * 4 <= c.fileEntries && !hasWidePointers(c);
}

// The best reading has no files: a known format's or the user's choice (report() has refused the others).
static void reportEmptyDisc(const Rivals &rivals, bool badSectors, Result *res) {
    const Candidate &best = res->ranked.first();
    res->confidence = "low";
    res->why = "The directory is empty, so the contents can't tell formats apart: " +
               QString(best.fromLibrary ? "the known format " + best.fmt.name + " was chosen from the disc's shape."
                                        : "no known format has this shape.");
    res->safeToWrite = best.remembered || (best.fromLibrary && !rivals.other && !rivals.sameFiles && !badSectors);
    if (!res->safeToWrite) res->next << Next::ConfirmFormat;
}

// How sure the best reading is, against its rivals.
static void reportConfidence(const Rivals &rivals, Result *res) {
    if (rivals.other) {
        res->confidence = "low";
        res->why = QString("Another layout (%1) reads a different directory and scores nearly as well.").arg(rivals.other->fmt.name);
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
                       (best.remembered || (best.fromLibrary && !rivals.sameFiles));
    if (!foreign.isEmpty() && !best.remembered) {
        res->safeToWrite = false;
        if (res->confidence == "high") res->confidence = "medium";
        res->why += " The disc also looks like " + foreign + ".";
    }
    if (!res->safeToWrite) res->next << Next::ConfirmFormat;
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
    const bool badSectors = img.shape().badSectors != 0;
    if (best.files == 0) reportEmptyDisc(rivals, badSectors, res);
    else reportFiles(rivals, badSectors, foreign, res);
}

Result detect(dw::device::Container &img, const QString &remembered, int keep) {
    Result res;
    const bool raw = img.kind() == dw::device::Kind::Raw;
    const dw::device::Container::ReadAhead ahead(&img);      // every layout tried reads much the same sectors again

    const QVector<RawLayout> layouts = raw ? rawLayouts(img.rawFileSize()) : QVector<RawLayout>{RawLayout()};   // (the container's own)
    if (layouts.isEmpty()) {
        res.physical = QString("raw image of %1 bytes, a size no known format or common geometry has").arg(img.rawFileSize());
        noReading(&res, QString());
        return res;
    }

    QVector<Candidate> all = findReadings(img, layouts, remembered);
    const RawLayout lastLayout = raw ? img.rawLayout() : RawLayout();
    for (Candidate &c : all) {
        if (raw && !c.raw.valid()) c.raw = lastLayout;
        recordOwnTrack0(img, &c);
    }
    const Dropped dropped = dropEmptyButUsed(img, &all);
    if (raw && !img.rawLayout().sameShape(lastLayout)) useLayout(img, lastLayout, lastLayout.firstId);
    for (Candidate &c : all) adjustScore(img, &c);
    res.ranked = rankReadings(all, raw, keep);

    if (raw && (!res.ranked.isEmpty() || dropped.layout.valid())) {
        const RawLayout l = res.ranked.isEmpty() ? dropped.layout : res.ranked.first().raw;
        useLayout(img, l, l.firstId);
    }
    res.physical = physicalInWords(img);
    report(img, dropped.count > 0, &res);
    return res;
}

} // namespace Detect
