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
// cpmsystem.h - what a CP/M disc's system tracks hold (design/plan/system-tracks.md). The format says which tracks they
// are; CP/M 2.2's own layout says whether its three parts are on them. Nothing here knows a machine by name.
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

#include "cpmformat.h"
#include <diskwrangler/device/container.h>

namespace Cpm {

struct System {
    enum State {
        NoTracks,       // the format has no system tracks
        Blank,          // every sector is one byte over and over
        Other,          // something, not recognised
        Cpm             // CP/M: the CCP's commands or the BDOS's start are there
    };
    State state = NoTracks;
    // (cylinder, head), in the order the format counts them: those the format reserves the whole of
    QVector<QPair<int, int>> tracks;
    QByteArray whole;                       // every sector, track by track, in the order of their numbers
    QString version;                        // what it says of itself ("56k CP/M vers 2.2F 1/30B"), or empty
    // The parts, where CP/M 2.2's layout says for sure where they are: the BDOS with the CCP just before it, the BIOS
    // just after it, or both. Else empty. The BIOS is all that follows: nothing says where it ends. address: where the
    // BDOS runs.
    QByteArray ccp, bdos, bios;
    int address = 0;
    int unread = 0;                         // sectors lost or read with an error (a lost one is zeros in whole)
    QString word() const;                   // "CP/M", "other", "none"; empty for NoTracks
};

System readSystem(const dw::device::Container &img, const Format &f);
// What it says of itself, a line at a time, as plain text.
QStringList systemText(const System &s);

// The files it is extracted to, by name: the whole tracks, then the parts there are. disc: the image's file name.
QVector<QPair<QString, QByteArray>> systemFiles(const System &s, const QString &disc);
// Those of them already in the folder.
QStringList systemFilesThere(const System &s, const QString &disc, const QString &dir);
// Writes them there (each whole or not at all), over any already there. Makes the folder.
bool extractSystem(const System &s, const QString &disc, const QString &dir, QString *err);

// ----- the archive: a folder of ImageDisk files, each a disc's system tracks exactly as they were, with where they
// came from in the comment. The window and cpmdw share it.
QString systemArchive();
// The file a system of this name has there or would have (its capitals don't matter), or empty (and why): the name must
// do as a file's.
QString archivedSystemPath(const QString &name, QString *err);
// A checksum of these tracks: where each is, its density, its sectors' numbers, data and read errors. Not the data
// rate, which
// depends on the drive the disc was read in.
QString systemChecksum(const dw::device::Container &img, QVector<QPair<int, int>> tracks);
// The CCP's, BDOS's and BIOS's own (SHA-256 of their bytes), by name, for those there are.
QVector<QPair<QString, QString>> partChecksums(const System &s);

// Its tracks' shapes, a line for each ("0 0 fm 16 x 128: 1 2 3..."): a system can go only where they are the same.
QStringList systemShape(const dw::device::Container &img, const Format &f, const System &s);

struct ArchivedSystem {
    QString name, path, checksum;
    QString format, from, saved, note;      // as its comment says (empty: it doesn't)
    QStringList shape;
    bool complete = true;                   // every sector could be read
    System system;
};
// What is there, by name, worked out from the files themselves: they may be renamed, added or deleted by hand.
QVector<ArchivedSystem> archivedSystems();
// The one of this name, its capitals as given or, if only one is so named, not. Null: none.
const ArchivedSystem *findArchived(const QVector<ArchivedSystem> &archive, const QString &name);
// The name of one there with the very same tracks, or empty. Then alike (if given) gets a line for each that has a part
// in common: "X" in the archive has the same BIOS.
QString sameArchivedSystem(const dw::device::Container &img, const Format &f, const System &s,
                           const QVector<ArchivedSystem> &archive, QStringList *alike = nullptr);
bool archiveSystem(const dw::device::Container &img, const Format &f, const System &s, const QString &name,
                   const QString &note, QString *err);
// Another name and note for one there: nothing else in its file changes.
bool editArchivedSystem(const ArchivedSystem &a, const QString &name, const QString &note, QString *err);

// Why it can't go on a disc whose system tracks have this shape, or empty.
QString whyNotFit(const ArchivedSystem &a, const QStringList &shape);
// Writes it to the disc's system tracks, byte for byte (staged: call it inside Disc::transact). Refused if it doesn't
// fit, or if a disc recognised for sure would then be taken for another format.
bool putSystem(dw::device::Container *img, const Format &f, const ArchivedSystem &a, QString *err);

} // namespace Cpm
