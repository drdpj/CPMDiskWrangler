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
// detect.h - working out a CP/M disc's logical format from its contents.
//
// The physical shape (sector size, sectors per track, sides, sector IDs) comes from the container, or for a raw
// image from the file size. The logical layout (reserved tracks, skew, side order, block size, directory size)
// is then searched for: every plausible combination is ranked by what it makes of the directory (valid entries, block
// pointers in range and not shared, block counts that match record counts, files starting just after the directory).
// The best ones and the known formats are then judged by one question: how many of the files look right? What the disc
// says of itself (sector IDs, track 0, the Amstrad PCW boot-sector spec) and being a known format settle ties.
// See docs/detection.md for the reasoning.
#pragma once

#include <QStringList>
#include <QVector>
#include <optional>

#include "cpmformat.h"
#include <diskwrangler/device/container.h>

namespace Detect {

struct Candidate {
    Cpm::Format fmt;                 // derived; name = library name, or "detected"
    // Where the sides are formatted differently (Cpm::sidesApart): the format of each side that reads as CP/M, fixedHead its
    // side; fmt is the first. Else empty.
    QVector<Cpm::Format> perSide;
    dw::device::RawLayout raw;             // raw images: the physical layout this reading uses
    Cpm::RawSides sides = Cpm::RawSides::Auto;                 // raw images: the order of the sides, where the user gave it
    // how well its directory reads (DirScore): what the search ranks by; -1e9: can't be read
    double directory = 0;
    int wrong = 0;                   // files that don't look right, of `files`
    // how many files look right (an entry that makes no sense counts against it)
    int score() const { return files - wrong - badEntries + side1; }
    int side1 = 0;                   // a separate disc on each side: side 1's score
    // how much the disc itself agrees with it, less what it doesn't (sector numbers, track 0 ...)
    int agrees = 0;
    bool filesFollow = false;        // the first file block comes right after the directory, so it is the right size
    double oddness = 0;              // of its geometry: only settles ties
    int cylindersOver = 0;           // cylinders the disc has past the format's last (Cpm::cylindersFit)
    bool fromLibrary = false;        // the layout equals a library format
    bool remembered = false;         // the user chose this format for this image before
    bool described = false;          // the disc itself says so (the Amstrad boot sector spec)
    // Worked out from the contents, or a definition that nobody has tried (Format::untried).
    bool guessed() const { return (!fromLibrary || fmt.untried) && !remembered && !described; }
    int files = 0, fileEntries = 0, badEntries = 0, badPointers = 0, crossLinks = 0;
    int widePointers = 0;            // entries whose block pointers read as two bytes wide (see scoreDir)
    // For each file looked at, three bytes for each of its sectors after the first: the last byte before it and its first
    // two (see JoinModel). records: the same for the 128-byte records that start inside a sector. tracks: for the
    // sectors that start on another track than the one before (all the files' together: each has few).
    QVector<QByteArray> seams, records, tracks;
    std::optional<double> readsOn;   // JoinModel::readsOn of them, the worst of the three; in detect()'s results
    bool scrambled() const { return readsOn && *readsOn <= 0.5; }        // nearer to any order than to the right one
    QStringList evidence;            // for the format dialog
    int baseLines = 0;               // the evidence lines evaluate() wrote (the first ones)
    QString key() const;             // identifies the layout (for removing duplicates)
};

// What the user should do next about a detection result, as a kind: each front end turns it into its own words (the
// GUI names the menu, the CLI the --format option), so `why` is the finding only and names no menu.
enum class Next {
    ChooseFormat,       // nothing was read: choose a format by hand
    ConfirmFormat,      // a reading was found but changes are off until the format is confirmed
    TwoBytePointers,    // the directory's block pointers look two bytes wide: say so in the format
    SeeCheck            // the best reading has inconsistencies: look at the check
};

struct Result {
    QVector<Candidate> ranked;       // best first, one per distinct layout
    QString physical;                // the physical shape, in words
    QString confidence;              // "high", "medium", "low", "none"
    bool safeToWrite = false;        // the best reading is unambiguous enough to allow changes
    QString why;                     // why it is or isn't safe (the finding only, no menu names)
    QVector<Next> next;              // what to do about it, in the order the sentences come
};

// Scores one format against an image (raw images must already have their layout set). Used by detect() and by
// the format dialog when the user picks or edits a format by hand.
Candidate evaluate(const dw::device::Container &img, const Cpm::Format &f, bool deep);
// The same for a format the user names or types. A raw image says nothing of how its tracks are kept - cylinder by
// cylinder or side after side, track 0 at its own size or padded - so each way the file could hold f's is tried, and the
// image is left with the one that reads best. False (and why) if none can be read.
bool evaluateChosen(dw::device::Container &img, const Cpm::Format &f, Candidate *out, QString *err,
                    Cpm::RawSides sides = Cpm::RawSides::Auto);
// A reading whose "directory" is mostly nonsense: no reading at all.
bool readsAsNonsense(const Candidate &c);
// What the disc says for or against a reading that has the layout of a library format (its definition in lib): track
// 0's
// shape, the Acorn DFS catalogue, whether the sector IDs start where the definition says (Candidate::agrees). The
// format
// dialog uses it too, so a format typed by hand that equals a library one ranks as the detected one does.
void scoreKnownFormat(Candidate *c, const Cpm::Format &lib, const dw::device::Container &img);

// The same reading scored again on the disc as it is now (files added or deleted since detection, a new disc
// that has been filled): what evaluate() found is replaced, what detection added is kept. A raw image
// must already have the candidate's layout set.
Candidate reevaluate(const dw::device::Container &img, const Candidate &c);

// Another filesystem the disc plainly carries (ADFS, DFS, FAT: Acorn Disk Wrangler's discs), in words ("an Acorn DFS
// disc (a DFS catalogue fills its first two sectors)"), or empty. detect() takes it into account already.
QString otherFilesystem(const dw::device::Container &img);

// rememberedDiskdef: a format the user confirmed for this file earlier (diskdefs text), or empty.
// For a raw image, the image's layout is set to the winner's before returning. sides: the order a raw file of a two-sided disc
// keeps its tracks in, where the user says; then no other is tried.
Result detect(dw::device::Container &img, const QString &rememberedDiskdef = QString(), int keep = 25,
              Cpm::RawSides sides = Cpm::RawSides::Auto);

} // namespace Detect
