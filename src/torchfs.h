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
// torchfs.h - Torch CP/N's filesystem (format key "torchcpn"): CP/M files, kept another way.
//
// A Torch disc is 80 cylinders x 2 sides x 10 x 256 bytes. Logical sector n = (cylinder * 2 + side) * 10 + sector,
// so a disc address word, cylinder << 5 | side << 4 | sector, gives n = (word >> 4) * 10 + (word & 15).
//   sectors 0-15   directory: 256 entries of 16 bytes (all zero = never used; address FFFF = deleted)
//   sectors 16-17  allocation map: 256 words, word t (t = cylinder * 2 + side) bit s = sector s in use; bits 10-15
//                  always set; words 160-255 FC00 (FFFF on some discs)
//   sectors 18-19  the same bytes on every disc seen but one (written when the disc is formatted)
// Directory entry: word 0 = the file's first index sector (bit 15: an L2 sector, else L3; FFFF: a deleted file,
// whose name, user and record count stay and whose sectors are freed in the map; the slot can be reused), word 1 =
// highest record number (records - 1), byte 4 user (0-31), bytes 5-15 the 8+3 name with attributes in bit 7 (5-8 F1'-F4',
// 13 read-only, 14 system, 15 archived). An L3 sector lists up to 128 data sectors, each word flagged 4000 (first
// 128-byte record in use) and 8000 (second); an L2 sector lists up to 128 L3 sectors (no flags). Files of up to
// 128 sectors have one L3, larger ones an L2. See AGENTS.md for how each fact was checked.
//
// Torch::Fs is the filesystem itself: a Cpm::Store (cpmstore.h), so the adapter and the window see CP/M files on it as on
// any CP/M disc.
#pragma once

#include <QByteArray>
#include <QMap>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

#include "cpmstore.h"

namespace Torch {

constexpr int Tracks = 160, SecPerTrack = 10, SecLen = 256, Sectors = Tracks * SecPerTrack;
constexpr int DirSectors = 16, MapSector = 16, FormatterSector = 18, Reserved = 20;   // logical sectors 0-19
constexpr int Entries = 256, EntrySize = 16, PtrsPerSector = 128, MaxUser = 31;
constexpr quint16 L2Flag = 0x8000, NoData = 0xFFFF, AddrMask = 0x3FFF;
constexpr quint16 FirstRecord = 0x4000, SecondRecord = 0x8000, MapFixed = 0xFC00;

// Map words beyond the disc (160-255): FC00 on some discs, FFFF on others
inline bool beyondOk(quint16 v) { return v == MapFixed || v == 0xFFFF; }
inline bool validAddr(quint16 w) { w &= AddrMask; return (w >> 4) < Tracks && (w & 15) < SecPerTrack; }
inline int lsecOf(quint16 w) { w &= AddrMask; return (w >> 4) * SecPerTrack + (w & 15); }
inline quint16 addrOf(int lsec) { return quint16((lsec / SecPerTrack) << 4 | (lsec % SecPerTrack)); }
inline quint16 word(const QByteArray &b, int i) { return quint16(quint8(b[2 * i]) | quint8(b[2 * i + 1]) << 8); }
inline void setWord(QByteArray *b, int i, quint16 v) { (*b)[2 * i] = char(v & 0xFF); (*b)[2 * i + 1] = char(v >> 8); }

QByteArray formatterSectors();      // sectors 18-19 (512 bytes) as Torch discs have them (sector 19 byte 254 varies: 85 here)
QByteArray emptyMap();              // the map (512 bytes) of a disc with no files

// Reads logical sector n (256 bytes); false if it can't.
typedef std::function<bool(int, QByteArray *)> SectorReader;

// A file's sectors, found by following its index from the directory entry.
struct Walk {
    QVector<int> index, data;       // logical sectors: the L2/L3 sectors, then the data in file order
    QVector<quint16> flags;         // each data sector's record flags (FirstRecord | SecondRecord)
    QStringList errors;             // pointers off the disc or into the first two tracks, unreadable sectors
    QStringList warnings;           // odd but harmless (a record flag not as the record count says)
};
Walk walk(const SectorReader &read, quint16 first, qint64 records);

// An entry's name and user are what a file would have (printable name, user 0-31).
bool entryIsFile(const QByteArray &e);
bool entryIsDeleted(const QByteArray &e);      // index address FFFF
bool entryIsFree(const QByteArray &e);         // all zero (never used) or deleted: a new file may take it
qint64 entryRecords(const QByteArray &e);      // 0 for a deleted entry

// What the directory makes of a disc, for detection: no Volume needed.
struct Scan {
    bool readable = false;
    bool mapOk = false;             // the map has the bits every Torch map has (fixed bits; tracks 0-1 in use)
    bool signature = false;         // sectors 18-19 hold the formatter's bytes
    int files = 0, bad = 0, badPtr = 0, cross = 0, exact = 0;
    QStringList names;              // "USER:NAME.EXT", in directory order
};
Scan scan(const SectorReader &read);

// Torch CP/N's filesystem on a container laid out by a "torchcpn" format: CP/M files (users 0-31, 8.3 names, the CP/M
// attributes) in Torch's directory, index sectors and allocation map. A file's "blocks" are its sectors, index sectors
// included; freeBlocks counts sectors. No time stamps and no label.
class Fs : public Cpm::Store {
public:
    Fs() = default;
    bool attach(dw::device::Container *img, const Cpm::Format &f, QString *err);
    void detach() { m_img = nullptr; m_files.clear(); m_dir.clear(); }
    bool attached() const { return m_img != nullptr; }
    dw::device::Container *container() const { return m_img; }
    const Cpm::Format &format() const override { return m_fmt; }
    bool reload(QString *err = nullptr) override;

    const QVector<Cpm::File> &files() const override { return m_files; }
    bool readFile(const Cpm::File &f, QByteArray *out, QString *err) const override;

    int freeBlocks() const override;                    // sectors
    int freeEntries() const override;                   // never-used entries
    int usedEntries() const override;
    qint64 freeBytes() const override { return qint64(freeBlocks()) * SecLen; }
    bool hasStamps() const override { return false; }
    const Cpm::Label &label() const override { return m_label; }   // never present
    bool labelAllowed() const override { return false; }
    bool setLabel(const QString &label, QString *err) override;    // refused: Torch CP/N discs have no label
    Cpm::Report check() const override;

    bool addFile(int user, const QString &name, const QByteArray &data, quint16 attrs, const QDateTime &when,
                 bool replace, QString *err) override;          // when: ignored (no time stamps)
    bool deleteFile(int user, const QString &name, QString *err) override;
    bool rename(int user, const QString &name, int newUser, const QString &newName, QString *err) override;
    bool setAttrs(int user, const QString &name, quint16 attrs, QString *err) override;
    void setExtraNameChars(const QString &c) override { m_extraNameChars = c; }
    // The disc map: unit "sector" (logical). Sectors 0-15 the directory, 16-17 the map, 18-19 the formatter's (system),
    // each file's index and data sectors its own, sectors the map frees free, those it holds that no file reaches lost.
    // A deleted entry has lost its index address: its old data is shown only where free index sectors that walk as a
    // whole file of its record count (every sector they reach free) fit the deleted entries one for one; entries of the
    // same record count sharing such sectors are shown together ("0:LIB.COM or 0:LIB80.COM (deleted)").
    void usage(dw::fs::UsageSink *sink) const override;
    // Deleted entries after the last live one become never used (all zero); one before a live entry keeps its FFFF and
    // has the rest zeroed, so a search that stopped at a zero entry would still find every file.
    bool eraseDeleted(int *entries, QString *err) override;
    // Undelete: each deleted entry (in directory order), restorable only when exactly one free index sector leads to a
    // whole file of its record count, no other deleted entry has that record count, and no sector it leads to is
    // reached from another record count's candidates (WordStar.dsd's LIB.COM and LIB80.COM, 37 records each, have two:
    // neither is offered). The user number is kept (dir the root, as CP/M's: its user area may have no file left; owner
    // as on the map). key: the entry, its
    // bytes and the index sector's address.
    QVector<dw::fs::Deleted> deletedFiles() const override;
    // The entry's index address given back, its sectors marked in use in the map; name and user as given.
    bool undelete(const QString &key, int user, const QString &name, QString *err) override;

    // An empty disc: a zeroed directory, the map of a disc with no files, and the formatter's two sectors.
    bool initDirectory(QString *err);
    const QVector<QByteArray> &directory() const { return m_dir; }   // the 16-byte entries

private:
    struct Candidate { quint16 addr; QVector<int> sectors; };   // an index sector's address (L2 flag), what it reaches
    struct DeletedSearch {
        QVector<QPair<int, qint64>> dels;                        // deleted entries and their record counts
        QMap<qint64, QVector<Candidate>> byRecords;              // record count -> the candidates
        QMap<int, int> claims;                                   // sector -> how many record counts' candidates reach it
    };
    DeletedSearch findDeleted(const SectorReader &read, const QVector<bool> &free) const;
    void markFree(dw::fs::UsageSink *sink, int n, int deleted) const;
    void markDeleted(dw::fs::UsageSink *sink, const DeletedSearch &ds) const;
    // addFile's steps
    bool makeWay(int user, const QString &name, bool replace, QString *err);
    bool findSectors(const QString &name, int count, QByteArray *map, QVector<int> *got, QString *err) const;
    bool writeIndex(const QVector<int> &index, const QVector<int> &dataSecs, qint64 records, QString *err);
    // Every sector read once into secs (readable says which could be); returns which are free (no file reaches them and
    // the map frees them).
    QVector<bool> freeSectors(QVector<QByteArray> *secs, QVector<bool> *readable) const;
    bool parse(QString *err);
    QVector<bool> inUse(QStringList *errors = nullptr, QStringList *warnings = nullptr) const;
    bool sector(int lsec, QByteArray *out, QString *err) const;
    bool writeSector(int lsec, const QByteArray &d, QString *err);
    SectorReader reader() const;
    bool readBytes(qint64 off, int len, QByteArray *out, QString *err) const;
    bool writeBytes(qint64 off, const QByteArray &data, QString *err);

    dw::device::Container *m_img = nullptr;
    Cpm::Format m_fmt;
    QVector<QByteArray> m_dir;
    QVector<Cpm::File> m_files;
    Cpm::Label m_label;
    // The characters allowed beside A-Z, 0-9 and CP/M's punctuation, as Cpm::Volume has them: national letters, and a-z
    // on a disc that takes lower-case names (then a name keeps its case; otherwise it is upper-cased). Torch's MCP
    // stores a name's bytes as the program gives them and finds a file by its exact bytes (attributes in bit 7 aside),
    // so readme.txt and README.TXT are two files, as on a CP/M disc.
    QString m_extraNameChars;
    bool keepCase() const { return m_extraNameChars.contains('a'); }
};

} // namespace Torch
