# The window - CP/M Disk Wrangler

How the window works (kept in step with Acorn Disk Wrangler), and names and character sets. Moved out of
[AGENTS.md](../AGENTS.md) (9 Dec 2026) so that work which doesn't touch the window needn't read it. Read it before
changing `mainwindow*`, a dialog, imports, names or a GUI test.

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
- **The order of a raw image's sides** (`Cpm::RawSides`; `cpmdw`'s `--sides` and `--to-sides`): the user can give it in New disc image ("Raw image's sides", back to the
  format's usual order when another format is chosen), in the format window ("Sides in the file") and by the raw file kind chosen in Save As. `OpenedDisc::rawSides` holds an order given, and
  `rememberFormat` keeps it with the format (setting `rawsides/<file>`), as a disc with few files reads the same either way. Auto: worked out, and Save As keeps the file's.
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
- **Disc images dropped on the menu bar or button bar** open, in new windows when this one has a disc (the kit's
  `DiscWindow::dropEvent`); dropped on the list of a disc, they're added to it as files.
- **Dragging out** (the same design in Acorn Disk Wrangler, whose docs/gui.md has the rules in full): `makeMime` gives a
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
  Extract takes one chosen by itself (`extractOneDeleted`, core v1.14.0: undeleted in memory, read, put back).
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
