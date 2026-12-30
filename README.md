[![Latest release](https://img.shields.io/github/v/release/drdpj/CPMDiskWrangler?label=release)](https://github.com/drdpj/CPMDiskWrangler/releases/latest)

# CP/M Disk Wrangler

View and edit CP/M disc images. It reads raw sector dumps, ImageDisk, DSK (standard and extended) and TeleDisk
images, **works out each disc's format from its contents**, and lets you add, extract, view, rename and delete files,
change user numbers and attributes, set CP/M 3 labels, convert between image types, and make new discs in over 200
formats. Files drag between discs, to and from your desktop, and to and from
[Acorn Disk Wrangler](https://github.com/drdpj/AcornDiskWrangler) and other tools that speak
[retro-files](https://github.com/drdpj/DiskWranglerCore/blob/main/docs/retro-files-format.md).

## Download
Get the latest build from the [Releases page](https://github.com/drdpj/CPMDiskWrangler/releases/latest).
None of the builds are signed, so your system may warn you the first time you run it.

* **Windows** (10 or later, 64-bit): run the `...-setup.exe` installer (it installs into Program Files; without
  administrator rights, choose to install it just for you), or unzip the `.zip` anywhere and run
  `cpmdiskwrangler.exe`. If Windows warns you, choose **More info**, then **Run anyway**.
* **macOS** (12 or later, Intel or Apple Silicon): open the `.dmg` and drag the app to Applications. The first time,
  right-click it and choose **Open**.
* **Linux** (x86_64):
  * **Ubuntu 22.04+ or Debian 12+:** `sudo apt install ./cpmdiskwrangler-<version>-linux-amd64.deb` (the `./`
    matters). It uses the system's Qt and adds the program to the applications menu. Remove it with
    `sudo apt remove cpmdiskwrangler`.
  * **Any other distribution:** make the `.AppImage` executable (`chmod +x`) and run it. It doesn't add itself to
    the applications menu, so docks show a generic icon unless a tool such as Gear Lever or AppImageLauncher
    integrates it.

Help > About shows the version; Help > Licences shows the licences of the program and everything shipped with it.

## What it opens
| Image type | Read | Write |
|---|---|---|
| Raw sector image (`.img`, `.dsk`, `.h8d`, ...) | yes | yes |
| ImageDisk (`.imd`) | yes | yes - everything it doesn't change is kept exactly |
| DSK, standard and extended (`.dsk`; the format CPCEMU introduced, now used for many machines) | yes | yes - only the changed sectors are rewritten |
| TeleDisk (`.td0`) | yes | no - use Save As to make an ImageDisk, DSK or raw copy, then edit that |

The image type comes from the file's contents, never its name: many emulators use `.dsk` for a plain sector dump,
so a `.dsk` file is read as a DSK image only if it has a DSK header.

If an ImageDisk file from another program isn't recognised, try
[`fix_imd_header.py`](https://github.com/drdpj/DiskWranglerCore/blob/main/tools/fix_imd_header.py), a small Python
script in DiskWranglerCore. It repairs the two faults seen so far: a first line that doesn't start `IMD`, and empty
junk tracks at the end of the file.

To find out whether you already have a disc, try
[`cpmseen.py`](https://github.com/drdpj/DiskWranglerCore/blob/main/tools/cpmseen.py), another Python script there. It
uses `cpmdw` to keep a database of checksums of your disc images and the files on them, then says which of a new batch
you have seen before, and which files are new.

It copes with interleaved and rotated tracks, with discs whose track 0 is single density (FM) and the rest double
density (Osborne, Research Machines 480Z, Vector Graphic) or that have more system tracks of another shape (Epson
QX-10, CompuPro 8-inch, ITT 3290), and with double-sided discs that hold a separate
filesystem on each side (shown as **Side 0** and **Side 1**). A raw image of such a disc keeps track 0 at its own
size, as real Research Machines images are, or padded with zeros to a full track so that every track is the same
length, as some emulators and tools want: choose "track 0 padded" in New disc image or in Save As's file types, or
`cpmdw new` / `convert --container=raw --track0=padded` (`--track0=own` for its own size). Both kinds of file open;
saving one as ImageDisk or DSK gives track 0 back its single density. For a disc of a format it doesn't know,
**Tools > Disc format**'s form has a "Track 0 sectors" row for such a track 0. It also reads and writes **Torch CP/N** discs (the
Torch Z80 second processor for the BBC Micro), whose CP/M files are kept in Torch's own filesystem rather than a
CP/M directory; they have no labels or time stamps, and sizes are kept in whole 128-byte records.

## How it finds the format
A CP/M disc doesn't record its own layout, so the program tries the possibilities - block size, directory size,
reserved tracks, skew, side order - and keeps the reading in which the most files look right. Between equals, a known
format goes first: over 200 are built in, including cpmtools' library, the Amstrad CPC, PCW and +3, Kaypro,
Osborne, Research Machines 480Z, Vector Graphic, Sharp, Acorn's Z80 second processor and Torch CP/N. Of these, 43
(their names start `22disk-`) are from Larry Kraemer's list of 22DISK definitions, tried on real discs of their machines.

Another 199 from that list, and 16 from ALIEN.COM's tables, haven't been tried on a real disc, so they are only
**suggestions**. A disc read with one is a guess, as is one whose layout isn't a known format, and the program says so. If
you have a disc that one of them reads properly, please say.

A **blank disc** can't show which format it is. The program picks one of the right shape and names the others that fit:
choose the right one before you add files.

If the two sides are formatted differently - CP/M on one and a PC's or a BBC Micro's format on the other, or two kinds of
CP/M - each is looked at by itself. A side that is CP/M is opened, and one that isn't is left exactly as it is.

**Tools > Disc format** shows the ranked readings and the evidence for each, lets you choose one yourself (it's
remembered for that file), and copies any of them as a cpmtools `diskdef`. **Tools > Add a diskdefs file** adds
your own definitions.

So that a wrong guess can't damage a disc, a disc can only be changed when its reading is certain: a known format
with no close rival, one you've confirmed, or a disc made by this program. Otherwise it opens **read-only** and the
status bar says why.

### How well does it work?
It was tried on 1,823 different disc images, from over 60 makes of computer. It read 1,212 of them as CP/M:

| | ImageDisk | TeleDisk | Raw and DSK | All |
|---|---|---|---|---|
| A known format, with high confidence | 644 (94%) | 314 (91%) | 151 (84%) | 1,109 (92%) |
| A known format, less sure | 17 | 18 | 10 | 45 |
| A guess or a suggestion, marked as one | 27 | 12 | 19 | 58 |
| **Read as CP/M** | **688** | **344** | **180** | **1,212** |

The other 611 weren't read as CP/M. Many are discs of other systems, such as MS-DOS, FLEX
and UniFLEX, but they haven't all been checked, so some may be CP/M discs it missed.

**Raw images are harder**, as nothing in them says how the disc was laid out. To test that, discs whose layout is
recorded (ImageDisk and TeleDisk), and which open with high confidence, were turned into raw images and opened
again, counting images with the same bytes once:

| Raw image | Every file right | Wrong, and said it wasn't sure | Not read | Wrong, but sure |
|---|---|---|---|---|
| Sides in turn, or one side (487) | 487 | 0 | 0 | 0 |
| All of side 0, then all of side 1 (143) | 143 | 0 | 0 | 0 |

Both kinds work for known formats. A disc of an unknown format is only worked out with the sides in turn, so if you can,
make raw images that way, or better, use ImageDisk.

These figures flatter it: 40 of the formats were worked out from some of these same discs, and 43 more were taken from
Larry Kraemer's list because they read them. A disc of a system it has never met is more likely to be a guess, so check
that its files look right.

**Discs opened with a known format, by system:**

| System | Discs | System | Discs |
|---|---|---|---|
| Research Machines 380Z, 480Z | 319 | Epson | 17 |
| Standard 8-inch CP/M (many makers) | 191 | Intertec SuperBrain, CompuStar | 17 |
| Kaypro | 63 | NEC | 16 |
| Osborne | 43 | Amstrad | 13 |
| Morrow | 42 | Micromint | 13 |
| TeleVideo | 37 | Altos | 12 |
| Sharp | 30 | Ampro | 9 |
| CompuPro | 29 | Bondwell | 9 |
| DEC | 28 | Dimension 68000 | 9 |
| Heath and Zenith | 22 | JET-80 | 9 |
| Regnecentralen, ITT 3290 | 18 | Others, 1 to 8 each | 208 |

The others include Acorn Z80 and Torch second processors, Christian Rovsing, Eagle, Sage, Sanyo, NCR, Philips, Lobo,
Memotech, NewBrain, Nabu, Coleco Adam, ITT 3030 and Cromemco. Many of the discs come from Don Maslin's and Dave Dunfield's
archives, Bitsavers, Datamuseum.dk, and the CP/M Users Group and SIG/M libraries: thank you to everyone who collected and
kept them. How it was measured is in [docs/detection.md](docs/detection.md).

## Using it
* **One disc per window.** File > Open uses a new window if this one already has a disc. Disc images dropped on an
  empty window open; dropped on a window with a disc, they're copied onto it as files. Drop them on the menu bar or
  the button bar instead and they open, each in a new window if this one already has a disc.
* **Files are grouped by user number.** Drop files on a *User N* row to give them that user number. Host folders
  named `user3`, `user 3`, `u3` or `3` go to that user number; other folders are flattened.
* **Add files** by dropping them from your file manager, or by pasting files copied there (`cpmdw put` reads host
  files the same way, so a file or folder behaves alike in the window and on the command line; a file that can't be
  read is reported and the rest are still added). Names become CP/M 8.3
  (upper case unless lower case is allowed - see below; characters CP/M can't use become `-`).
* **Discs that belong to Acorn Disk Wrangler.** If you open a disc the other program owns and it can't be found,
  the message has a **Locate...** button: pick the program once and it is remembered for next time.
* **Extract files** by dragging them out, by copying and pasting them into another program, or with Extract, which asks
  before it overwrites a file. A tool that supports retro-files receives their user number and attributes too.
* **Copy and Paste** (Ctrl+C / Ctrl+V, Cmd+C / Cmd+V on a Mac) work between windows, between the two sides of a
  disc, with Acorn Disk Wrangler and with your file manager. A paste goes to the selected user number; with none
  selected, each file keeps its own.
* **View** (double-click or F3) shows text up to the end-of-file mark (optionally ignoring WordStar's high bit), or
  hex.
* **Rename** (F2). **Properties** (Alt+Enter) sets attributes (R/O, SYS, ARC, F1'-F4') and the user number, for one
  file or many. **Edit > Disc label** for CP/M 3 discs.
* **Tools > Check disc** checks the directory; **Tools > Disc information** shows the geometry and format. Both name
  the files with parts that were never written, and viewing such a file says so too: the disc or its image may be
  incomplete, or the format may be wrong. (A program can also have a blank area of its own.)
* **The system tracks**: the label at the right of the status bar says whether the disc has CP/M on them, something
  else, or nothing. Click it (or **Tools > System...**) to extract the whole tracks, and the CCP, BDOS and BIOS as
  separate files where they can be told apart, or to keep an exact copy in an archive on your computer. The archive
  lists what you have kept by system; you can search it, show only those that fit the open disc, and put one on that
  disc. It must fit the disc's system tracks exactly. Whether the disc then starts depends on the machine the system
  was made for. Nothing is written until you save. No systems come with the program.
* **Disc map** (Tools menu): what every sector of the disc holds - the boot tracks, the directory, each file's
  blocks, free space (blank, or still holding old data), and the blocks a deleted file's directory entries still
  name where nothing has used them since (CP/M only loses a deleted file's user number). On a Torch CP/N disc, also
  its allocation map, and a deleted file's data where its old index sector can still be found. Files selected in the
  window are picked out on the map; click a square to select its file and see that sector's details and bytes beside
  the map (the arrow keys move on). A hard disc is drawn as a strip, each square a run of sectors, with a list of its
  runs under it.
* **Clear unused space** (Tools menu, or the map's button): fills every free block with one byte (E5 unless you say
  otherwise) and erases what deleted files left in the directory, so nothing of them is left on the disc. Files
  are never touched; the change is made when you save.
* **Undelete**: **View > Show deleted files** lists, greyed, the deleted files the directory still holds; choose one
  and **Edit > Undelete** (or the button on the disc map, on a deleted file's sector) brings it back. CP/M forgets a
  deleted file's user number, so you say which user it goes to (0 unless you change it); a Torch CP/N file keeps
  its own. A file is restored only while all of its space is still free: if something has used any of it since, the
  row says which blocks are gone and nothing is changed. Like any other change, it is made when you save (Revert
  takes it back). To look at a deleted file first, choose it by itself and use **Extract**: it is copied out, and the
  disc isn't changed.
* **File > New disc image** makes a disc in any format in the library, as ImageDisk, extended or standard DSK, or
  raw, optionally with CP/M 3 time stamps and a label. Tick *Double-sided* for a Research Machines disc with a
  separate filesystem on each side (single, double or quad density; `cpmdw new --separate-sides`). A single-density
  disc made as ImageDisk is FM, as the real disc is. **File > Save As** converts between image types (TeleDisk to ImageDisk, say).
* **Save** (Ctrl+S). Nothing is written until you save. The directory is checked first, and it won't save if
  another program changed the file meanwhile. A `.bak` copy of the previous file is kept unless you turn that off
  (Tools).

### Lower-case names and national character sets
The **Names:** button at the bottom right of the window shows how names on this disc are treated, and its menu
holds the two options below (also in the Tools menu). Both are remembered for each disc.

* **Allow lower-case file names.** CP/M stores whatever bytes a program gives it, so `readme.txt` and `README.TXT`
  are different files; names are upper case only by convention, because the command prompt upper-cases what you
  type. This is ticked for a disc that already has a lower-case name. Ticked, names you add or rename keep their
  case; unticked, they're made upper case as CP/M's own tools would. When extracting, upper-case names are written
  in lower case unless that would clash with another name; a host that can't tell the two apart (Windows, macOS)
  gets `_2` added, which is taken off again when the files are dropped back.
* **Character set for names and text.** Danish/Norwegian, Swedish/Finnish, German, French, Italian, Spanish and
  Portuguese machines used `[ \ ] { | }` for letters such as Æ Ø Å æ ø å, so a file called `br|kregning` is really
  *brøkregning*. With a set chosen, names and text are shown, extracted and added in those letters; the disc itself
  is unchanged. The program suggests a set when names or text use those characters between letters. `#` and `$` are
  never mapped. Dragged between programs, a name travels as the disc holds it, so files moved between CP/M discs
  keep their names exactly.

### Settings, and carrying the program with you
Settings (the Tools options, the last folders used and the formats you confirmed for each image) live in the usual
place for your system: the registry on Windows (`HKEY_CURRENT_USER\Software\cpmdiskwrangler\cpmdiskwrangler`),
`~/Library/Preferences/com.cpmdiskwrangler.cpmdiskwrangler.plist` on macOS and
`~/.config/cpmdiskwrangler/cpmdiskwrangler.conf` on Linux.

To keep them with the program instead - on a USB stick, say - choose **File > Create local config file**. It writes
`cpmdiskwrangler.ini` beside the program (beside the `.exe`, the `.app` or the `.AppImage`) with a copy of the
current settings, and uses it from then on; an empty file of that name does the same. Delete it to go back to the
system's settings. Help > About says which is in use. Copies installed by the Windows installer or the `.deb` always
use the system's settings, so they don't offer this.

## Drag and drop between disc tools
An ordinary drag between programs carries only a file's name and contents, but a file on a retro disc has more that
matters: an Acorn file's load and execution addresses (without them a program may not run), its access bits and DFS
directory letter, DOS attributes, a CP/M user number, a FLEX file's protection, a UniFLEX file's owner and access.
The Disk Wranglers implement
**[retro-files](https://github.com/drdpj/DiskWranglerCore/blob/main/docs/retro-files-format.md)** (`application/x-retro-files+json`), an open format that carries these
too:

* **Nothing is lost between disc tools.** Drag a file between Acorn Disk Wrangler, CP/M Disk Wrangler and FLEX Disk
  Wrangler, between two copies of one, or to any other tool that adopts the format, and its attributes go with it.
  The receiving program converts what the destination can hold (an Acorn file's lock becomes CP/M's read-only flag,
  for example) instead of guessing from a bare file.
* **Nothing else breaks.** The same drag carries ordinary files, so dropping on your desktop, a file manager or any
  other program works as usual.
* **Any tool can join in.** It is a small, versioned JSON document with attributes grouped by filesystem (`acorn`,
  `fat`, `cpm`, `flex`, `uniflex`, and `uef` for a tape's data as it is): a tool for another kind of disc adds its own
  group and reads the ones it understands. The
  [specification](https://github.com/drdpj/DiskWranglerCore/blob/main/docs/retro-files-format.md) explains the format and why it exists.

## Command line
`cpmdw` is the console version of this program: the same detection, the same checks and the same checked save, with
no window, so it works in scripts. It has the form

    cpmdw [GLOBAL OPTIONS] COMMAND [OPTIONS] ARGS...

Global options can come before or after the command. An image and a path are always separate arguments (`games.img`,
then `0:GAME.COM`), never `games.img:0:GAME.COM`. A bare name or `0:` is user 0, `3:` is user area 3, and `*:` means
that name in every user area.

**Where it's installed**
* **Windows:** `cpmdw.exe` sits beside `cpmdiskwrangler.exe`, in the zip or in the installer's folder. Run it from
  there, or add that folder to your PATH.
* **macOS:** inside the app, at `Contents/MacOS/cpmdw`. To run it from Terminal, make a link:
  `sudo ln -s "/Applications/CP:M Disk Wrangler.app/Contents/MacOS/cpmdw" /usr/local/bin/cpmdw`
  (the Finder shows the app as CP/M Disk Wrangler; the file name has a colon in it).
* **Linux, `.deb`:** `/usr/bin/cpmdw`, installed with the program, with its manual page: `man cpmdw`.
* **Linux, AppImage:** the AppImage runs the console program when it is started under the name `cpmdw`, so make a
  link to it: `ln -s cpmdiskwrangler-<version>-linux-x86_64.AppImage cpmdw`, then run `./cpmdw`.

**Examples.** Run in order in a folder that holds two host files, `HELLO.TXT` and `GAME.COM`:

    cpmdw new games.img --format=kpii                    # a blank Kaypro II disc
    cpmdw put games.img --format=kpii HELLO.TXT GAME.COM 0:  # add both files to user 0
    cpmdw ls games.img                                   # list the disc
    cpmdw get games.img 0:GAME.COM out/                  # extract to out/game.com
    cpmdw check games.img                                # check the disc; exit 4 if it fails
    cpmdw convert games.img games.dsk --container=dsk    # write the same disc as a standard DSK file

`cpmdw map games.img` shows what each sector holds, a line per track (a hard disc, or `--runs`: a line per run of
sectors of one kind and file); `cpmdw wipe games.img` clears unused space (`--fill=00` for another byte,
`--keep-deleted` to leave the directory alone). `cpmdw ls games.img --deleted` lists the deleted files and whether
each can be undeleted; `cpmdw undelete games.img ?:GAME.COM --user=3` restores one (`--as=NAME` for another name).

`cpmdw new --list` lists the formats new discs can be made in, and `--format` (or `-f`) takes the name of one of them. To read a
disc it takes a suggestion's name too.

**Formats.** When cpmdw can't confirm which layout a disc uses, it opens the disc read-only. That is so for an empty
disc, one found by search, and one just made with `new`. Every command that changes such a disc needs `--format=NAME`
too; without it the change fails with exit 6. Once a disc has files on it, detection confirms its format, and the
examples above show the later commands without the option.

`--dry-run` does everything, including every check, and writes nothing. Use it before a `put`, `rm` or `script` on a
disc you care about:

    cpmdw --dry-run rm games.img 0:HELLO.TXT

`--json` replaces the text with one JSON document on stdout (schema 1), and nothing else is written there. It has
`ok`, `exit`, `command`, `image`, `vol`, `changes`, `warnings` and `error`, plus a `result` that depends on the command.
On failure, `error` gives the code and the name of the kind of failure. Scripts should read `exit` for the outcome and
the envelope for detail. The full schema is in
[docs/cli.md](https://github.com/drdpj/DiskWranglerCore/blob/main/docs/cli.md) in DiskWranglerCore.

    cpmdw --json ls games.img

**Exit codes**

| Code | Kind | Meaning |
| --- | --- | --- |
| 0 | ok | |
| 1 | failed | The operation failed (disc full, bad name, unreadable file) |
| 2 | usage | Wrong arguments |
| 3 | not-found | The image, a path on it, or a host file isn't there |
| 4 | check | The disc fails its check, so nothing was written |
| 5 | conflict | A name exists and neither `--replace` nor `--skip` was given |
| 6 | unsupported | The filesystem or container can't do that (a TeleDisk image can't be written; a disc with an unconfirmed format is read-only; a suggestion can't be made new) |
| 7 | foreign | The disc belongs to the other Wrangler (`info` names it; the program never launches it) |
| 8 | ambiguous | Two readings are equally likely: say `--fs=ID` |
| 9 | unrecognised | Nothing recognised the disc (`--fs=ID` tries a reading anyway) |
| 10 | save | The checked save failed; the original is untouched |

`cpmdw COMMAND --help` lists a command's options. The full reference, with every command and option, is the manual
page (`man cpmdw`, from the `.deb`; [man/cpmdw.1](man/cpmdw.1) here) and
[docs/cli.md](https://github.com/drdpj/DiskWranglerCore/blob/main/docs/cli.md).

## Limitations
* TeleDisk images can't be saved as TeleDisk, and TeleDisk 1.x "advanced compression" isn't supported.
* A raw image can't say which kind of track 0 it holds except by its size, so a padded raw image of a single-sided
  80-track Research Machines disc (`rm-qd`) is the size of a padded double-sided 40-track one (`rm-dd`, a disc on each
  side). While the second half of the file is blank it opens read-only (a second side's catalogue there would be
  empty too); `--format=rm-qd` or Tools > Disc format confirms it. Kept at its own size, it has no such twin.
* A track with sectors of two sizes, as on the boot discs of the SWP ATR8000, is read from ImageDisk and TeleDisk files,
  but a raw image can't hold it and new discs like it can't be made (`atr8000-ss` makes a data disc).
* Sharp MZ-80B discs (`22disk-sha1`) are the same: their very first sector is shorter than the rest, so they are read from
  ImageDisk, DSK and TeleDisk files but not from raw ones.
* Copy-protected tracks (duplicate sector numbers) are read but never written.
* DateStamper's `!!!TIME&.DAT` time stamps are kept but not shown; CP/M 3 passwords are kept but not checked.
* A deleted Torch CP/N file can be put back only while its old index sector can still be found and told from others of the
  same size. Torch discs written here haven't yet been checked by a real Torch.

## Building from source
You need Qt 6 (or Qt 5.15) with its widgets module, and a C++17 compiler. Clone with the shared core:

    git clone --recurse-submodules https://github.com/drdpj/CPMDiskWrangler.git
    cd CPMDiskWrangler
    qmake cpmdiskwrangler.pro && make -j$(nproc)  # or: cmake -S . -B build && cmake --build build -j$(nproc)
    ./cpmdiskwrangler [image ...]                 # each image opens in its own window

The console program `cpmdw` builds from `cpmdw.pro` in a folder of its own (CMake builds it with the program).
On Linux, `make install` (or `qmake PREFIX=$HOME/.local ...`, then `make install`, for just you) adds a menu entry
so docks show the program's icon. [building.md](https://github.com/drdpj/DiskWranglerCore/blob/main/docs/building.md)
(in DiskWranglerCore, which is the `core/` submodule) covers Windows (MSYS2), macOS, Qt 5 (`-DUSE_QT5=ON` for
CMake), and how the release builds are made and carry their licences. The releases are 64-bit; for 32-bit Windows
(Windows 7 SP1 and later), see
[building-windows-32bit.md](https://github.com/drdpj/DiskWranglerCore/blob/main/docs/building-windows-32bit.md).

Working on the code? Start with [AGENTS.md](AGENTS.md): the design rules, the source map, the window and the tests.
The formats are described in [docs/disc-formats.md](docs/disc-formats.md) and format detection in
[docs/detection.md](docs/detection.md).

## Licence
Copyright (C) 2026 Daniel Jameson. Licensed under the GNU General Public License v3.0 or later - see
[LICENSE](LICENSE). Includes the disc definitions from cpmtools 2.23 (Michael Haardt and contributors, GPL v3 or
later), and definitions made from Larry Kraemer's 22DISK list and the tables of ALIEN.COM (Volker Dose, Egbert H.
Schroeer and Jens Guenther, GPL v3). The TeleDisk decoder follows LZHUF by Haruyasu Yoshizaki and Haruhiko Okumura. Uses
Qt under the LGPL v3.
Everything third-party, and its terms, is listed in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
