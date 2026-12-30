# AGENTS.md - working on CP/M Disk Wrangler

Read this before changing code: what the program is, where things are, the rules that must not be broken, how
the window works and how to build and test. Four companion documents hold the detail you only need for some work:

* **[docs/disc-formats.md](docs/disc-formats.md)** - the facts about each format and container, how sure we are of
  each, and the real discs they were checked on. Read it before touching the containers (`core/diskwrangler/device/`), `cpmformat`, `cpmfs`,
  `torchfs` or the diskdefs.
* **[docs/detection.md](docs/detection.md)** - how `detect.cpp` works out a disc's format, and why. Read it before
  changing what makes a file look wrong, or a tie-break.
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

## Source map
**[docs/source-map.md](docs/source-map.md)** has one row per source file (program in `src/`, tests in `tests/`, and the
parts of `core/` this program leans on): what it holds and how the pieces fit. Don't read it whole: `grep -n` it for
the file or topic you need, then read that row.

## The rules that must not be broken
1. **Nothing is written to the file except by `Container::commit()` / `saveAs()`.** Filesystem code writes through
   `Container::write`, which stages; every read overlays the staging.
2. **A format's sectors are found by their numbers, through `Cpm::SectorFinder`, never by counting along the track** (that is only
   the fallback, when the numbers aren't known: raw images have none). Extra sectors are then passed over, and a lost or repeated one
   doesn't move the others. `Format::locate` alone doesn't know the disc. And sector ID order, never file order: `Track::byId` maps a logical index to the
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
   searching, or of a format that is only a suggestion (`untried yes`), is shown but read-only until confirmed. A directory that fails `check()` is read-only. TeleDisk
   files are read-only (Save As). Don't weaken this: a wrong directory size or block size means new files are
   written over data, or written where the real machine won't see them.
7. **The physical shape of a new disc must match the real thing.** A built-in definition that replaces a
   cpmtools one must describe exactly the same layout, including `dirblks` (`fstest library` checks this). A cpmtools
   definition whose layout no real disc has is left out with a `withdraw NAME "why"` line in the built-in file (e.g.
   `microbee40`, a "40 track" disc of 80 cylinders on one side); `fstest library` checks it is gone.
8. **A new definition needs proof** (docs/detection.md, "Definitions worked out from discs"): real discs of the machine, in images that record their
   own tracks and sectors, never raw ones. Without a disc it is a suggestion, and nothing it says may cast doubt on a known format.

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
* **Code checks.** `bash core/ci/lint.sh` (the workflow's `lint` job): no compiler warnings, nothing from clazy level 1, and
  no function over 100 lines (one that is still a single thing says why, and is marked NOLINT). A hint that doesn't fit
  is silenced on its line, with the reason.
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
  scores them again first (`MainWindow::rescoreReadings`, `Detect::reevaluate` keeps what detection found out about the format).
- **Read code in ranges, not whole files.** Find the place with `grep -n`, then read about 40 lines around it.
- `slots` is a Qt macro: don't use it as a variable name.
- GUI tests: synthetic drops need DragEnter, DragMove and Drop sent to the tree's **viewport**; dialogs inside a
  drop handler are deferred with `QTimer::singleShot`; `MainWindow::autoAnswer` answers the questions in tests.
- A drag's temporary folder is deleted when the program exits (as the retro-files spec says): copy it if a test
  needs it afterwards.

## Known gaps / ideas
Other BBC Micro CP/M systems; a check of Torch CP/N discs written here on a real Torch (or an emulator running CP/N);
unsqueezing .?Q? files in the viewer; per-head sector bases
(Kaypro 4 side 1); TeleDisk 1.x LZW; DateStamper stamps; CP/M 3 passwords (kept, not
checked); an MBASIC detokeniser for the viewer; writing TeleDisk; reading a disc with a sector missing from every track by the known
format it was (the gap allowed for, so that files without a part in it read correctly; docs/detection.md, 7a, only reports it now).
