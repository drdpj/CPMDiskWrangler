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
// cpmformat.h - a CP/M disc format: the logical geometry (what cpmtools calls a diskdef) and the disc parameter
// block derived from it, plus the library of known formats read from diskdefs files.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>
#include <diskwrangler/device/container.h>
#include <diskwrangler/fs/presets.h>

namespace Cpm {

enum class SideOrder { Alt, OutBack, OutOut, AltRev };   // AltRev: cylinder by cylinder, side 1 first (Sharp)
// The order a raw image keeps the tracks of a two-sided disc in, where the user says (--sides, --to-sides): cylinder by
// cylinder, or all of side 0, then all of side 1. Auto: worked out from the disc, or the usual one for its format.
enum class RawSides { Auto, Interleaved, Sequential };
enum class Os { V22, V3, P2dos, Zsys };

QString sideOrderName(SideOrder s);   // "alt", "outback", "outout", "altrev"
// Some Sharp formats (sds400) hold every byte inverted (libdsk "complement"): undo or apply it, in place.
inline void invertBytes(QByteArray *b) { for (char &c : *b) c = char(~c); }
QString osName(Os o);                 // "2.2", "3", "p2dos", "zsys"

// System tracks with a shape of their own, a line of a definition:
// "systrack CYL[-CYL] 0|1|both SECTRK SECLEN fm|mfm [FIRSTID]".
struct SysTracks {
    int firstCyl = 0, lastCyl = 0;
    int side = -1;                // -1: both
    int sectrk = 0, seclen = 0, firstId = -1;
    bool fm = false;
    bool covers(int cyl, int head) const { return cyl >= firstCyl && cyl <= lastCyl && (side < 0 || side == head); }
    QString shape() const;        // "16 x 256 MFM"
};

struct Format {
    // ----- as written in a diskdefs file
    QString name;                 // e.g. "ibm-3740"
    QString desc;                 // shown in menus; may be empty
    QString origin;               // "built-in", "cpmtools", "22DISK list", a file path, or "detected"
    QString source;               // where the definition comes from / how sure we are (not in cpmtools' file)
    int seclen = 128;             // bytes per sector
    int sectrk = 26;              // sectors per track
    int tracks = 77;              // logical tracks, all sides together
    int heads = 0;                // physical sides; 0 = infer (2 if tracks > 86, else 1)
    SideOrder sides = SideOrder::Alt;
    int blocksize = 1024;
    int maxdir = 64;
    int dirblks = 0;              // 0 = enough blocks for maxdir entries
    // "dsm N": the last block number, as in the DPB, when the system used fewer blocks than its data tracks hold (RM's
    // MP/M II Winchester: DSM 2013 where the tracks hold 2016 blocks; issue #8). 0 = worked out from the tracks.
    // cpmtools has no such key.
    int dsmGiven = 0;
    int boottrk = 0;              // reserved tracks before the directory ...
    int bootsec = -1;             // ... or reserved sectors, when >= 0
    int offsetSectors = 0;        // cpmtools "offset": sectors to skip before logical track 0
    int skew = 0;                 // software skew (0/1 = none) ...
    QVector<int> skewtab;         // ... or an explicit table (logical sector -> physical, 0-based)
    Os os = Os::V22;
    int secbase = -1;             // first sector ID for a new disc (-1: 1, or what the image has)
    int dataId = -1;              // first sector ID on the data tracks (after the reserved ones) of a new disc (-1: secbase);
                                  // "datasect": Microbee DS80 numbers its data tracks from 21, its reserved ones from 1
    bool complement = false;      // the sectors are stored with every bit inverted (some Sharp formats: libdsk "complement"); empty sectors read 1A, not E5
    int imdMode = -1;             // ImageDisk mode for a new disc (-1: from fm/datarate or the geometry)
    // "idhead N": the head number recorded in every sector ID of a new disc, on both sides (-1: the physical head).
    // Research Machines' IDC and FORMAT write head 0 on side 1 too, so every real two-sided RM disc has H = 0 there
    // (issue #11). cpmtools has no such key; it changes no layout.
    int idHead = -1;
    bool fm = false;              // single density (cpmtools "fm yes")
    QString datarate;             // cpmtools "datarate" (SD, DD, HD, ED)
    int logicalExtents = 0;       // cpmtools "logicalextents" (rarely needed)
    // "ptr16 yes": two-byte block pointers (8 per entry) even though the disc has fewer than 257 blocks. The Tatung
    // Einstein's DPB claims DSM 257 on a 40-track disc, so its directory is written that way. Only the pointer width
    // changes: blocks past the real end of the disc still don't exist. cpmtools has no such key (it picks the width
    // from the block count), so it can't read these discs unless the track count is faked.
    bool ptr16Forced = false;
    // "track0 SECTRK SECLEN fm|mfm [FIRSTID]": track 0 has its own shape, e.g. a single-density boot track on a
    // double-density disc. It must lie in the boot area (the filesystem never reads it). 0 = like the others.
    int t0sectrk = 0, t0seclen = 0, t0firstId = -1;
    bool t0fm = false;
    // "systrack" lines, for discs with more tracks of their own shapes than track0 can say (the Epson QX-10's first two
    // cylinders; issue #12). All in the boot area. Never together with track0: one line for cylinder 0 side 0 is one.
    QVector<SysTracks> sysTracks;
    // "separatesides yes": a two-sided disc that holds a separate filesystem on each side (as Research Machines
    // double-sided discs do); tracks etc. describe one side. fixedHead (not in the file) picks the side read.
    bool separateSides = false;
    int fixedHead = 0;
    // "twosided yes": this single-sided definition also exists as a two-sided disc holding a separate filesystem on
    // each side (Research Machines'), which File > New disc image can make (separateSides, each side its own track 0).
    bool twoSidedOk = false;
    // "existing yes": for reading and changing discs, not for making them: the real ones have tracks a definition can't
    // describe (two sizes of sector on one track: the ATR8000's), so a new one would be wrong.
    bool existingOnly = false;
    // "untried yes": from a list, and tried on no real disc of the machine: a suggestion. Detection treats it as a guess
    // (Detect::Candidate::guessed), and no new discs are made of it.
    bool untried = false;
    // "acorndfs yes": side 0's track 0 holds the Acorn DFS catalogue Acorn's CP/M writes ("Acorn CP/M", one
    // locked file $.CPMDISC covering the side) so the BBC's DFS sees the disc as full. In the boot area, so the
    // filesystem never reads it; new discs get it; detection takes it as evidence. cpmtools ignores the key.
    bool acornDfs = false;
    // "torchcpn yes": not a CP/M directory at all but Torch CP/N's filesystem (torchfs.cpp), which holds CP/M files:
    // 16-byte directory entries, each file reached through index sectors, a sector-by-sector allocation map. Needs
    // 2 sides x 80 x 10 x 256, cylinder by cylinder, no skew or boot area. blocksize and maxdir only satisfy derive().
    // cpmtools ignores the key (and can't read such a disc).
    bool torch = false;

    // ----- derived by derive()
    int physHeads = 1;            // heads the format uses
    int cylinders = 0;            // tracks / physHeads (rounded up)
    int dataStart = 0;            // logical sector number (absolute, from the image start) of block 0
    int dsm = 0;                  // blocks - 1
    int drm = 0;                  // directory entries - 1
    int exm = 0;                  // extent mask
    bool ptr16 = false;           // two-byte block pointers
    int ptrsPerEntry = 16;        // 16 or 8
    int dirBlocks = 0;
    int secsPerBlock = 0;
    QVector<int> xlat;            // logical sector -> physical index on the track (skew applied)
    bool derived = false;

    bool derive(QString *err);    // fills the derived fields; false if the parameters are inconsistent
    // Where logical sector lsec (absolute) is on a disc with imageHeads heads: false if out of range.
    bool locate(int lsec, int *cyl, int *head, int *idx) const;
    // The shape of track (cyl, head), if it isn't the usual one (track0, systrack). False: it is.
    bool ownTrack(int cyl, int head, SysTracks *shape = nullptr) const;
    bool hasOwnTracks() const { return t0sectrk > 0 || !sysTracks.isEmpty(); }
    void setSysTracks(const QVector<SysTracks> &lines);     // or track0, where that says the same
    QString ownTracksText() const;                          // "track 0: 26 x 128 FM", "cylinders 0-1: 16 x 256 MFM"
    // A raw image of the format with every track at its own size, the sides in turn.
    dw::device::RawLayout rawLayout() const;
    // ImageDisk and DSK give a track's sector count and each sector ID one byte: a hard disc's layout of 256 or more
    // sectors to a track (or IDs past 255) is only ever a raw image
    bool rawOnly() const;
    // whether a raw image of such a disc usually holds all of side 0, then all of side 1: a disc with a filesystem on each
    // side (Research Machines') does; others have the sides in turn
    bool rawSideAfterSide() const { return physHeads == 2 && separateSides; }
    qint64 capacityBytes() const;   // what files can use (Torch CP/N: every sector outside its first two tracks)
    QString summary() const;      // one line for the status bar / info box
    // How well vouched for a definition is, the best first: this program's, cpmtools' or the user's; the 22DISK list's that read
    // real discs; the list's others. Where two read a disc equally well the better is taken, and isn't doubted for the other.
    int standing() const;
    QString shortSummary() const; // "10x256, 40 trk, skew 2, boot 3, 2K, 64 dir" for lists
    QString toDiskdef() const;    // the definition in diskdefs syntax (so it can be used with cpmtools)
    QString displayName() const { return desc.isEmpty() ? name : name + " - " + desc; }
    // Same logical layout (everything that decides where data lives and what the directory means).
    bool sameLayout(const Format &o) const;
};

// The sector numbers a format uses on a disc: count of them on each track, from a first number that each side has of
// its own (a Kaypro 4's or a Sharp's sides differ). The tracks may hold other sectors too, left by the program that
// formatted the disc or by the one that captured it (docs/disc-formats.md, "Sectors that aren't the format's").
struct Numbering {
    QVector<int> first;                                            // by side; -1: not known, so found by their position
    int count = 0;
    int firstOn(int head) const { return first.value(head, -1); }
    bool known() const { return !first.isEmpty() && first.count(-1) < first.size(); }
    bool knownOnAllSides() const { return !first.isEmpty() && !first.contains(-1); }
    bool has(int head, int id) const { return firstOn(head) >= 0 && id >= firstOn(head) && id < firstOn(head) + count; }
    int heldBy(const dw::device::Track &t) const;                  // how many of its side's numbers a track has
    // Whether a track is numbered this way, if perhaps with sectors lost: it has half the numbers or more.
    bool covers(const dw::device::Track &t) const { return firstOn(t.head) >= 0 && heldBy(t) * 2 >= count; }
};

// The numbers f uses on each side of this disc: from its own first number (1 if it gives none), else from the one most
// of that side's tracks start at, provided that most of them have the numbers whole.
Numbering numberingOn(const dw::device::Container &img, const Format &f);
// The disc's shape as f sees it: sectors with other numbers don't count (img.shape() when the numbers aren't known).
dw::device::Shape shapeFor(const dw::device::Container &img, const Format &f);
// The numbers of the sectors on the disc that f leaves out, in order.
QVector<int> sectorsLeftOut(const dw::device::Container &img, const Format &f);
// The ways to number a disc whose tracks hold more sectors than they should: those of the known formats that most
// tracks have whole and that take in most of a track. None if a known format has all the sectors of a track.
QVector<Numbering> numberingsWithin(const dw::device::Container &img);
// Whether the two sides are formatted differently, on most of their tracks: two discs that have nothing to do with each
// other, as one released for two machines, or one side left as another machine formatted it. (Not a raw file: it can't say.)
bool sidesApart(const dw::device::Container &img);
// Whether the disc's tracks can be f's (one side's, where the sides are apart): as many sectors of that size, or more as numberingsWithin has it.
bool tracksFit(const dw::device::Container &img, const Format &f);
// Whether a disc image, of cyls cylinders, has about as many as the format. It may have more, when those past the format's end
// hold nothing: a 35-cylinder disc imaged in a 40-cylinder drive. (Not twice as many: that is another kind of drive.)
bool cylindersFit(const dw::device::Container &img, int cyls, const Format &f);

// Finds a format's sectors on a disc, by their numbers where they are known: then a sector that isn't the format's is
// passed over, and one that is lost, or there twice, doesn't move the others. Everything that reads, writes or maps a
// sector goes through this.
class SectorFinder {
public:
    SectorFinder(const dw::device::Container &img, const Format &f)
        : m_img(img), m_f(f), m_numbers(numberingOn(img, f)) {}
    // As Format::locate; idx is -1 for a sector the track has lost, which can't be read or written.
    bool locate(int lsec, int *cyl, int *head, int *idx) const;

private:
    const dw::device::Container &m_img;
    const Format &m_f;
    const Numbering m_numbers;
};

// Parses diskdefs text (cpmtools syntax, case-insensitive keys, '#' comments, plus this program's extras:
// heads, secbase, desc, source, imdmode, idhead, ...). Bad definitions are skipped with a message in *warnings.
QVector<Format> parseDiskdefs(const QString &text, const QString &origin, QStringList *warnings);
QStringList withdrawnFormats();   // cpmtools definitions the built-in file withdraws (lower case)

// The library: built-in definitions first, then cpmtools' diskdefs and those of the 22DISK list (bundled), then any files the
// user added.
// A name defined earlier wins.
// Whenever the library is made (or made again with other diskdefs files), its floppy formats (not the hard disc
// partitions, which have an offset) are this program's presets in the core's registry (dw::fs::presets(), source
// "cpm", in library order): File > New disc image and cpmdw new --list read them (libraryPresets()).
const QVector<Format> &library();
QVector<dw::fs::Preset> libraryPresets();     // the library's presets, in its order (the library is made first if need be)
void setExtraDiskdefFiles(const QStringList &paths, QStringList *warnings);
const Format *findFormat(const QString &name);
// Why a definition of that name was left out of the library ("<file>: diskdef <name> skipped: <why>"), or empty.
QString whySkipped(const QString &name);

// The same format as a disc with a separate CP/M disc on each side (Research Machines'): each side its own track 0 and
// directory. File > New disc image's "Double-sided" box uses it. false (and why) if the format doesn't exist as one.
bool separateSidesVariant(const Format &f, Format *out, QString *err);

// The Acorn DFS catalogue Acorn's CP/M puts in the first two sectors of side 0 (format key "acorndfs"; made and
// recognised by DiskWranglerCore's DFS module, dw::dfs::cpmFenceCatalogue and isCpmFence): title
// "Acorn CP/M", one locked file $.CPMDISC from sector 2 to the end of the side, so DFS never writes on the disc.
// The same on three real Acorn Z80 discs (Colossal Cave, installation discs 1 and 2); sectorsPerSide is 800 on an 80-track disc.
QByteArray acornDfsCatalogue(int sectorsPerSide);
// True if these (at least 512) bytes are that catalogue (any side size).
bool isAcornDfsCatalogue(const QByteArray &first512);

} // namespace Cpm
