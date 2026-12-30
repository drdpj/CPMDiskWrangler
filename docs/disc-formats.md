# Disc formats - CP/M Disk Wrangler

The facts the code relies on for each format and container, how sure we are of each, and the real discs they were
checked on. Read this before changing `core/diskwrangler/device/` (the containers, in DiskWranglerCore), `src/cpmformat`, `src/cpmfs`, `src/torchfs` or the diskdefs in
`src/resources/`. The design rules are in [AGENTS.md](../AGENTS.md), how a format is chosen in
[detection.md](detection.md), and the tests named here in [testing.md](testing.md).

## Format facts (confidence noted)
- **Directory entries** (cpm(5), verified with cpmtools on generated and real discs): status 0-15 user (16-31:
  P2DOS users, or CP/M 3 password entries), 0x20 label, 0x21 time stamps (every fourth entry), 0xE5 free.
  Name bytes 1-11 with attributes in bit 7 (F1'-F4' on name bytes 1-4, T1' R/O, T2' SYS, T3' ARC). EX (byte 12,
  low 5 bits) and S2 (byte 14, 6 bits) make the logical extent; RC (byte 15) <= 128; 16 one-byte or 8 two-byte
  block pointers (two-byte when DSM > 255). An entry holds EXM+1 logical extents of 16K.
- **Byte 13 (S1/Bc)**: the bytes used in the last record (1-127; 0 = 128). CP/M 3 and **cpmtools on every
  format** write it; CP/M 2.2 leaves it 0. We honour it whenever it is 1-127 and always write it (this is what
  made our sizes match cpmtools on the z80pack discs). ISX's "unused bytes" meaning is not supported.
- **CP/M 3 stamps**: SFCB in every fourth entry: 3 x (4-byte create/access stamp, 4-byte update stamp, password
  mode, reserved) for the 3 entries before it; date = days since 31 Dec 1977 (LE16), hour and minute BCD. Stamps
  are written only when the label's mode byte enables them (P2DOS/ZSDOS: always). Checked with `cpmls -F`.
- **Skew** (cpmtools' algorithm, `Format::derive`): logical sector i -> physical index `xlat[i]` within the track;
  applied to every track. IBM 3740 skew 6, Osborne single density skew 2, Osborne 8" double density skew 3,
  Heathkit H8D skew 4 (`22disk-hea4`). Some machines keep pairs of sectors together (Acorn Z80, Christian Rovsing's CR7), which
  only a table can say (`skewtab`).
- **Side order**: `alt` (cylinder by cylinder), `outback` (side 1 runs back from the last cylinder: Acorn Z80),
  `outout`. Raw images are cut into tracks cylinder by cylinder; a raw image in cpmtools' logical order is read
  with `alt`.
- **cpmtools definitions don't state the number of sides.** We infer 2 when tracks > 86, and detection tries a
  definition both ways when the inferred count doesn't fit the image (that is how a 40-cylinder double-sided
  Kaypro 4 disc is matched to `kpiv`, "tracks 80"). For new discs the built-in definitions say it explicitly.
- **Editing a real mixed-density IMD** (`fstest addto --force` on an Osborne 8" disc): track 0 stays
  byte-identical, every track keeps its mode, only the directory and data tracks change.
- **Kaypro** (`kpii`, `kpiv`): sector IDs from 0; `dirblks 4` / `dirblks 2` (the Kaypro reserves 4K for a 2K
  directory). Real Kaypro 4 discs number side 1's sectors 10-19; a new disc made here uses 0-9 on both sides
  (**unverified on a real Kaypro**; per-head sector bases are not modelled).
- **Amstrad**: CPC data IDs C1-C9 (no boot tracks), system 41-49 (2), IBM 01-08 (1); PCW 180K IDs 1-9. The PCW/+3
  boot sector spec (byte 0 = 0 or 3) describes the disc; libdsk writes it for pcw720 (decoded to 2K blocks, 256
  entries, 1 reserved track - matching cpmtools' `cf2dd`).
- **Acorn Z80 second processor**: from Acorn Application Note 007: 80 track double-sided, 10 x 256-byte sectors
  (FM), side 1 runs back from track 79, 3 reserved tracks, 128 entries, logical 512-byte sectors from physical
  pairs 0/1 4/5 8/9 2/3 6/7 (skew table `0,1,4,5,8,9,2,3,6,7`), sector IDs 0-9. The 2K block size is inferred from
  the 388K the note states. Real discs are kept as raw 409,600-byte files in two ways: interleaved (cylinder 0 side 0, cylinder 0 side 1, ...:
  `cave.dsd`, `cpm1.dsd`) or **side after side** (all of side 0, then all of side 1, so the files on side 1 run back
  from the end of the file: `cpm2.dsd`-`cpm7.dsd`, the owner's installation and application discs). Detection tries
  both (see [detection.md](detection.md), step 1) and a save keeps the file's order. The six side-after-side discs
  (47, 46, 64, 37, 40 and 32 files) each detect as acorn-z80 with high confidence, every file identical to
  `tests/acornz80_check.py`'s, and a file added to a copy reads back with it, the others unchanged. Before that:
  **Checked on three real discs** (the owner's, raw, interleaved, 409,600 bytes, not in
  the repo: Colossal Cave `cave.dsd`, CP/M installation discs 1 and 2 `cpm1.dsd`, `cpm2.dsd`): each detected as
  acorn-z80 with no rival and a clean Check, every file (12, 48, 47) identical to `tests/acornz80_check.py`'s (an
  independent reader written from the note alone); an added file reads back with it, and tracks 0-2 of side 0
  and the odd entry below are left untouched. Disc 1 holds the CP/M system in tracks 0-2 and is full (0 blocks
  free). The real discs also have:
  - **an Acorn DFS catalogue on track 0** (sectors 0-1, in the boot area): title "Acorn CP/M", one locked file
    `$.CPMDISC` from sector 2 to 800, so the BBC's DFS sees a full disc; byte-identical on all three. On `cpm2.dsd`
    the same catalogue is also on side 1's cylinder 0 (DFS drive 2) - but that is CP/M's last data track, which a
    full disc overwrites (`cpm1.dsd`) and `cave.dsd` has blank, so it is formatter leftover, not reserved, and new
    discs don't get it. Tracks 0-2 are otherwise E5 unless the CP/M system is on them. Format key
    `acorndfs yes`: new discs get it (track 0 byte-identical to the real one), detection counts it for the format (`Candidate::agrees`) and does
    not take it as a foreign filesystem.
  - **directory entry 0 that is not a file**: user 0, name bytes `fe bd ee 29 00 30 db 29 3f 1f 1d`, S2 0x39, RC 0,
    no blocks - only on `cave.dsd` (entry 0 is an ordinary file on the installation discs), so it is not part of
    the format: probably leftover junk. Handled generally as an *inert* entry
    (`Volume::inertEntry`: a user entry with control characters in its name, no records, no blocks): not listed,
    its slot never reused, a warning (not an error) in Check; detection tolerates one (`KInert`), and an all-zero
    entry is never inert. More real discs would show whether every Acorn disc has it and what it holds.
- **ImageDisk**: header line + comment up to 0x1A; per track mode, cylinder, head (bit 7 cylinder map, bit 6 head
  map), count, size code (0xFF: a table of sizes), sector numbering map, records 0-8 (0 missing, even =
  compressed, 3/4 deleted, 5-8 with data error). Checked against an independent Python parser
  (`tests/decode_container.py`) and libdsk.
- **Density of a new disc** (the ImageDisk mode of each track; issue #5, 24 Nov 2026): a definition's `imdmode`, else
  cpmtools' `fm yes` / `datarate SD` (FM), else MFM; 500 kbps for an 8-inch shape (26 x 128 or 26 x 256) or a track of
  7,680 bytes or more, else 250 kbps (`defaultImdMode`). cpmtools' diskdefs rarely say, so single-density formats came
  out MFM. The built-in file now gives these an `imdmode`, their layout cpmtools' own: `ibm-3740`, `zen9`, `mds-sd` (0,
  8-inch FM: single density by definition), `rm-sd` (2: cpmtools' notes, "all tracks FM 16x128"), `trsomsssd` (2:
  cpmtools' notes), `osb1sssd` (2: cpmtools' notes say MFM, but 13 real Osborne 1 single-density ImageDisk files, all
  detected as it, are mode 2 on every track). Not changed: `mds-dd` (Intel M2FM, which ImageDisk has no mode for),
  and formats with 128-byte sectors but no evidence of their density (the Memotech types). A DSK file records no
  density (the extended format's data-rate and encoding bytes are written 0, "unknown"). Tests: `fstest` checks every
  track's mode against a table written from the machines (`expectedImdMode`), and the console case
  `44-single-density-imd-fm` reads the mode bytes of `cpmdw new` images with `tests/imd_modes.py`.
- **The head in the sector IDs** (issue #11, 21 Dec 2026, core v1.11.0): a new disc's sectors record the physical
  head, except where a definition's `idhead N` says otherwise (`RawLayout::idHead`, opt-in in the core). Research
  Machines' disc controller (the IDC, the 480Z's MD1 unit) and FORMAT write head 0 in the IDs on *both* sides: every
  two-sided RM ImageDisk file the owner has (26 at first, about 90 380Z and 480Z discs on a later count) stores side 1
  with the head byte 0x41 and a head map of zeros. So `rm-sd`, `rm-dd` and `rm-qd` have `idhead 0`, and their new
  discs, and raw images of them saved as ImageDisk or DSK, are laid out the same way (before, side 1 had H = 1 and no
  head map). An ImageDisk or DSK file keeps the IDs it has. Checked by `fstest` (`expectedIdHead`) and, against five
  real discs in `testdata/real/rm`, by `tests/rm_ids.py`: the same tracks, sizes and IDs as the discs RM's FORMAT
  made (`480ZDSDD`, `480ZDSQD`). Not copied from them: the data rate. Both real `rm-qd` discs were read at 300 kbps
  (modes 1 and 4: a 360 rpm drive), and a new one is written at 250 kbps (`imdmode 5`).
- **256 or more sectors to a track** (a hard disc's layout, CPMDiskWrangler issue #7, core v1.6.1): a definition may
  have up to 65,535 sectors to a track (cpmtools' own diskdefs have `nc200cf`, 256, and `z80pack-hdb`, 16,384; before,
  anything over 255 was skipped without a word). Only a raw image holds one: ImageDisk and DSK give a track's sector
  count and each sector ID one byte, so the core's save refuses such a track in them, `cpmdw new` makes a raw image of
  such a format (and refuses `--container=imd`, `dsk`, `edsk`), and File > New disc image offers only raw for it
  (`Format::rawOnly`, which also counts a sector base that takes the IDs past 255). A raw image's sectors are numbered
  on past 255 (`Sector::r` is an `int`). A definition from a `--diskdefs` file that is skipped is a warning, with its
  reason, and `--format` of its name says why there is none. Test: console case `45-diskdefs-hard-disc-256-sectors`
  (cpmtools reads back what `cpmdw` wrote); the core's `devicetest`.
- **Mixed density / track 0 of its own shape**: each `Track` keeps its sectors and IMD mode; `Image::shape()` takes
  the most common shape **by bytes** (not by track count) and counts heads only where that shape occurs. A format
  may declare `track0 SECTRK SECLEN fm|mfm [FIRSTID]` (cpmtools ignores the key); it must be inside the boot area,
  so the filesystem never reads it. `makeBlank` reshapes cylinder 0 head 0 (FM at the same data rate as the
  other tracks: IMD mode 0/1/2 for 3/4/5). As a raw image (since core v1.2.0, series `containers`) a one-sided disc
  keeps track 0 at its own size (`RawLayout::t0sectrk`), and a Research Machines disc with a disc on each side keeps
  all of side 0 then all of side 1, each with its own track 0, as real RM images are; a double-sided disc that gives
  only side 0 its own track 0 has just that track shorter (`RawLayout::own`, core v1.19.0; refused before).
  Or track 0 is **padded** with zeros to a full track (`Track0Raw::Padded`: New disc image's tick box, Save As's
  "track 0 padded" file type, `--track0=padded`, core v1.3.0), every track the same length, which any format can be
  kept as. Save As and `cpmdw convert` (`Cpm::saveDiscAs`) cut the disc into its tracks as the format lays them out
  (`formatTracks`: a container's own tracks, or a raw file's bytes at either size, chosen by the file's size - nothing
  in the bytes tells padding from blank sectors) and write them out: to raw at its own size or padded (unnamed, as the
  raw file it came from was, else its own size); to ImageDisk or DSK laid out as `makeBlank` lays out a new disc
  (`shapeBlank`), so a raw disc's track 0 is FM again and a raw Microbee DS80's data tracks get IDs 21-30. A disc not
  in its format's shape is saved as it always was. `--format` (and Tools > Disc format) reads a raw file of the own-size
  length with track 0 at its own size (`rawLayoutFor`); before, it read it with every track alike and saving padded the
  end of the file. Detection reads all of these back: its raw layouts include track 0 at the format's own size and
  padded (one side, or two sides side after side or cylinder by cylinder; side after side with every track alike fits
  a disc on each side only for a format with its own track 0, or one with `twosided yes` and none: `rm-sd`). Detection counts it for the format when the disc's track 0 matches its `track0`
  (`Candidate::agrees`), against it when it doesn't, and neither way when a raw file's track 0 is a full track (padded, or not this
  format: the bytes can't say). `sameLayout` ignores it (it doesn't affect the filesystem). After ranking, every reading of a disc
  whose track 0 has a shape of its own records it in its format (`detect()`): a raw layout's short track 0 (as FM),
  or an ImageDisk / DSK file's track 0 when its sectors are one size, a library format's reading included (`amp1`'s
  layout on a disc with a single-density track 0); only inside the boot tracks. So Save As keeps it whatever the
  reading. Tools > Disc format's form has a "Track 0 sectors" row (count, size, FM/MFM) that sets it by hand; other
  system tracks are listed below it and kept until that row is changed.
  - Microbee: `microbee-ds80` data tracks (after the reserved ones) are numbered from 21 (`datasect 21`), the reserved ones from 1. `makeBlank` reshapes the data tracks to `dataId` (DSK/IMD only; a raw file has no IDs) - without it a new DS80 disc was "Bad Sector" in ubee512. `microbee-ss80` is `microbee40`'s layout on 80 cylinders, one side (IDs 1-10 everywhere); `microbee-ds40` is `microbee40`'s layout on 40 cylinders x 2 sides (`heads 2`; cpmtools' `microbee40` has no sides key, so on its own it is read as one side of 80 cylinders, which is what a DS40 made from it used to be. No Microbee disc is 40 track on one side of 80 cylinders, so `microbee40` is withdrawn from the library by a `withdraw` line in the built-in diskdefs) and, as a raw file, the same bytes as SS80, so a raw file is detected as either. Checked on `dtoolkit_disk_3_ds40.dsk` (35 files, detected as `microbee-ds40` with high confidence).
  - DSK containers: `Kind::Edsk` ("EXTENDED CPC DSK File", per-track size table) and `Kind::Dsk` (the original "MV - CPCEMU Disk-File", one track size, which the Microbee repository's discs use and some older emulators read (ubee512's own DSK code doesn't check the header at all: it reads both the same, as long as every track is the same size)). New discs and Save As offer both; `writeStandardDsk` refuses a disc whose tracks differ in size (a boot track of its own shape, mixed sector sizes) and says to use an extended DSK. Opening and saving a file keeps its kind (the data is patched in place).
  - Sharp (only *some* Sharp formats are inverted; the MZ-800 P-CP/M disc below is ordinary): `sharp-sds400` (40 cylinders x 2 x 10 x 512, 2K blocks, 128 entries): the sectors are stored inverted (`complement yes`, libdsk's "complement"; empty space reads 1A, not E5) and a cylinder is read side 1 first (`sides altrev`; IDs 1-10 on side 1, 11-20 on side 0), cylinder 0 (both sides, one track 16 x 256) reserved. The inversion is applied in `readLogical` (detect.cpp) and `Volume::readBytes/writeBytes`; detection tries inverted readings when the image is mostly 1A with hardly any E5 (`looksInverted`). New discs of it can't be made yet (per-side sector IDs). A raw file of one is 408576 bytes, as the odd track is shorter. The MZ-80B's discs (`22disk-sha1`, Microtechnology's CP/M 2.2, 27 real discs with a list of their files) are the same with 35 cylinders, except that only the first sector of cylinder 0 side 1 is 256 bytes, the rest 512: a definition can't say that, so none are made new and a raw file of one (358144 bytes) isn't read. The MZ-800 P-CP/M disc (`PCPM.SYS`, 40 cylinders x 2 x 8 x 512, boot track 16 x 256 on cylinder 0 side 1) is outback: `oddTrackPenalty` marks down readings that put a track of another shape in the middle of the data (outout), so outback ranks first. S2 bit 7 (BDOS's "written to" flag) is tolerated in directory entries.
  - `vector-26x256`: Vector Graphic CP/M 2.2 56K (`CPM22-56K-DSDD.DSK`, 376064 bytes): track 0 FM 26 x 128, then 56 tracks of
    26 x 256, skew 5 (sectors 5 apart: the directory is logical sectors 0-5 of the third track), 4K blocks, 48 directory
    entries (the rest of the first block holds unrelated system data, which is why 128 would read junk), 2 boot tracks.
    cpmtools reads it as `seclen 256 tracks 56 sectrk 26 blocksize 4096 maxdir 48 skew 5 boottrk 1 offset 3328` (fsck clean).
    The generic search finds it too, read-only, with 128 entries: `detect()` also tries raw layouts of one track 0 of
    26 x 128 or 16 x 128 FM and the rest in 256/512/1024-byte sectors (one side).
  - `osborne-8dd`: worked out by detection from 7 real Osborne 8-inch discs (track 0 FM 26 x 128, then MFM
    8 x 1024, skew 3, 2 boot tracks, 2K blocks); directory size 128 is the whole-block reading (96 would read
    the same discs). New discs made here have the same track structure as the real ones (checked with
    `tests/decode_container.py` and the IMD dumper).
  - `rm-dd`, `rm-qd`: cpmtools' layouts plus track 0 FM 16 x 128 from Adam Sampson's RM archiving notes
    (offog.org), and checked since on many real RM discs (below, and `tests/rm_ids.py`).
  - On double-sided discs `makeBlank` gives only cylinder 0 head 0 the track 0 shape. Raw layouts
    (`RawLayout::t0sectrk/t0seclen`) give cylinder 0 of **each** side the track 0 shape, as on the RM discs;
    `RawLayout::own` gives any other track its own.
- **Microbee DS80** (`microbee-ds80`, `microbee-ds84`; parameters from uBee's patched cpmtools, credited in
  `THIRD-PARTY-NOTICES.md` and the diskdefs comments): 80 cylinders x 2 sides, 10 x 512, skew table `1,4,7,0,3,6,9,2,5,8`.
  DS80 numbers the sectors of its reserved tracks (cylinders 0-1) 1-10 and those of every data track 21-30; the
  diskdef key `datasect 21` (`Format::dataId`, same name as uBee's) makes `makeBlank` do that for new IMD / DSK
  discs (a raw image records no IDs). Reading needs nothing: sectors are addressed by ID order. Checked on
  `games_demo_ds80.dsk` (DS80) and `peter_broughton_v2.2p_2of2_ds84.dsk` (DS84).
- **Tatung Einstein** (`einstein`): 40 tracks x 10 x 512, one side, sector IDs 0-9, 2 reserved tracks, 2K blocks, 64
  entries, no skew. Its DPB says DSM 257 although the disc holds about 95 blocks, so the directory has **two-byte block
  pointers** (8 an entry); the diskdef key `ptr16 yes` (`Format::ptr16Forced`) says so, and only the pointer width
  changes (the real block count still limits the disc). cpmtools has no such key (Damien Guard's workaround is to fake
  `tracks 103`), so `fstest` / `verify_independent.sh` leave `einstein` out. Before the definition existed, `amp1`
  (same geometry, one-byte pointers) matched and read files as blocks 1,0,2,0,... - high confidence, wrong data.
  Now such a reading is flagged (`DirScore::widePtr`: two or more small block numbers in a row then zeros, as many
  as the records need; a real one-byte directory has a nonzero byte beside each pointer), is never "clean", and says
  so in its explanation. Tools > Disc format has a "Two-byte block pointers" box for trying it by hand (`ptr16`);
  the summary line says "two-byte block pointers" for a forced reading. No real image trips the signal.
  Checked on `JSWSHOW_SHOWJUMPER.dsk` and `JSWSHOW_JETSETWILLY.dsk` (the latter has a CRC-error sector on the last
  track, so it opens read-only, and a file whose name is eleven spaces: `blankNamedFile` in `detect_score.cpp` accepts one
  with blocks instead of calling it nonsense).
- **Fewer blocks than the tracks hold** (`dsm N`, `Format::dsmGiven`; issue #8): RM's MP/M II Winchester volume has DSM
  2013 where its 252 data tracks hold 2016 4K blocks, and no track count gives 2013. `dsm N` (the DPB's figure, at
  most what the tracks hold; more and the definition is skipped with the reason; `dsm 0`, which some files have, means from the tracks) replaces the worked-out `dsm`, which
  free space, allocation, the map and `check` all read; the summary line says "blocks 0-N (dsm N)". cpmtools has no
  such key: it is an optional extension (as `twosided` and `ptr16` are), and a definition without it works as before. A keyword the parser doesn't know is a warning (`<file>: diskdef NAME: line N: unknown keyword 'K'
  ignored`), in the text and `--json`; the bundled files give none. Tools > Disc format's form has a "Last block (DSM)"
  field (0 = "from the tracks"), filled from the reading selected, so a library `dsm` survives a change to another
  field; it also covers a system with DSM 255 or less on tracks that hold more blocks (one-byte pointers, which the
  form could not otherwise give). guitest checks it. Console case `54-diskdefs-dsm-and-unknown-keyword`.
- **National character sets**: names on Danish / Norwegian / Swedish discs use `[ \ ] { | }` for ÆØÅ æøå (German: ÄÖÜ äöü),
  so detection's name check allows `[`, `]` and `|` (`<>,;:=?*` are still refused). The RC Piccolo COMAL discs have
  nine such names (`brøkregning`, `årsløn_1`, ...) that used to count as nonsense entries. Names are shown and
  extracted as they are on the disc (`br|kregning`); `|` is not a legal Windows file name, so extracting to Windows has
  not been checked.
- **Names with no base name**: `.HEX` / `.PRN` (the assembler leaves them, empty, when run without a file name) are
  files, not nonsense: `blankNamedFile` in `detect_score.cpp` accepts a blank base name with a valid extension, with or
  without blocks, and a name of eleven spaces only when it holds blocks (the Einstein Jet Set Willy disc).
- **More system tracks of their own shapes** (`systrack CYL[-CYL] 0|1|both SECTRK SECLEN fm|mfm [FIRSTID]`, a line for each
  shape; `Format::sysTracks`; this program's own key, issue #12): what `track0` can't say. Epson QX-10, cylinders 0 and 1 on both
  sides 16 x 256 (ten real discs); CompuPro and Advanced Digital 8-inch, track 0 single density on both sides; ITT 3290, 26 x 128
  FM on side 0 and 26 x 256 MFM on side 1. All must be in the boot area. One line for cylinder 0 side 0 is the same as `track0`,
  and the two aren't used together. `Format::ownTrack` answers for both keys, and `rawLayout()` gives a raw image's layout.
  - Two kinds of CompuPro disc exist: its own system discs have the odd track 0 on both sides, `gifcdos1` and `gifcdos2` on side 0
    only. New discs are the first kind. A raw image of either at its own size is read (detection tries the format's shape, track 0
    on both sides, and on side 0 only), and Save As writes the shapes the disc has (`withDiscsSysTracks`).
  - A **padded** track is known by what follows its own sectors: one byte over and over. Anything else is data, so the track is a
    full one, and the disc is saved as it is (`onlyPadding`; before, converting to ImageDisk cut such a track 0 short).
  - Sharp SDS400 (`sharp-sds400`): cylinder 0 side 1 is 16 x 256. Its raw image (`sds400.RAW`) wasn't read before; it is now, and
    `cpmdw convert` of the ImageDisk copy to raw gives the same bytes as that file, which another program made.
  - Cylinder 0 counts for or against the format (`Candidate::agrees`), both sides of it where the format gives both a shape: Research
    Machines' discs and the RC702's have the same one on side 0, and only side 1 tells a blank one of each apart.
- **For existing discs only** (`existing yes`; `Format::existingOnly`; this program's own key): the real discs have tracks a
  definition can't describe: side 0 of the ATR8000's cylinders 0 and 1 has one 128-byte and nine 512-byte sectors. They are read
  and changed as any other format, as each track of an ImageDisk or DSK file has its own shape. The format isn't listed for new
  discs, and `cpmdw new --format=NAME` refuses it (exit 6), as the machine couldn't start from what would be made. Console case
  `64-format-for-existing-discs-only`. `atr8000-ss` is offered: two of its three real discs are plain data discs.
- **Suggestions** (`untried yes`; `Format::untried`; this program's own key): a definition from somebody's list that nobody here has tried on
  a real disc. A disc read with it opens read-only until the user confirms it, it is never taken for an empty directory (only listed, to choose), and no new discs are
  made of it (exit 6). [detection.md](detection.md), "Definitions from the 22DISK list"; console case `73-listed-formats`.
- **A separate disc on each side** (`separatesides yes`; `Format::fixedHead` picks the side; cpmtools ignores the
  key): `tracks` etc. describe one side. Detection tries every single-sided library format this way on a
  two-sided disc (scoring side 0, plus side 1 if it reads sensibly, plus each side's track 0 shape); the window
  then attaches one `Cpm::Volume` per side (`m_vols[2]`), and every row, `FileRef`, drag payload and import
  carries the side. Drags between the two sides of one window are allowed; drags back onto the same side are not.
  Not yet: generic search for separate sides (only library formats).
  `cpmdw --format=NAME` for such a format (`twosided yes`) takes detection's separate-sides reading of NAME when
  there is one and side 1 reads as a disc of that format (`evaluate` > -5, detection's own test), so both sides can be
  written (issue #10: a new `--separate-sides` disc opened read-only, and naming the format reached only side 0).
  Console case `53-separate-sides-named-format`.
  **New discs of this kind**: a single-sided definition with `twosided yes` (`rm-sd`, `rm-dd`, `rm-qd`) gets a
  "Double-sided: a separate disc on each side" box in File > New disc image (`cpmdw new --separate-sides`); ticking it
  gives `separateSides` + 2 heads, and `makeBlank` formats both sides (each side its own directory, stamps and label if
  asked) and, as IMD/DSK, gives cylinder 0 of **each** side the track 0 shape (FM 16 x 128; `rm-sd` has none: every
  track of both sides is FM 16 x 128). As a raw image the file is side 0 then side 1 (`RawLayout::sideBySide`)
  with a track 0 on each, 732,160 bytes for `rm-qd` - the size of the real discs (`BASIC-disk1.img`, `basiczasm.img`),
  detected back as `rm-qd`, a separate disc on each side. A single-sided format with its own track 0 is still refused as
  raw. The boot track is made blank (E5), not with RM's boot code. Tests: `fstest rm-qd+ds raw|imd|edsk` (both sides
  written, committed, reopened, detected), `tests/verify_rm_sides.py` (cpmtools reads each side of the raw file: first
  track padded to a full track, `fsck.cpm` clean, every file exact; also run on the real images), and guitest.
  Side after side is the usual order of such a raw file, but one may have been made with the sides in turn. Detection reads both. `--sides` says which when a disc
  can't show it (`Cpm::RawSides`; new discs too), and `convert --to-sides` writes a copy in the other. Save As and `convert` keep a raw file's own order, and give an ImageDisk
  or DSK file's disc the usual one (`saveDiscAs`). Before 28 Dec 2026 a raw file with the sides in turn and a track 0 of its own shape was converted as if side after side, which mixed
  up its tracks, and an `rm-sd` ImageDisk file became a raw one with the sides in turn. Console case `66-sides-of-a-raw-image`.
  `rm-sd` (issue #6, 24 Nov 2026): a double-sided single-density disc is two single-sided `rm-sd` discs, as the owner's
  hand-built ImageDisk of one showed (detected `rm-sd`, certain, a disc on each side; read and written on both sides by
  a Research Machines 480Z). As raw, side 0 then side 1 (163,840 bytes), detected back as a disc on each side; so
  too while side 1 is still empty (since 30 Dec 2026: the one-sided reading has no place for half of the file).
- **Research Machines 480Z** (checked on three of the owner's real discs: `BASIC-disk1.img`, `BASIC-disk2.img`,
  `basiczasm.img`, raw, 732,160 bytes): side 0 then side 1 in the file; each side = FM track 0 of 16 x 128 (RM
  boot code, "Quad density disc"), then 79 tracks of 9 x 512; each side is an `rm-qd` disc (skew 5, 3 boot
  tracks, 2K blocks, 128 entries). All 20 files match cpmtools (run on each side cut out of the file); an edit of
  side 1 left side 0 and both track 0s byte-identical and passes `fsck.cpm`. The images are the owner's, not in
  the repo: `guitest --rm <image>` and `run_all.sh` (from `<real>/rm/*.img`) use them when given.
- **Torch CP/N** (`torch-cpn`, key `torchcpn yes`; Torch Z80 second processor; checked on five of the owner's real
  discs, `SIG0.dsd`, `AdventureB01.dsd`, `TurboPascal30A.dsd`, `WordStar.dsd`, `StandardUtilities2.dsd`: raw, interleaved, 409,600 bytes, not in the repo).
  **Not a CP/M directory**, so no CP/M reading or block size can describe it: the program's CP/M search finds
  nothing and rightly called these discs "not CP/M" before. 80 cylinders x 2 sides x 10 x 256 (FM), file cylinder
  by cylinder. A sector address word is cylinder << 5 | side << 4 | sector, so logical sector = (word >> 4) * 10 +
  (word & 15), which is exactly the `alt` order the format uses. From the notes the owner supplied (a source comment
  on the directory and the address word) plus what the discs showed (each fact held on all five unless noted):
  - directory: track 0 and track 1 sectors 0-5, 256 entries of 16 bytes; **never-used entries are all zero** (not E5); deleted ones are below.
    Entry: word 0 = the first index sector (bit 15 = L2, else L3), word 1 = highest record number, byte 4 user,
    bytes 5-12 name, 13-15 extension, bit 7: 5-8 F1'-F4', 13 R/O, 14 SYS, 15 archived (the same positions as CP/M's
    attribute bits in the 8.3 name). Entries with index address **FFFF** are **deleted files**: CP/N keeps the name, user and record
    count and frees the sectors in the map. Evidence: `WordStar.dsd`'s six (`CREF80.COM`, `L80.COM`, `LIB.COM`,
    `LIB80.COM`, `M80.COM`, `TEN.MAC`, user 20, the last six slots) each have their old L3 index sector intact in
    free space, in the same order, with exactly the entry's record count, and the data still reads as those
    programs; the map marks none of it. `SHOW.C` on `SIG0.dsd` is another. Torch MCP 1.22 writes FFFF into a word
    in its map-handling code (around $9649), not traced further. So, as with CP/M's E5: deleted entries are not
    listed, a new file takes the first all-zero or deleted slot, and Delete here writes FFFF over word 0 and keeps
    the rest, as CP/N does (`fstest` checks both; `run_all.sh` checks the slot on the real discs). Undelete (series
    undelete) does that search: a deleted file is restored only where exactly one free index sector leads to a whole
    file of its record count and no other deleted entry has that count; on `WordStar.dsd` four are, and the restored
    files are Microsoft's M80 and L80 3.44, CREF80 and the TEN.MAC source. The disc
    map (series map-cpm) does that search to show a deleted file's data: on `WordStar.dsd` it finds all six (194
    sectors), `LIB.COM` and `LIB80.COM` (both 37 records) only as "one or the other", since nothing tells their two
    index sectors apart; `SHOW.C` on `SIG0.dsd` has no such sector left. Clearing makes a deleted entry after the last
    file's all zero (never used) and zeroes all but the FFFF of one before it, so a search that stopped at a zero
    entry (not checked in the MCP) would still find every file. An
    empty file gets one record of ^Z, since an entry can't be without data.
  - **index**: an L3 sector lists up to 128 data sectors; files of up to 128 sectors use one L3 (TURBO.COM, 121),
    larger ones an L2 listing L3s (ADV.COM, 141). Lists end at the first zero word. Data pointers carry **4000**
    (first record in use) and **8000** (second): every sector C000 except the last of a file with an odd number of
    records (4000); L2 pointers have no flags.
  - **allocation map** (track 1 sectors 6-7): word t = cylinder * 2 + side, bit s = sector s in use; bits 10-15 always
    set; words 160-255 FC00 (three discs) or FFFF (two; new discs get FC00); tracks 0 and 1 all marked. On every disc it marks exactly the sectors the files
    reach. Track 1 sectors 8-9 are the same bytes on every disc (a D6 D7 ... ramp, then zeros) but sector 9's byte 254
    (85 on three discs, 80 and 47 on the others; detection ignores it, new discs get 85):
    written by the formatter, so new discs get them and detection takes them as evidence (`Candidate::agrees`; the map's
    fixed bits are required at all). Free sectors are E5.
  - sizes are whole records (no byte count): a file added comes back padded with ^Z to its last record, as on CP/M
    2.2 (`fstest` expects that for Torch). User numbers 0-31 (`WordStar.dsd` uses 0, 10 and 20). No labels, no time stamps.
  - writing: index sectors first, then data, lowest free sector first (a sector is free when no file reaches it and
    the map doesn't mark it). Real CP/N's own order is not known and doesn't matter to a reader. Adding a 70,000-byte
    file to a copy of each real disc writes only sectors that were free, the directory and the map, and
    `tests/torch_check.py` (an independent reader from the notes alone) reads every file, old and new, and finds
    the map exact. **Not yet checked by Torch's own CP/N** reading a disc this program wrote.
- **TeleDisk**: 12-byte header (`TD` normal, `td` advanced), optional comment block, tracks (count, cylinder,
  head, crc), sectors (C H R N flags crc; data block with length and encoding 0 raw / 1 repeated pair /
  2 RLE). Checked against MAME's reader and on real Kaypro and Zorba images. 1.x advanced compression (LZW) is
  refused.
- **DSK / EDSK**: standard (fixed track size) and extended (track size table); sector data in recorded order;
  weak or short sectors (stored length != nominal) are read but never written.

## Sectors that aren't the format's
A disc's tracks can hold sectors besides the ones CP/M uses, and a capture can lose one or give it twice. So each side of a disc has a
`Cpm::Numbering`, worked out from the format and from what most of that side's tracks hold, and `Cpm::SectorFinder` looks sectors up by number:
- **Extra sectors** are passed over: never read, written, cleared or counted as bad. The file keeps them as they were.
- **A sector read twice** counts once (the first), and the track can't be written.
- **A lost sector** can't be read, and the ones after it stay where they are. Before, they moved up one and files came out scrambled.
- When most tracks don't have the numbers whole, or the image is raw, sectors are found by their position, as before.

Seen on real discs:
- **Research Machines single density, a sector 0 after 1-16**, normally on cylinders 2-39 (confidence: high, from RM's own `FORMAT.COM` V 4.2B). Its table
  of sector numbers ends in a 0, and the loop that builds a track takes that for one more. There is no room for it: it runs into the index hole and holds only
  the start of the track again. Images made through TeleDisk have it without a read error.
- The same discs captured another way: sectors numbered 117 or 128, and tracks read more than once round (27 sectors, most of them twice).

## Behaviour that follows from the formats
* Exact file sizes are kept where the disc can record them: the last-record byte count used by CP/M 3 and
  cpmtools.
* A short raw image is padded in memory and saved full size.
* **The disc map** (series map-cpm). CP/M keeps no allocation map: a block is used when a live extent names it (the
  directory's blocks always). ERA writes E5 into byte 0 of each extent and leaves the rest, so a deleted file's name,
  record counts and block pointers stay; only its user number is lost. Its blocks that no live extent names are shown
  as the deleted file's (as far as each extent's record count reaches), whatever else may have been written there
  since and freed again. Checked on the real z80pack discs (`cpm22`, `cpm3-1`, `cpm3-2`, `fig80`, `mpm-1`, `mpm-2`,
  `cpm13`, `cpm14`, ...) by `tests/cpm_map_check.py`. Clearing makes every such entry E5 throughout: CP/M reads the
  whole directory, so an E5 entry never ends it. On an inverted format (sds400) the fill is stored inverted, so CP/M
  reads the byte asked for (E5 stored as 1A; golden case 46 checks it on an inverted copy of a disc).
* **A track of another sector size in the data area** (8 Dec 2026, from a Sharp MZ-80B / MZ-2000 CP/M disc,
  `MZ-2Z047`). Read outback, its last logical track lands on cylinder 0 side 1, which the MZ formats as 16 x 256-byte
  sectors holding its IPL loader (stored inverted; it reads `IPLPROP-CP/M80`), not 8 x 512 like the rest. Any block
  with a sector of another size than the format's is not the filesystem's: never free (the disc's free space leaves
  it out, so a file that would need it finds the disc full), never written (a write there is refused), and its whole
  track is boot / system on the map, so Clear unused space leaves it alone. Golden case 48 checks it on a disc of that
  shape.
* **Sector IDs of a raw file.** A raw file holds none. Once the format is known its sectors are numbered as the
  format numbers them (`secbase`: Torch CP/N, Acorn Z80, Kaypro and Einstein from 0, CPC from 65 or 193; others from
  1): the disc map shows them, and Save As to ImageDisk or DSK writes them (owner, 7 Dec 2026: "if we know we have
  acorn or torch and they use sector 0, then we should be numbering like as we know what the format is").

## The system tracks (`cpmsystem.cpp`)
The tracks are those the format reserves before block 0. A disc has CP/M on them if they hold the CCP's list of commands (`DIR ERA TYPESAVE...`) or the start of a BDOS: six bytes of serial
number, a jump to byte 11H of its page, then the addresses of its four error routines in the same page. The BDOS says where it runs, so its neighbours can be checked: the CCP is the 800H bytes before it if
those begin with two jumps into themselves, and the BIOS starts E00H after it if there is a table of 17 jumps there, none to an address below it. Only parts that fit so are given separately. The BIOS is all
that follows, as nothing says where it ends. A boot loader reads the sectors in an order of its own, so every step along the track is tried, and the one in which most parts fit is used.
Of 756 discs called high (29 Dec 2026), 568 have something there: 398 CP/M, 251 of them with parts to give (189 all three). Nothing here depends on the machine.
