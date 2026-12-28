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
// cpmfs.h - the CP/M filesystem on a dw::device::Container laid out by a Cpm::Format: directory, files and their extents,
// CP/M 3 / P2DOS time stamps and disc labels; adding, deleting, renaming files and setting attributes.
//
// Every change goes through the image's staging (dw::device::Container::write), so nothing reaches the file until the image
// is committed. A change that fails stops where it is: make every change inside a dw::fs::Disc::transact (the window
// kit and the import session do), which puts the staged writes back and has the volumes reload.
// The file types and the Store interface are in cpmstore.h; Torch CP/N's filesystem is Torch::Fs (torchfs.h).
#pragma once

#include <functional>
#include <memory>

#include <QMap>

#include "cpmstore.h"
#include "torchfs.h"

namespace Cpm {

// The CP/M directory filesystem. A Torch CP/N disc is not one of these: it is a Torch::Fs (torchfs.h). openStore
// (below) gives whichever filesystem a format says the disc holds.
class Volume : public Store {
public:
    Volume() = default;
    // Reads the directory. A disc whose directory fails check() can still be browsed; the caller makes it read-only.
    bool attach(dw::device::Container *img, const Format &f, QString *err);
    void detach() { m_img = nullptr; m_files.clear(); m_dir.clear(); m_label = Label(); }
    bool attached() const { return m_img != nullptr; }
    const Format &format() const override { return m_fmt; }
    bool reload(QString *err = nullptr) override;             // after anything changed the staged image

    const QVector<File> &files() const override { return m_files; }
    bool readFile(const File &f, QByteArray *out, QString *err) const override;

    int freeBlocks() const override;
    int freeEntries() const override;
    qint64 freeBytes() const override { return qint64(freeBlocks()) * m_fmt.blocksize; }
    int usedEntries() const override;
    bool hasStamps() const override { return m_stamps; }        // SFCB (0x21) entries present
    const Label &label() const override { return m_label; }
    void setExtraNameChars(const QString &c) override { m_extraNameChars = c; }   // see validName
    bool labelAllowed() const override;                          // CP/M 3 / ZSDOS, or a label already exists
    QString stampKinds() const;                         // e.g. "create, update"
    // the raw 32-byte entries
    const QVector<QByteArray> &directory() const { return m_dir; }

    Report check() const override;

    // ----- changes (staged; atomic only inside dw::fs::Disc::transact)
    // Adds (or with replace, replaces) a file. when: the date for the time stamps (current time if invalid).
    bool addFile(int user, const QString &name, const QByteArray &data, quint16 attrs, const QDateTime &when,
                 bool replace, QString *err) override;
    bool deleteFile(int user, const QString &name, QString *err) override;
    bool rename(int user, const QString &name, int newUser, const QString &newName, QString *err) override;
    bool setAttrs(int user, const QString &name, quint16 attrs, QString *err) override;
    bool setLabel(const QString &label, QString *err) override;
    // The disc map: unit "block". The reserved tracks are system, blocks 0 to the directory's last the directory,
    // each file's blocks its own in the order of its extents, the rest free. A deleted extent (E5 in byte 0, the rest
    // kept: CP/M's ERA) owns the free blocks it points at, as far as its record count reaches; extents are put
    // together by name (the user number is lost), path {"?", name}.
    void usage(dw::fs::UsageSink *sink) const override;
    // Every entry with E5 in byte 0 that isn't E5 throughout becomes E5 throughout (CP/M reads every entry, so none
    // ends the directory), and its CP/M 3 / P2DOS time stamps are cleared.
    bool eraseDeleted(int *entries, QString *err) override;
    // Undelete: deleted extents (as the map takes them: E5 in byte 0, a printable name) put together by name, in the
    // order of their extents; a name whose extents repeat a number is several deleted files, each on its own when every
    // one is a single first extent, else they can't be told apart. One can be restored when its extents run from the
    // first without a gap and every block they name is in the data area, free, and named by no other deleted file.
    // dir the root (the user number is lost: askUser), owner {"?", NAME} as on the map. key: the entries and their bytes.
    QVector<dw::fs::Deleted> deletedFiles() const override;
    // Byte 0 of each entry becomes the user number, its name name (the attribute bits kept).
    bool undelete(const QString &key, int user, const QString &name, QString *err) override;
    // An empty directory (E5 everywhere); with stamps, CP/M 3 style SFCB entries in every fourth slot and a
    // label (name may be empty) that turns on create and update stamps.
    bool initDirectory(bool stamps, const QString &labelName, QString *err);

    // ----- names
    // Turns any host name into a CP/M 8.3 name (upper case, invalid characters replaced, truncated).
    static QString toCpmName(const QString &hostName, const QString &extra = QString());
    // extra: name characters beyond the usual ones that are allowed (a national character set's letters, natchars.h)
    static bool validName(const QString &name, QString *why, const QString &extra = QString());
    static QByteArray name11(const QString &name);    // "NAME.EXT" -> 11 space-padded bytes
    static QString nameFrom11(const QByteArray &n11); // 11 bytes -> "NAME.EXT" ("NAME" with no extension)

    // ----- raw access (offsets are bytes from the start of block 0)
    bool readBytes(qint64 off, int len, QByteArray *out, QString *err) const;
    bool writeBytes(qint64 off, const QByteArray &data, QString *err);

private:
    bool parse(QString *err);
    void parseLabel();
    File fileOf(const QByteArray &key, const QVector<QPair<int, int>> &extents) const;
    struct NewFile {                               // a file being added: what addFile's steps share
        int user = 0;
        QByteArray n11;
        quint16 attrs = 0;
        qint64 size = 0, records = 0;
        QVector<int> blocks, entries;              // the free ones it takes
    };
    bool makeWay(int user, const QString &name, bool replace, QString *err);
    bool findRoom(const QString &name, NewFile *f, QString *err) const;
    QByteArray newEntry(const NewFile &f, int k) const;
    bool writeEntry(int index, const QByteArray &e, QString *err);
    QVector<int> entryBlocks(const QByteArray &e) const;
    int recordsIn(const QByteArray &e) const;
    int logicalExtent(const QByteArray &e) const;
    using DeletedExtents = QMap<QByteArray, QVector<QPair<int, int>>>;      // name -> (logical extent, entry)
    struct DeletedGroup {                          // a deleted file
        QByteArray n11;                            // its 11-byte name
        QVector<int> entries;
        QString why;                               // its entries can't be told to be one file's: why
    };
    DeletedExtents deletedExtents() const;
    void addDeletedGroups(const QByteArray &n11, const QVector<QPair<int, int>> &extents,
                          QVector<DeletedGroup> *out) const;
    dw::fs::Deleted describeDeleted(const DeletedGroup &g, QVector<int> *blocks) const;
    QVector<bool> allocation() const;               // in use: the directory's blocks, files' blocks, and misfit ones
    // Blocks with a sector on a track of another sector size (a Sharp MZ disc read outback has its 256-byte IPL track
    // where the last logical track would be): never free, never written, system in the map. Found by parse().
    QVector<bool> misfitBlocks() const;
    QVector<bool> m_misfit;
    bool stampSlot(int entry, QByteArray *sfcb, int *slotOffset) const;
    bool writeStamps(int entry, const QDateTime &first, const QDateTime &update, QString *err);
    bool freeSlot(int index) const;
    bool isFileEntry(quint8 st) const;
    bool inertEntry(const QByteArray &e) const;     // a user entry that holds nothing and isn't a file name

    dw::device::Container *m_img = nullptr;
    Format m_fmt;
    QVector<QByteArray> m_dir;
    QVector<File> m_files;
    Label m_label;
    QString m_extraNameChars;          // national letters allowed in names (natchars.h)
    bool m_stamps = false;
};

// The filesystem a format says the disc holds, attached to the container: a Torch::Fs for a Torch CP/N format, else
// the CP/M directory (Volume). Null, with *err set, if its directory can't be read.
std::unique_ptr<Store> openStore(dw::device::Container *img, const Format &f, QString *err);

// How a raw image holds a track 0 of its own shape: at its own size (as Research Machines images are kept), or padded
// with zeros to a full track, so every track is the same length (as some emulators and tools want). Keep: as the raw
// file the disc comes from has it (own size if it isn't a raw file).
enum class Track0Raw { Keep, Own, Padded };

// A new, empty disc in the given container: every sector E5 (the format's sector IDs and ImageDisk modes), then an
// empty directory (with CP/M 3 time stamp entries and a label when stamps is set). track0: a raw image's track 0.
bool makeBlank(dw::device::Container *img, dw::device::Kind kind, const Format &f, bool stamps, const QString &label, QString *err,
               Track0Raw track0 = Track0Raw::Own, RawSides sides = RawSides::Auto);
// Save As / convert to any kind: a disc whose format gives track 0 (or its data tracks) a shape of its own is written
// as its format lays it out - from a raw image to ImageDisk or DSK with track 0 in FM again; to raw with track 0 at its
// own size or padded (track0), and a two-sided disc's sides in the order asked for (Auto: the raw file's it comes from, else
// the usual one) (cpmfs_new.cpp).
bool saveDiscAs(dw::device::Container *img, const Format &f, const QString &path, dw::device::Kind kind, Track0Raw track0,
                RawSides sides, const std::function<bool(dw::device::Container &, QString *)> &verify, QString *err);
// A raw image holding the format's own track 0 padded to a full track.
bool rawTrack0Padded(const dw::device::Container &img, const Format &f);
// The raw layout a file of fileSize bytes is read with when the format is named: track 0 at its own size if the file is
// that size, else every track alike (a padded track 0, or a format without one).
dw::device::RawLayout rawLayoutFor(const Format &f, qint64 fileSize);
int defaultImdMode(const Format &f);

// CP/M 3 dates: days since 31 Dec 1977 (day 1 = 1 Jan 1978), hours and minutes in BCD.
QDateTime decodeStamp(const QByteArray &b, int off);
void encodeStamp(QByteArray *b, int off, const QDateTime &t);

} // namespace Cpm
