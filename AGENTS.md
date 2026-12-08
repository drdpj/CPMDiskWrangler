# AGENTS.md - working on CP/M Disk Wrangler

Read this before changing code: what the program is, where things are, the rules that must not be broken, how
the window works and how to build and test. Three companion documents hold the detail you only need for some work:

* **[docs/disc-formats.md](docs/disc-formats.md)** - the facts about each format and container, how sure we are of
  each, and the real discs they were checked on. Read it before touching the containers (`core/diskwrangler/device/`), `cpmformat`, `cpmfs`,
  `torchfs` or the diskdefs.
* **[docs/detection.md](docs/detection.md)** - how `detect.cpp` works out a disc's format, and why. Read it before
  changing a score, a bonus or a tie-break.
* **[docs/testing.md](docs/testing.md)** - every test, the independent checks and the real images used.

## What this is
A Qt 6 / Qt 5.15 (C++17) desktop tool for CP/M disc images: raw, ImageDisk, CPCEMU DSK / extended DSK, TeleDisk
(read). It also reads and writes Torch CP/N discs, whose files are CP/M files kept in Torch's own filesystem
(`torchfs.cpp`). It works out each disc's logical format, then lists, adds, extracts, renames and deletes files,
sets attributes, user numbers and CP/M 3 labels, and makes new discs. One disc per window; drag and drop between
windows, the desktop and other programs via the `retro-files` format shared with Acorn Disk Wrangler
(github.com/drdpj/AcornDiskWrangler), its sibling, which follows the same rules and style.

* **Licence and headers.** GPLv3-or-later. Every source file starts with the header naming
  `Copyright (C) 2026 Daniel Jameson` (`#` comments for scripts and build files); put it on any new file. The notice
  also appears in Help > About, `QMAKE_TARGET_COPYRIGHT` and the `.rc`.
* **Other people's work.** Anything taken from or closely modelled on someone else's work goes in
  `THIRD-PARTY-NOTICES.md` with its terms (and in About if it ships in the program); material only consulted for facts
  goes in its "Consulted" table.
* **Never commit third-party disc images**: the tests read them from outside the repo.
* **`core/` is the git submodule DiskWranglerCore**, shared with Acorn and FLEX Disk Wrangler (clone with `--recurse-submodules`, or
  `git submodule update --init`). Never edit files under `core/` from here: change DiskWranglerCore, tag it, and move the
  submodule to the tag. The retro-files specification is `core/docs/retro-files-format.md`.

## Source map (program in `src/`, tests in `tests/`)
| File | Role |
|---|---|
| `core/diskwrangler/device/container.*` | `dw::device::Container`: the physical disc (tracks of sectors keyed by sector ID), the containers (raw, IMD, DSK, EDSK, TD0; `container_formats.cpp`), staged writes, serialising, the checked save (`commit`, `saveAs`, with `safesave.*`). A raw file is read from the file as needed. In DiskWranglerCore (this was `src/diskimage.*`) |
| `natchars.h/.cpp` | `Nat`: ISO 646 national character sets (map `@ [ \ ] ^ ` { | } ~`, never `#` `$`), host<->disc name/text conversion, evidence scan and language guess, the chooser dialog. Per disc, remembered in settings (`charset/<sha1 of path>`); Volume accepts `[ \ ] |` in names only while a national set is chosen (`setExtraNameChars`). Not done: SE-C/DEC variants, UK (`#`->£) |
| `core/diskwrangler/device/lzhuf.cpp` | TeleDisk 2.x "advanced compression" decoder (Okumura's LZHUF; tables generated, not copied). In DiskWranglerCore |
| `cpmformat.h/.cpp` | `Cpm::Format`: a diskdef plus the derived DPB (DSM, EXM, pointer width, skew table, `locate()`); the diskdefs parser; the library. Acorn Z80's DFS catalogue comes from DiskWranglerCore's DFS module |
| `cpmstore.h` | `Cpm::Store`, the file API the adapter and the window use whichever filesystem keeps the CP/M files, and its types (`File`, `Label`, `Report`, `Attr`). Two filesystems implement it: `Cpm::Volume` and `Torch::Fs` |
| `cpmfs.h/.cpp` | `Cpm::Volume`, the CP/M directory filesystem: directory, files, extents, CP/M 3 / P2DOS stamps and labels, add/delete/rename/attrs, `check()`, `makeBlank()`. `Cpm::openStore(img, fmt, err)` attaches the right filesystem for a format (a `Torch::Fs` for a Torch CP/N format). `Cpm::Volume::attach` refuses a Torch format: a Torch disc is only ever a `Torch::Fs` |
| `detect.h/.cpp` | working out the format: candidates, scoring, ranking, confidence, `safeToWrite` |
| `cpmvolume.h/.cpp` | DiskWranglerCore's filesystem interface: `Cpm::verdict` (detection by tiers: open, ask, or hand to Acorn Disk Wrangler; the window's `detectImage`), `CpmVolume` (a `Cpm::Store` as a `dw::fs::Volume`, user areas as namespace levels), `TorchVolume` (the same rules over a `Torch::Fs`: `fsId()` "torch", no label, 256 entries) and `OpenedDisc` (the disc as a `dw::fs::Disc`; the window's document and `cpmdw`'s opened image alike, so both save through the same checks). To ask whether a disc is Torch CP/N, ask the volume (`fsId() == "torch"`) |
| `resources/builtin-diskdefs` (in `src/`) | this program's definitions (Acorn Z80, Amstrad, Kaypro, Research Machines), cpmtools' single-density ones given their FM `imdmode` (layouts unchanged; `docs/disc-formats.md`, "Density of a new disc") and descriptions for cpmtools' others |
| `resources/cpmtools-diskdefs` (in `src/`) | cpmtools 2.23's diskdefs file, unchanged (Michael Haardt and contributors, GPL v3+; see THIRD-PARTY-NOTICES.md) |
| `mainwindow.*`, `mainwindow_p.h` | the window, on DiskWranglerCore's window kit (`MainWindow` derives from `dw::ui::DiscWindow`, read its header comment first; its document is a `Cpm::OpenedDisc`). The kit does the rows, selection, title, opening (its open pipeline: `detectImage`, `openDocument`, `handOverMessage` with Locate...), Save / Save As / Revert, Delete, Extract, every import (its import session), Properties, the disc label and Check (as hooks: `propertiesEditor`, `volumeEditor`, `checkText`); the window fills the hooks with its own dialogs and texts. `DropTree` (the kit's `VolumePane` plus drag and drop), Copy / Paste, menus, the Tools items. The tests reach the window through the kit (`document()`, `pane()`, `writable(mount)`, `openFile`); the window has no forwards for them. `mainwindow_p.h` has the shared tree helpers and `StatusLabel` |
| `hostpolicy.h/.cpp` | QtCore only, shared with `cpmdw`: `RetroFiles::CpmPolicy` (how items become host files: a folder per user, the ^Z trim), `cpmHostRead()` (how the core's one host reader, `dw::xfer::readHost`, reads host files for this program: 16 MB limit, the `.inf` rule), the clash suffixes and user folders for files coming in |
| `natsets.h/.cpp` | the national character sets, QtCore part (the table and the conversions; `natchars.*` has the dialog and the guessing) |
| `formatdialog.*` | Tools > Disc format (ranked readings, evidence, preview, try a format by hand) |
| `newdisc.*` | File > New disc image |
| `dragout.*` | the retro-files drag format's CP/M side (the format itself is the core's `dw::xfer` and `dw::DragOutMime`): `RetroFiles::dragSpec` (how this program's drags are written out) and the drag folders |
| `viewer.*`, `viewtext.*` | the text/hex viewer (CP/M `^Z`, WordStar bit 7) |
| `core/diskwrangler/ui/licences.*` | Help > Licences: the texts compiled in from `src/licences.qrc` (this program's own, kept here) and `licences-bundled.qrc` in a release build. In DiskWranglerCore |
| `core/diskwrangler/app/appsettings.h` | where settings live: the system's place, or `<program>.ini` beside the program (portable; for an AppImage, beside the `.AppImage` file - `$APPIMAGE` - not in its temporary mount; a program installed on Linux, or by the Windows installer - `installedHere()`: Inno Setup's `unins000.dat` beside it -, has no portable mode, so File > Create local config file isn't shown). Use `AppSettings` instead of `QSettings` in program code (tests may use `QSettings` to clear the system store). Header only; in DiskWranglerCore |
| `core/diskwrangler/ui/buttonbar.h` | the main window's button bar: real QPushButtons kept in step with their QActions (a QToolBar's own buttons draw as flat text on macOS). Header only; in DiskWranglerCore |
| `core/diskwrangler/app/fileopen.h` | macOS opens files from the Finder (double-click, Open With, the Dock icon) by sending the running program a `QFileOpenEvent`, never a command-line argument: `FileOpen::FileOpenFilter<MainWindow>` (installed on the application in `main.cpp`) opens the image like File > Open - in an empty window, the active one first, else a new window; one already open just comes forward. Windows and Linux never send it. `guitest2` / CP/M Disk Wrangler's `guitest` send it. Header only; in DiskWranglerCore |
| `torchfs.h/.cpp` | Torch CP/N's filesystem (format key `torchcpn`): `Torch::Fs`, a `Cpm::Store` of its own (names kept and found as Torch's MCP keeps them), and `Torch::walk`/`scan` (shared with detection). Mounted as a `TorchVolume` |
| `cli/` | `cpmdw`, the console program: `CpmCli::Backend` (how an image is opened, made and converted, and how host files become items); the commands are DiskWranglerCore's `diskwrangler/cli` |
| `man/cpmdw.1` (top level) | `cpmdw`'s manual page (man(7) macros), installed by the `.deb`. `core/ci/check-manpage.sh` (in `tests/run_all.sh` and the Linux workflow) fails until every command has its `.SS` and every option `cpmdw` takes, and only those, is in it: give a new option or command its place here |
| `icon.*`, `icons/` (top level) | the 8-inch floppy icon (QPainter); PNGs from `tests/mkicon`, the `.ico` made from them with Pillow, and a hand-written SVG that renders pixel-identical (check with cairosvg if you change either) |

**Container by content, not by name.** `Container::open` recognises ImageDisk, DSK / extended DSK and TeleDisk by their
headers and treats anything else as raw, whatever the suffix (`.dsk` is used for raw dumps by many emulators). Save As
starts on the filter for the kind the image already is, and the kind saved is the filter chosen, never the typed name.

## The rules that must not be broken
1. **Nothing is written to the file except by `Container::commit()` / `saveAs()`.** Filesystem code writes through
   `Container::write`, which stages; every read overlays the staging.
2. **Sectors are addressed by sector ID order, never file order.** `Track::byId` maps a logical index to the
   recorded order. ImageDisk/TeleDisk tracks are often rotated (Osborne single density: IDs 2,3,...,10,1);
   reading in file order gives a plausible but wrong directory. (Others have made this mistake: see the
   o1next repository's notes.)
3. **Validate before writing.** `Cpm::OpenedDisc::save` (the window's and `cpmdw`'s save) runs `check()` on every side and refuses on any error, and refuses
   if the file changed on disk since it was opened. Commit writes a complete new file beside the original, reads it
   back (every staged sector, then `OpenedDisc::checkWritten`: each side's directory attached again, checked and its files counted),
   then makes the optional `.bak` (a hard link where possible) and atomically replaces the original, then reloads
   it (DiskWranglerCore's `Container::SaveOptions`). Any failure before the replace leaves the original untouched.
4. **A save with nothing changed changes nothing**, and unchanged parts stay byte-identical: IMD tracks without
   staged sectors are re-emitted from their original bytes (header and comment too); DSK/EDSK and raw files are
   patched in place. `fstest roundtrip` checks this on every image it is given.
5. **Every mutation is atomic**: the window changes a disc through `Disc::transact` (the window kit does
   this for Delete, Rename, Properties, the label and every import, one transaction per file, folders included). The
   transaction is the only rollback: `Cpm::Volume` and `Torch::Fs` keep no snapshot of their own (step 6b), so a
   change that fails half way leaves what it staged until the transaction puts the staging back and every volume
   reloads (`reload()` reads the directory again; it must give exactly what the changes left in memory). `cpmdw` needs
   none: its first error abandons the run, so nothing is saved. Never call a `Store` change outside a transaction in
   the program. A failed add (disc full, directory full) leaves no trace (`fstest atomic`), nor does a replace that
   doesn't fit, through the transaction (`voltest`, step 6b).
6. **Changes need a safe reading** (`MainWindow::readOnlyReason`, from `OpenedDisc::readOnlyWhy`): a known format with no competing reading,
   a format the user confirmed (remembered per file in QSettings), or a disc made here. A reading found only by
   searching is shown but read-only until confirmed. A directory that fails `check()` is read-only. TeleDisk
   files are read-only (Save As). Don't weaken this: a wrong directory size or block size means new files are
   written over data, or written where the real machine won't see them.
7. **The physical shape of a new disc must match the real thing.** A built-in definition that replaces a
   cpmtools one must describe exactly the same layout, including `dirblks` (`fstest library` checks this). A cpmtools
   definition whose layout no real disc has is left out with a `withdraw NAME "why"` line in the built-in file (e.g.
   `microbee40`, a "40 track" disc of 80 cylinders on one side); `fstest library` checks it is gone.

## The window (kept in step with Acorn Disk Wrangler)
- **Menus, button bar and context menu have the same order in all three programs** (owner's rule; one program's extra
  items may sit in between). File: New window (Ctrl+Shift+N), New disc image (Ctrl+N), Open | Save, Save as,
  Revert | Create local config file | Close, Quit. Edit: View (F3), Extract to folder (Ctrl+E) | Add files
  (Ctrl+Shift+F) | Copy, Paste (`QKeySequence::Copy/Paste`: the platform's keys) | Rename (F2), Properties
  (Alt+Return), Delete (`deleteKeys()`: Delete, plus Cmd+Backspace on macOS) | Disc label. Tools: Check disc
  (Ctrl+K) first, then this program's tools, then the options with *Keep a .bak copy* last. Buttons: View, Extract,
  Add files, Rename, Properties, Delete | Format. Acorn Disk Wrangler adds Add folder and New directory after Add
  files, and disc-level items at the end of Edit. `guitest` here, `guitest2` there and FLEX Disk Wrangler's `guitest` assert the
  order: change the three programs together. Window title `<file> * - CP/M Disk Wrangler`; the status bar's label says what the disc
  is, then `  -  `-separated extras such as `read-only: <reason>`.
- **Copy and Paste** (the same design in Acorn Disk Wrangler): Copy exports the selection at once
  (`exportForCopy`, the kit's `exportItems` with a Torch file sent as `cpm`; View, drags and drops on another window
  use it too) and keeps it as `dw::TransferItem`s, so a paste gets what was
  selected then even if the disc has changed or the window has closed. The clipboard gets a `dw::DragOutMime`
  (`RetroFiles::dragSpec` says how) whose exporter returns that copy (files are written to a
  drag folder only when another program asks: text/uri-list, the retro-files JSON and, `setForClipboard`, GNOME's
  `x-special/gnome-copied-files`), plus `DW_MIME_CLIP` = `pid:n` (the clipboard's part is the window kit's since step
  6c: `publishCopy`, `pasteClipboard`). Paste (the kit's `pasteClipboard`, given this program's three imports): our own token ->
  `importInto` from the kept copy (nothing written); else retro-files JSON -> `importRetroFiles` (another copy of
  this program, Acorn Disk Wrangler); else local files from a file manager (URLs or GNOME's list) ->
  `importPaths`. Target: the selection's user number and side, as Add files (none selected: each file keeps its
  user). A clipboard we still own is cleared at exit (its files go with the drag folders). Checked across real
  processes on X11 (Xvfb + xclip); not tested with Windows Explorer or macOS Finder.
- **Dragging out** (the same design in Acorn Disk Wrangler, whose AGENTS.md has the rules in full): `makeMime` gives a
  `dw::DragOutMime` (the private formats for this program's windows, plus `text/uri-list` and the retro-files JSON,
  the files written only when another program asks); `DropTree::startDrag` sets the picture and runs the drag with
  the kit's `execDragOut` (core v1.1.0, series 6c-2), which reports `dragOutFinished` ("Copied N files out of the
  disc.") once the files were asked for and written and the drop taken, or `dragOutNothing` ("No files were copied
  out of the disc: ...") when it was let go outside the program and nothing was copied; a drop on a window of this
  program reports neither. On X11 the target asks after `exec()` returns, so the outcome waits for it; never delete
  the `QDrag`. On Linux under X11 and XWayland the kit answers the drag's selection requests itself
  (`core/diskwrangler/ui/xdndsource.h`: Qt's own answers left GTK 4 and GNOME's XWayland bridge waiting).
  `tests/xdragtest` checks real drags on Xvfb.

- **The disc map** (series map-cpm; core v1.7.0, `core/diskwrangler/fs/usage.h`, `ui/discmap.h`): Tools > *Disc
  map...* and *Clear unused space...* are the kit's `Act::DiscMap` / `Act::ClearUnused`, right after Check disc (as in
  Acorn and FLEX Disk Wrangler; `guitest` checks). Each `Cpm::Store` reports its own sectors (`Store::usage`, by
  physical sector through `Format::locate`) and erases its deleted entries (`Store::eraseDeleted`); `CpmVolume`
  passes both on. `Cpm::Volume`: the reserved tracks (whole physical tracks, so a track 0 of its own shape too),
  the directory's blocks, each file's blocks in extent order (paths `{"user N", NAME}`), free blocks, and the free
  blocks a deleted extent (E5 in byte 0, the rest kept) still names as far as its record count reaches, put together
  by name as `{"?", NAME}` (the user number is lost); unit "block"; clearing makes every such entry E5 throughout and
  clears its stamps. `Torch::Fs`: directory, map, the formatter's sectors, files, free and lost sectors; a deleted
  file's data only where free old index sectors of its record count match the deleted entries one for one (WordStar's
  six: LIB.COM and LIB80.COM, both 37 records, shown together); unit "sector"; clearing zeroes deleted entries after
  the last live one and leaves FFFF alone on the others. The free space itself is filled by the core's `Disc::wipe`,
  never here. A raw file has tracks of its own (the format's layout), so it is drawn in them; over 20,000 sectors (a
  hard disc: `z80pack-hd`, `z80pack-hdb`'s 4 million) the window draws a strip with its runs listed, and `map` prints
  runs. An inverted (`complement`, sds400) format's fill is stored inverted (`CpmVolume::storedFill`: E5 as 1A), so
  CP/M reads E5. A raw file holds no sector IDs: `OpenedDisc::attach` numbers its sectors from the format's `secbase`
  where it has one (Torch CP/N, Acorn Z80, Kaypro from 0), which the map shows and Save As writes.
- **Undelete** (series undelete; core v1.8.0, `fs::Deleted`, `Volume::deleted` / `undelete`): View > *Show deleted
  files* (the kit's `Act::ShowDeleted`, a View menu of its own between Edit and Tools, as in Acorn and FLEX Disk
  Wrangler) and Edit > *Undelete...* (`Act::Undelete`, after Delete, and in the context menu); the map's Undelete
  button on a deleted owner's sector. Each `Cpm::Store` lists its deleted files (`Store::deletedFiles`) and restores
  one by its key (`Store::undelete`); `CpmVolume` names them as `cpmdw` does (`?:NAME`, Torch `20:NAME`, a second of
  one name `... (2)`), converts the typed name through `parsePath`, checks the user range and asks for the user only
  where it was lost. Every deleted file is listed under the disc's root (a Torch user area may have no file left);
  `MainWindow::decorateDeletedRow` gives the row `RowDeleted` and its name with the user, and drags skip it.
  `Cpm::Volume`: deleted extents grouped by name as the map groups them; a name whose extents repeat a number is
  several files only when each is a lone first extent, else "can't be told"; restorable when the extents run from
  the first without a gap and every block they name is in the data area, free, and named by no other deleted file
  (the reason names the blocks: "block 3 is now part of 1:TAKER.BIN"); restoring writes the user into byte 0 and the
  new name over bits 0-6 of the name bytes (the attribute bits, the byte count, everything else kept). `Torch::Fs`:
  the map's candidate search (`findDeleted`, shared with `usage`), restorable only when its record count has exactly
  one candidate and one deleted entry (WordStar's LIB.COM and LIB80.COM have two each: neither); restoring gives the
  entry its index address back and marks its sectors in the map. Tests: `voltest`, `guitest`, golden case 47,
  `undelete_real.sh` (cpmtools' `cpmrm`, five formats; WordStar.dsd), `cpm_map_check.py deleted` / `undelete`,
  `torch_check.py --undeleted`.

## Names and character sets
* Imports (step 5e): every one - Add files, drops, Paste, retro-files, drops from another window - ends in `importInto` (a user area or -1, a side), which runs the kit's `importItems` (an `ImportSession` on the core's `Importer`: the conflict question, errors collected and the rest imported, one `Disc::transact` per file). CP/M's rules are the session's hooks in `MainWindow::importHooks`: the clash suffixes taken off (`RetroFiles::withoutClashSuffixes`, shared with `cpmdw`), the character-set question, `userN` folders as user areas (`RetroFiles::userFromFolderName`), `placeIncoming` (the drop target's user wins over the item's; names as below; each name made valid is listed in the summary), the attributes the item brings (none from the host, so a replaced file's SYS / ARC aren't kept, unlike `cpmdw`), a file existing only under exactly its name (`exactNames`: the directory's bytes, as `Store::indexOf` compares them), and a name made twice in one import asked about as a file that exists (`renameRepeats` off). The question (`askReplace`) and the summary (`importSummary`) keep their texts. Host files are read by the core's one host reader with this program's rules (`RetroFiles::cpmHostRead()`, shared with `cpmdw`: folders first, then files, names ignoring case; links met inside a folder skipped; any depth; over 16 MB refused before reading; an `.inf` sidecar beside its file left out). The window reports what it can't read and adds the rest; `cpmdw` stops at the first problem.
* National character sets and retro-files: an item's `name` is always the raw disc name (the spec says bytes unchanged); its `hostName` is the national-set name used only for the file written to the host. `placeIncoming` keeps a `cpm` source name exactly (allowing `[ \ ] |` for it), converts only host file names (`srcFs` empty) through the disc's set, and treats other filesystems' names as bytes.
* The status bar (right of the line): one button, `Names: <character set>, upper case|any case` (+ "(national letters?)" when `Nat::scan` suspects one), whose menu holds the lower-case option and the Character set dialog (the same QActions as in Tools; `showLower` / `refreshNamesButton` keep it current). The status line itself is a `StatusLabel` (mainwindow_p.h) given several versions of its text, longest first (`setVariants`): it shows the longest that fits, ends the last with "...", and keeps the longest in its tooltip - never put a long message in a plain QLabel there. Settings keys per disc: `charset/<sha1>`, `lowercase/<sha1>`.
* Adding host files with letters ASCII can't hold (`askNatForNames`, once per import: the session's `beforeRun`): a question, then the Character set dialog constructed with the incoming names - it says which letters, which sets have a place for them (`Nat::candidatesFor`, in list order; ä ö are both se-fi and de), preselects the first and previews each name as it would be written. `autoAnswer` skips the question (tests).
* Lower-case names: `Volume` upper-cases names unless its extra name characters include `a`-`z` (`Nat::lowerLetters()`); MainWindow sets that from `m_lowerOk` (Tools > Allow lower-case file names + status bar tick box; auto from `Nat::usesLowerCase` = any lower-case name; a new disc starts off, else the per-disc `lowercase/<sha1>` setting). Drag-out keeps a name with lower-case letters as is, else lower-cases it. A name from a `cpm` source is never case-changed.
* Host names on extraction (`writeHost`): names with lower-case letters keep them; upper-case names are lower-cased unless that clashes, then they keep their case; only a case-insensitive host (found by probing the folder) adds `_2`. An import strips such a `_N` again when what is left matches another dropped name (case-insensitively), so a real `foo_1.txt` stays.
* National character sets are display/transfer only: the directory always holds the raw 7-bit bytes. Tests: `tests/chartest` (needs COMAL discs in `real/nat` for the guess), and a section in guitest.

## Build
```
qmake cpmdiskwrangler.pro && make          # or: cmake -S . -B build && cmake --build build
```
The `.pro`, `CMakeLists.txt`, `.rc`, `.desktop` and `icons/` stay at the top level (the CI scripts look for `./*.pro`);
the program's sources and its compiled-in diskdefs are in `src/`. A new source file goes in the `.pro`, in
`CMakeLists.txt`, and in any `tests/*.pro` that builds `mainwindow.cpp` (they also `include(../core/diskwranglercore.pri)`).

* **Qt 6 and Qt 5.15 must both keep building** (see Acorn Disk Wrangler's AGENTS.md for the `#if QT_VERSION`
  places; the same here). qmake uses whichever `qmake` you run; CMake prefers Qt 6 and `-DUSE_QT5=ON` forces 5.
* **Version.** `version.pri` (qmake) and `version.cmake` (CMake) compile in `git describe --tags --always --dirty` as
  APP_VERSION, shown in Help > About; "unknown" without git, or set it with `qmake APP_VERSION=...` /
  `-DAPP_VERSION=...`. It is read when qmake/CMake runs, so re-run them after a new commit or tag.
* **Releases.** `.github/workflows/build.yml` builds Windows, macOS and Linux packages linked to Qt's *shared*
  libraries (keep it that way: the LGPL lets users replace them). Each is built twice so that the licences of every
  shipped library (`core/ci/collect-licences.sh` -> `licences-bundled.qrc`) are compiled in (Help > Licences,
  `core/diskwrangler/ui/licences.cpp`). Linux also gets a `.deb` against the system's Qt (`core/ci/make-deb.sh`; built on Ubuntu 22.04, it
  installs on 22.04+ and Debian 12+); Windows, for a tag or Run workflow only, an Inno Setup installer
  (`core/ci/installer.iss`; each program's AppId in it is fixed for good). A tag `vX.Y.Z` publishes a GitHub release
  whose notes are `release-notes/<tag>.md` when that file exists. The details for people are in `core/docs/building.md`;
  a 32-bit Windows 7 build (not tried yet) in `core/docs/building-windows-32bit.md`.
* **Still identical copies in all three programs (Acorn, CP/M, FLEX) - change all three:** `.github/workflows/build.yml`, `src/licences.qrc`,
  `licences/`, `version.pri` and `version.cmake`. (The CI scripts, the building and retro-files documents, the settings
  helper, the button bar, the Finder-open filter, the licences viewer and `settingstest` are in the core.)

## Test
```
tests/run_all.sh <build dir> [<real image dir from tests/fetch_real_images.sh>] [<Acorn Disk Wrangler source>]
```
builds every test and runs them all, with the independent checks; it needs **cpmtools**, **libdsk-utils** (Ubuntu
packages) and Python 3, and ends "ALL PASSED". [docs/testing.md](docs/testing.md) lists each test. For a UI change,
`guitest` is the one that matters (menus, buttons, drops, drags, the format dialog, Copy / Paste). `tests/screenshot`
is built but not run by `run_all.sh`: run it by hand to show the owner a new or changed element.

## Pitfalls (things that bit us)
- **The format dialog's form must keep what was typed.** Deriving a format normalises it (one side forces side
  order `alt`), so refilling the form from a tried reading changed the next try: 1 side then 2 sides read nothing
  on an `outback` disc. A reading tried by hand is selected without refilling the form (`m_keepForm`), and one-sided
  formats leave the order shown alone (`guitest` checks this on a new Acorn Z80 disc).
- **Readings go stale.** `m_det` is scored when the disc is opened or made (a new disc: empty). The format dialog
  scores them again first (`MainWindow::rescoreReadings`, `Detect::reevaluate` keeps detection's bonuses).
- `slots` is a Qt macro: don't use it as a variable name.
- GUI tests: synthetic drops need DragEnter, DragMove and Drop sent to the tree's **viewport**; dialogs inside a
  drop handler are deferred with `QTimer::singleShot`; `MainWindow::autoAnswer` answers the questions in tests.
- A drag's temporary folder is deleted when the program exits (as the retro-files spec says): copy it if a test
  needs it afterwards.

## Known gaps / ideas
Other BBC Micro CP/M systems; undeleting Torch CP/N files (FFFF entries); a check of Torch CP/N discs written here on a real Torch (or an emulator running CP/N);
unsqueezing .?Q? files in the viewer; per-head sector bases
(Kaypro 4 side 1); new discs with a filesystem per side; TeleDisk 1.x LZW; DateStamper stamps; CP/M 3 passwords (kept, not
checked); an MBASIC detokeniser for the viewer; writing TeleDisk.
