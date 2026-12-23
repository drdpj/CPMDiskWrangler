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
// detect_p.h - what detect.cpp (the stages of detection) uses of detect_score.cpp (how one reading is scored).
#pragma once

#include "detect.h"

#include <climits>

namespace Detect {

// KInert: a user entry that holds nothing and has a name no CP/M could have made (see Cpm::Volume::inertEntry);
// one is tolerated (a real Acorn Z80 disc has one), more count as nonsense.
enum Kind { KEmpty, KFile, KOther, KLabel, KStamp, KBad, KInert };

struct EInfo {
    Kind k = KEmpty;
    int user = 0, ex = 0, s2 = 0, rc = 0;
    QByteArray name;            // 11 bytes, attribute bits cleared
    const unsigned char *raw = nullptr;
};

struct DirScore {
    double score = 0;
    int fileEntries = 0, bad = 0, badPtr = 0, cross = 0, exact = 0, mismatch = 0, widePtr = 0, labels = 0, stamps = 0, inert = 0;
    int files = 0, lowest = INT_MAX;
};

// len bytes of the logical disc from off (after the format's reserved tracks).
bool readLogical(const dw::device::Container &img, const Cpm::Format &f, qint64 off, int len, QByteArray *out);
QVector<EInfo> classifyAll(const QByteArray &dir);
DirScore scoreDir(const Cpm::Format &f, const QVector<EInfo> &ent);
QByteArray discStart(const dw::device::Container &img, int n, int *seclen);
bool emptyButUsed(const dw::device::Container &img, const Cpm::Format &f);
// The library's format of f's layout, one with the disc's sector IDs first; null if none.
const Cpm::Format *libraryMatch(const Cpm::Format &f, int firstId, bool haveIds);

} // namespace Detect
