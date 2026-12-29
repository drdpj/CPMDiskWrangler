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
// cpmstore.h - CP/M files, whichever filesystem keeps them: the file, label and report types, and Cpm::Store, the file
// API the adapter (cpmvolume.h) and the main window use. Two filesystems implement it: the CP/M directory
// (Cpm::Volume, cpmfs.h) and Torch CP/N's (Torch::Fs, torchfs.h). Both hold CP/M files: users 0-31, 8.3 names, the same
// attributes; only how the directory and the space are kept differs.
#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVector>

#include "cpmformat.h"

#include <diskwrangler/device/container.h>
#include <diskwrangler/fs/usage.h>

namespace Cpm {

// File attributes: the high bits of the name and extension characters.
enum Attr : quint16 {
    AttrRO = 0x01,      // T1' read-only
    AttrSYS = 0x02,     // T2' system (hidden from DIR)
    AttrARC = 0x04,     // T3' archived
    AttrF1 = 0x10, AttrF2 = 0x20, AttrF3 = 0x40, AttrF4 = 0x80,   // F1'-F4' (interface attributes)
};
QString attrString(quint16 a);         // e.g. "R/O SYS" or "-"

struct File {
    int user = 0;
    QByteArray name11;                 // the 8+3 name bytes with attribute bits cleared
    QString name;                      // "NAME.EXT" ("NAME" with no extension): bytes as Latin-1 characters
    quint16 attrs = 0;
    QVector<int> entries;              // directory entries, by logical extent
    qint64 records = 0;                // 128-byte records
    qint64 size = 0;                   // bytes (records * 128, less the CP/M 3 last-record byte count)
    bool exactSize = false;            // size came from a CP/M 3 byte count
    int blocks = 0;
    QDateTime created, updated, accessed;   // CP/M 3 / P2DOS stamps (invalid if none)
    QString problem;                   // set if the extents don't fit together
};

struct Label {
    bool present = false;
    int index = -1;
    QString name;
    quint8 mode = 0;                   // bit 7 passwords, 6 access stamps, 5 update stamps, 4 create stamps
    QDateTime created, updated;
};

struct Report {
    QStringList errors, warnings;
    bool ok() const { return errors.isEmpty(); }
};

// The CP/M files on one disc (or one side of a disc with a filesystem per side). Every change goes through the
// image's staging. A change that fails may leave part of itself staged: changes are made inside dw::fs::Disc::transact,
// which puts the staging back and calls reload() (the classes keep no snapshot of their own since step 6b).
class Store {
public:
    virtual ~Store() = default;
    virtual const Format &format() const = 0;
    virtual bool reload(QString *err = nullptr) = 0;          // after anything changed the staged image

    virtual const QVector<File> &files() const = 0;
    int indexOf(int user, const QString &name) const;         // into files(), -1 if none (name compared upper-case)
    QVector<int> usersInUse() const;
    virtual bool readFile(const File &f, QByteArray *out, QString *err) const = 0;

    virtual int freeBlocks() const = 0;                       // the filesystem's units: blocks (CP/M) or sectors (Torch)
    virtual int freeEntries() const = 0;
    virtual int usedEntries() const = 0;
    virtual qint64 freeBytes() const = 0;
    virtual bool hasStamps() const = 0;                       // CP/M 3 / P2DOS time stamps
    virtual const Label &label() const = 0;
    virtual bool labelAllowed() const = 0;
    virtual bool setLabel(const QString &label, QString *err) = 0;
    virtual Report check() const = 0;

    // Adds (or with replace, replaces) a file. when: the date for the time stamps (current time if invalid; a
    // filesystem without stamps ignores it).
    virtual bool addFile(int user, const QString &name, const QByteArray &data, quint16 attrs, const QDateTime &when,
                         bool replace, QString *err) = 0;
    virtual bool deleteFile(int user, const QString &name, QString *err) = 0;
    virtual bool rename(int user, const QString &name, int newUser, const QString &newName, QString *err) = 0;
    virtual bool setAttrs(int user, const QString &name, quint16 attrs, QString *err) = 0;
    // extra: name characters beyond the usual ones that are allowed (a national character set's letters, natchars.h)
    virtual void setExtraNameChars(const QString &c) = 0;

    // ----- the disc map (core v1.7.0, usage.h; series map-cpm)
    // What each sector the filesystem covers holds, by physical sector (Format::locate): the reserved area, the
    // directory, each file (its path as CpmVolume has it: {userLevel(user), name}), free space, and the free space a
    // deleted file's old entry still points at. Sectors beyond the filesystem are left unsaid (outside).
    virtual void usage(dw::fs::UsageSink *sink) const = 0;
    // Clearing unused space: erase what deleted files left in the directory, counting the entries changed in *entries.
    // Free space itself is filled by dw::fs::Disc::wipe.
    virtual bool eraseDeleted(int *entries, QString *err) = 0;

    // ----- undelete (core v1.8.0; series undelete)
    // The deleted files the directory still holds, each with whether it can be restored (every sector it needs still
    // free and claimed by nothing else) or why not; dir, name, owner (the map's path for it), size and the key are the
    // filesystem's, text is CpmVolume's to fill. CP/M loses the user number (askUser); Torch keeps it.
    virtual QVector<dw::fs::Deleted> deletedFiles() const = 0;
    // Restores the file key names (refused if its entries changed, or it can't be restored whole) as name in user (CP/M:
    // the user given; Torch: its own, which user names).
    virtual bool undelete(const QString &key, int user, const QString &name, QString *err) = 0;
};

// A user area's level in a file's path ("user 3"): CpmVolume's namespace levels.
inline QString userLevel(int user) { return QString("user %1").arg(user); }

// Raw access to a format's logical bytes (offsets from the start of block 0, after the reserved tracks), through the
// container's staging; an inverted format's bytes are inverted on the way.
bool readLogical(dw::device::Container *img, const Format &f, qint64 off, int len, QByteArray *out, QString *err);
bool writeLogical(dw::device::Container *img, const Format &f, qint64 off, const QByteArray &data, QString *err);

// Where in a file (its bytes, from its start or a sector's) the first part never written is: a whole sector, or the
// first record, still all E5 as formatting left it. -1: none.
int neverWrittenAt(const QByteArray &data, int seclen);

} // namespace Cpm
