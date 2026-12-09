# AGENTS.md - working on CP/M Disk Wrangler

Read this before changing code: what the program is, where things are, the rules that must not be broken, how
the window works and how to build and test. Four companion documents hold the detail you only need for some work:

* **[docs/disc-formats.md](docs/disc-formats.md)** - the facts about each format and container, how sure we are of
  each, and the real discs they were checked on. Read it before touching the containers (`core/diskwrangler/device/`), `cpmformat`, `cpmfs`,
  `torchfs` or the diskdefs.
* **[docs/detection.md](docs/detection.md)** - how `detect.cpp` works out a disc's format, and why. Read it before
  changing a score, a bonus or a tie-break.
* **[docs/window.md](docs/window.md)** - how the window works, imports, names and character sets.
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

## The window, names and character sets
**Read [docs/window.md](docs/window.md) before changing `mainwindow*`, a dialog, imports, names or a GUI test.** It
holds the menus and button bar, Copy / Paste, dragging out, the disc map, undelete, imports, national character
sets and lower-case names. The rules most often needed:
- Menus, button bar and context menu keep the same order in all three programs (owner's rule).
- Every import ends in `importInto`, on the kit's import session; CP/M's rules are the hooks in `MainWindow::importHooks`.
- The directory always holds the raw 7-bit bytes: national character sets are for display and transfer only.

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
- **Read code in ranges, not whole files.** Find the place with `grep -n`, then read about 40 lines around it.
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
