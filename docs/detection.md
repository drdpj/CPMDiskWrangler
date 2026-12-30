# How detection works - CP/M Disk Wrangler

A CP/M disc doesn't record its own layout, so `src/detect.cpp` tries the possibilities and `src/detect_score.cpp`
judges them by one question: how many of the files look right? This is how, and why. The "How scoring works" help in `src/formatdialog.cpp` must match these rules: when a check or
tie-break changes here, change the help too (`guitest` checks it mentions the main sections). The format facts it
relies on are in [disc-formats.md](disc-formats.md).

## The steps
1. Physical layouts: the container's own; for raw images every library format whose size fits (exactly, or
   a truncated image at least 60% of it) and every factorisation into 128-1024-byte sectors, common sectors per
   track, 30-86 cylinders, 1-2 heads. A raw file exactly the size of a two-sided library format
   is also tried side after side (`RawLayout::sideBySide`: all of side 0, then all of side 1), the way some Acorn Z80
   discs were saved (`cpm2.dsd`-`cpm7.dsd`); until issue #13 only an **outback** format was. Only the known formats (and a remembered one) are tried on that layout:
   no searching, which would only find again what the cylinder-by-cylinder layout reads (side after side in order
   `outout` is the same bytes as `alt`). The physical description then ends "side 0 then side 1", and so does the
   reading's evidence. With few files, or none past the first track, both orders can read a disc, and nothing in it says which
   is right: the usual order for the format (`Format::rawSideAfterSide`: side after side with a filesystem on each side, else in turn) is chosen, and the other isn't counted as a rival (`findRivals`), or every
   such disc would open read-only. The user can say (`cpmdw --sides`, `withSides`): then the disc has two sides, every layout has that order, and side after side is searched too. Before, such a disc read as a 5 x 512 `alt` layout found by searching: the directory and the
   files on side 0 right, but every file reaching side 1 wrong, and read-only. A raw file twice the size of a
   single-sided `twosided yes` format whose tracks are all alike (`rm-sd`) is tried side after side too, as a disc on
   each side (issue #6, 24 Nov 2026); while side 1 is blank the same bytes also read as an 80-track one-sided disc, so
   that reading is "medium" and read-only until confirmed.
   An ImageDisk, DSK or TeleDisk image may have a few more cylinders than the format, or any number (less than twice) when nothing was written on those past its
   end (`Cpm::cylindersFit`): a 35-cylinder disc imaged in a 40-cylinder drive.
2. Library candidates that fit physically are evaluated directly. What the disc itself says for or against one is counted (`Candidate::agrees`): its
   sector-ID base, a track 0 of its own shape, the DFS catalogue Acorn's CP/M writes, a raw image of the right length. The PCW spec and a remembered format too:
   a format the user chose, then the disc's own description, come before anything worked out.
   A Torch CP/N format (`torchcpn`) is read by `evaluateTorch` instead: its map's fixed bits are required (else
   no reading), and a file whose index chain is broken or shares a sector doesn't look right. It is never "empty but used", and another
   filesystem's look-alike structures don't veto it (its own are stronger evidence).
3. The search: for each side order x boot tracks (0-6) x skew (1..sectrk-1; none beyond 32 sectors/track),
   read a window where the directory would be and classify the entries once; then for each block size and
   directory size (whole blocks only) score: +4 per file entry, +2 per entry whose block count matches its
   records, -3 mismatches, -15 nonsense entries, -8 bad/shared pointers or duplicate extents, +6 when the
   lowest file block is the first after the directory. These points (`Candidate::directory`) are only for the search: they pick what is looked at
   further, and are among the last tie-breaks.
4. The best 16 search results, and any whose directory scores the same as the last of them, are judged by their files (step 5), then named after an
   identical library format if there is one.
5. Readings whose "directory" is mostly nonsense, or scores below -5, are dropped. One per layout is kept. The rest are ranked by `Candidate::score`: how many
   files look right, less the nonsense entries. There are no weights. (Taking away the files that don't look right as well was tried: a full disc with many odd files,
   as `bbcto380Z.img`, then loses to a layout that lists three.) A file doesn't look right (`looksWrong`, `DirScore::faulty`) when
   - its entries don't add up: blocks out of range, shared, or not as many as its records need; an extent listed twice, or two entries for the same part of the file (extents 0 and 1 where the format puts both in one entry: `zena` on a disc of `22disk-comb`); or its first extent missing (a file of over
     16K read with blocks half the size has only its second);
   - it has a never-written (all E5) sector in its first 8K, or is all zeros. Real files have a few, so it only tells readings apart (and the
     user is told of them: `CpmVolume::neverWrittenNote`, the whole of every file, on any disc; it changes nothing here);
   - it starts as text and doesn't stay text to its ^Z. Bytes that are all 1 to 127 still count as text, whatever they are: a screen kept as it was displayed has the machine's line-drawing characters
     among its words, where a program nearly always has zeros and bytes of 128 or more (`VIXEN3.IMD`; golden case 75). An FF is no letter, though bit 7 is let off for WordStar: fonts begin with runs of them. (Not a `.COM`: many start with a jump and a message ending in ^Z, for `TYPE`. Tried and dropped: a list of likely
     first bytes, which marked down 10% of right readings, and "a `.COM` that is text is wrong", as a text file may be named `.COM`.)
   Otherwise there is nothing against it: "can't tell" counts as nothing wrong. Counting what looks *right* favours the wrong layout: a wrong side order of NEC `tdos-src` puts
   text where object files should be, so 22 files start like text there and 17 in the right one.
5a. Equal scores are settled in order, with no points (`ranksBefore`): the first file block after the directory (so the directory's size is right: it keeps the Bondwells from cpmtools' `bw12`,
   which has half of theirs); a disc that speaks against it (step 2); a known format; the better vouched for of two (`Format::standing`); the one with a place for more of the disc's cylinders; what the disc agrees with; the usual order of the sides; the directory's points; the likelier geometry
   (`plausibleGeometry`, `oddTrackPenalty`). A known format is one the library has, not a machine recognised: real machines used those layouts, and the search tries thousands of others.
5b. Confidence: a reading is "clean" (and so can be high confidence and writable) only with no nonsense entries, no bad or shared pointers, no pointers that look two bytes wide
   (the Tatung Einstein's directory, read with one-byte pointers), and more than half of its files looking right.
5c. What a disc says for or against a known format (track 0 shape, DFS catalogue, sector-ID base) is one function,
   `Detect::scoreKnownFormat`: detection uses it for library formats and the format dialog for a format typed by hand
   that equals one (`Format::sameLayout`), so it means the same whichever way the reading was made.
6. Not CP/M at all: an empty directory fits every layout of the right shape, so a disc whose directory area is
   just E5 (an Acorn DFS disc formatted by Acorn's FORM, for one) used to open as an empty CP/M disc. Now (a) an
   empty reading whose directory is one repeated byte is dropped if the rest of the disc (outside that format's
   boot tracks; data before an `offset` counts) has 4 or more non-blank 128-byte records - formatting writes every
   track, so a fresh disc has none; and (b) `foreignFilesystem()` recognises Acorn DFS catalogues, ADFS old map
   (Hugo/Nick at 0x201 and 0x6FB) and D/E, and FAT (BPB, or a media byte + FF FF at 0 or 512, as on DOS 1.x and
   Acorn DOS Plus 800K): with no CP/M files that means "not CP/M" (pointing at Acorn Disk Wrangler); with files,
   the reading is shown but read-only until confirmed. A remembered (confirmed) format is exempt from both.
   On top of this sits DiskWranglerCore's detection by tiers (`src/cpmvolume.cpp`, `Cpm::verdict`): the best reading
   is one candidate (`Certain` at high confidence or once confirmed, `Likely` with CP/M files, else `Possible`), and
   `foreignFilesystem()` (as `Detect::otherFilesystem`) another, `Likely` and owned by Acorn Disk Wrangler. A disc
   that is only Acorn's is opened in Acorn Disk Wrangler, with a message (or, if it isn't installed, the message
   above with a link to it); one that reads as CP/M with files and also looks like Acorn's is asked about.
7. Detection is there to give the best guess at a definition when there is nothing else to go by (owner, 27 Dec 2026). So a reading that isn't a known
   format, the user's choice or the disc's own description (`Candidate::guessed`), or whose format is only a suggestion (`Format::untried`), is never more than `medium`, and says so.
   Otherwise: `high` if nothing with a different file listing has the same score, unless the disc speaks against it or its files don't follow its directory; `medium` if a known
   format with a different layout lists the same files as well; `low` for empty directories, and for a disc with a sector
   missing from every track (7a). `safeToWrite` per rule 6 in [AGENTS.md](../AGENTS.md).
7a. A sector missing from every track (`sectorsMissingEverywhere`): the IDs of all the data tracks together skip a number
   (1, 2, 4 ... 9), the disc has most of the numbers, and filling the gap gives a known format's sector count, size and
   cylinders. The sectors after the gap are then taken for the ones before, so a layout found by searching can list every file
   and read them scrambled. Real example: a Research Machines disc (`RD0031`, sector 3 missing from every data track) read as 8 x 512, skew 4,
   "high". Now `low`, read-only until a format is confirmed, and the reason names the sector. The scores don't change. It is
   the only one of our 529 test images this applies to.
7b. Sectors that aren't the format's (`Cpm::numberingsWithin`; what they are: [disc-formats.md](disc-formats.md)). When the tracks hold more
   sectors than any known format has, the stages above run again without the extra ones, for each known format's numbering that most
   tracks have whole and that takes in most of a track. Nothing says beforehand which reading is right: the files' contents do, as for any
   other rival. No number is special (0 is a real sector on Acorn, Torch, Kaypro and Einstein discs). The physical description names what was left out.

7c. Whether the files read on (`scoreSeams`, `JoinModel`; an addition to the checks above). A wrong skew, sector size or side order can list every file and give each
   piece of its text as text, but in the wrong order: a raw `rm-sd` disc read as 8 x 256 was "high" like that. So the last byte before each join is compared with
   the first after it, in three places: from sector to sector, at the 128-byte records inside a sector, and from track to track. A layout can have some right and
   not the others (a wrong side order only shows between tracks), so the worst counts. `JoinModel` learns which byte follows which on this disc, from the
   insides of its records, which no layout changes; nothing is learnt beforehand. `readsOn` gives a scale from 0, no better than the same pieces in any order, to 1,
   as well as neighbouring bytes inside a record. It says nothing unless half the scale is more than chance explains (three standard deviations), so not for
   compressed files, nor for a few joins; nor unless some order of the same pieces could reach that half (two joins can only give about 0: `rm-dd`, padded, with one file on it).
   - None of a reading's files looks right when another, that does at least as well on everything else, is better by over half the scale. A guess nearer 0 than 1 needs only that some
     reading here is nearer 1. A known format has the benefit of the doubt, and is judged by the better of sectors and tracks, not the worst of the three: 10 of 463 readings known to be
     right are below 0.5, as some files are records with nothing to do with each other.
   - It is asked of the layout, not of each file: with 512-byte sectors 96% of files have too few joins in their first 8K to say, and a file with every other 4K from the wrong side
     passes, one bad join among many good ones.
   - A guess nearer 0 than 1 (`scrambled()`), with none better, has confidence `low`.
   - Measured (27 Dec 2026): 453 of those 463 are above 0.5, most from 0.7 to 1; wrong orders gather about 0. Each of the three places was switched off in turn over 1,399
     images: the sectors matter most, the other two settle a few discs each. Tried and dropped: the raw sums, which can't be compared (a wrong reading may
     take a file's blocks from data with more pattern in it), and a fixed limit at 0.5.
   - `detecttest -v` prints it for each reading.

## Sides formatted differently
Where most of side 0's tracks have another number or size of sectors than most of side 1's (`Cpm::sidesApart`), the disc is two that have nothing to do with each other: one released for two machines, or
CP/M on one side and what a PC or a BBC Micro left on the other. "Take the stuff we understand and leave the stuff we don't" (owner, 28 Dec 2026). `detect()` then looks at each side as a one-sided disc
(`detectApart`, `Container::oneSide`), with no rules of its own. A side is taken when it has files and isn't `low`; if neither is, the disc is looked at whole as any other. `Candidate::perSide` has the format
of each side taken, with its side in `Format::fixedHead`; two are two volumes, `side0` and `side1`. `why` says what is done with the other side. A format named or chosen by hand goes on the side it fits.
Such a disc is saved as it is (`saveDiscAs`), never laid out afresh from a format, which would lose the other side; so it can't be made a raw image, whose tracks must follow one pattern. A raw file can't say
that its sides differ, so none of this is for one. Found by comparing with HxC Floppy Emulator: `M$BASIC.IMD`, `RMCPM14B.IMD`, `RMCPM56K.IMD`, `WORDSTAR.IMD` (Research Machines single density, with old double-density
tracks on side 1) and `UNKNOWN.IMD` (`rm-sd` and `rm-dd`) weren't recognised at all. Golden case `68-sides-formatted-differently`.

## A format named or chosen by hand
`Detect::evaluateChosen` (`cpmdw --format`, and Try these settings in the format window) reads a raw image in each way its size allows for that format - the
layouts step 1 tries for a known one: cylinder by cylinder or side after side, track 0 at its own size or padded - and keeps the best. Before, only the first was
tried, so an Acorn Z80 disc kept side after side listed nonsense when its own format was named. `cpmdw` opens a disc read-only when what the named format takes for
the directory is mostly nonsense (`readsAsNonsense`, step 5's test).

A definition that says nothing of a track 0 of another shape is taken at its word, so naming one can read a raw image wrongly that detection reads right. Six of ours: cpmtools' `zena` and
`heassdd8`, whose definitions have every track alike, on discs with a first track of 26 x 128. Detection tries the common short first tracks (`addShortTrack0Layouts`) as well. Real `heassdd8` discs come
both ways, so the definition isn't wrong, and cpmtools' file is kept as it is. (An ImageDisk or TeleDisk image gives its tracks' shapes, so the question doesn't arise.)

## Raw images: one row for readings that are the same
Readings of a raw image that reach the same bytes in the same order - 32 x 128 on one side, 16 x 256 on two,
8 x 512 - score the same, so `detect()` breaks the tie by `plausibleGeometry` (35/40/77/80 cylinders a side, common
sector layouts; worth under a point) and shows one row, listing the others in its evidence (`readingSignature`).

## Definitions worked out from discs
The last part of `src/resources/builtin-diskdefs` is formats worked out from discs of over 20 systems in Don Maslin's archive (27 Dec 2026), not from their makers' documents.
A layout went in only if:
- its files read on (7c), and no other layout did as well;
- another side order would change some file's bytes on at least one disc, so the files themselves settle it;
- a file's block follows the directory at once on at least one disc, which settles the directory's size (a DPB may still give fewer entries than fill its blocks);
- the disc's own comment, or its files, name the system.

A new definition mustn't make a known one doubtful, either: two that read a disc's files alike and differ in where new ones would go make each other a rival, and the disc
read-only. So the Magic and Zorba (Visual 1050's layout, `v1050`, but for the directory's size), the Dimension 68000 (the same, in a raw image) and the Bondwells
(cpmtools' `bw12` and `bw14` say 64 entries, the discs keep room for 128) were left out.

Left as guesses for want of proof: the Epson TF-20 (its discs disagree), the Actrix, Teletek and Magnum
(directory size), and one-off discs. `existing yes` keeps a format from being offered for new discs, where the real ones have system tracks
a definition can't describe (now only `atr8000-ds`: two sizes of sector on one track).

The files can't settle how many cylinders there are when the sides go one after the other and the disc isn't full: `superbrain-qd` said 40 a side until v1.14.1, and
has 35. Every file was listed and those on side 1 were wrong. The signs were files in blank space at the end of side 0, and data at the start of side 1 that no file had.

The last eleven are from discs in Dave Dunfield's archive, Bitsavers and Datamuseum.dk (30 Dec 2026). Two things were added to the rules. A layout is worked out only from images that record the disc's own tracks and
sectors (ImageDisk, TeleDisk, DSK), never from raw ones, whose tracks somebody may have rearranged (owner): so CP/M-8000 for the Olivetti M20, of which we have only raw images, stays a guess. (A raw image can still bear out a
definition that comes from somewhere else and has a skew of its own.) And where the search finds no layout whose files read on, as its skews are all even steps, the order of the sectors can be had from the text on
the disc: `design/test-scripts/22disk/follow.py` counts which sector's end runs on into which one's start. That gave the Christian Rovsing CR7's, which goes in pairs, and is the same on every disc of it.

## Definitions from the 22DISK list
`src/resources/22disk-diskdefs` has 242 layouts from Larry Kraemer's list (THIRD-PARTY-NOTICES.md) of 582 definitions; 155 of those are layouts we had already, and many are the same as each
other. A definition went in if nothing speaks against it:
- it agrees with itself: its DPB with its tracks (a last block one too high is let pass, as many real DPBs have it), its directory with AL0, its title with its sides, density and sectors, its
  sector order with its own pattern, and with the cpmtools version beside it in the list; or a real disc of the machine reads with it in spite of that;
- no real disc of the machine reads better with another layout: the discs are the evidence, not the list. SuperBrain, Spectravideo, RC702 and ITT 3030 discs have their sides in another order than the
  list's `ORDER CYLINDERS`, so the others with that order and no disc to settle it were left out.

Often the list's DSM doesn't fit its cylinders, but fits another usual number of them exactly: then it is the cylinders that are wrong. Where a second source says so too (the entry's own title, FluxEngine, the Sharp Users Club),
the number was put right, and the `source` line says so; `22DISK`'s Microbee entry then came out as the format we had already. Those that rest on the arithmetic alone were left out.

43 of them read real discs of their machines at least as well as any other layout does. The other 199 have `untried yes`. Nothing here can say which of those are right. They are suggestions (owner, 30 Dec 2026): `Candidate::guessed()` counts them with the layouts worked out from the disc, so never more than
`medium`, and read-only until confirmed; for an empty directory, which reads the same with any layout, one is only listed for the user to choose, never taken; and no new discs are made of them.

**ALIEN.COM's tables** (THIRD-PARTY-NOTICES.md) have 81 formats. 11 don't agree with themselves, 46 are the same as ones we had, and some differ from a known one that real discs bear out (`KAYPRO-2`, `ZORBA`, `RAINBOW`) or only in the last block's number. The other 17
are at the end of `builtin-diskdefs`: the Pertec PCC-2000's reads a disc of that machine, and 16 are suggestions as above. Its table for the Nabu PC is the layout worked out here from the discs.

What a disc says for or against a format counts the first track of both sides, where the format gives them shapes of their own (`scoreKnownFormat`): the RC702 and Research Machines' discs have the same one on side 0 only.

Where two known formats read a disc equally well, the one better vouched for is taken, and isn't doubted for the other (`Format::standing`, `ranksBefore`, `findRivals`): this program's, cpmtools' or
the user's, then the list's that read real discs, then the suggestions (`untried yes`), whoever's they are. Otherwise the discs of every format that differs from a listed one only in, say, how many blocks the DPB gives would open read-only. It
goes by what stands behind the definition, never by machine. A listed format that reads more of the files, or another directory as well, counts like any other. In the same way a format that covers all of
the disc's cylinders isn't doubted for one that has fewer (`Candidate::cylindersOver`), as Megatel's 35 on a disc of 40.

## The figures in the README
Measured on 27 Dec 2026 with the detection of v1.13.0. `cpmdw info` was run on 1,399 images; those with the same bytes, or the same bytes once made raw, count once: 1,105.
The systems are counted by the format each disc opened with, and by the archive's folder where several makers share one. None of it says that a known format is the right one:
the raw copies do that, as every file must match, byte for byte, the file read from the image whose layout is recorded. They start from discs read with high confidence as
a known format, so they test working the layout out from bytes alone, not whether a new system is known. Only layouts a raw file can hold are in it. v1.12.1 on the
same discs: 694 known, 169 guesses, 129 of them called high; of the raw copies with the sides in turn 446 right and 6 wrong but sure, and side after side 62 and 30.
Discs with few files are the hardest: 407 new raw discs, of 32 formats with one to three text files on each, gave the right files 389 times and were never wrong but sure
(v1.12.1: 337, and 30 wrong but sure); none that v1.12.1 read right is now wrong.

Measured again on 28 Dec 2026, after issue #13 (`info-compare.py`, `raw-copies.py`, `few-files.py`): no disc image reads differently. Raw copies with the sides in turn,
453 of 453 right, as before; side after side, 111 of 112 (v1.13.0: 67). The other is a Sage disc (`cpm68k0a`): a wrong layout has more points for its directory than
the right one, though 8 of its 24 files start in blank space. New discs with few files kept side after side: 133 of 143 right (33), 2 wrong but sure, as before.

And after issue #12 (`system-tracks.py` too), with the discs that can now be kept as raw images: sides in turn 476 of 477 right, side after side 136 of 139. The new
misses are two NEC APC discs, `tdos-src` and `cpm86utl`: a wrong side order has about 4 points more of 600, which the sector numbers outweigh on the TeleDisk file.
Of the 1,197 images only two read differently: a raw Sharp SDS400 disc is now known, and a Cromemco one (`itc-cpm.dsk`) is a guess; neither was read before.
In the README's first table two pairs count once now, as they are the same disc made raw: `sds400` as ImageDisk and raw, and `gifcdos1` and `gifcdos2`.

And when the layouts came to be judged by how many files look right (28 Dec 2026). Every raw copy is right, in turn 477 of 477, side after side 139 of 139, none of them by a rule for it: the four that were
misread (`tdos-src` twice, `cpm86utl`, `cpm68k0a`) had wrong layouts that earned points for text, or for the directory. New discs with few files: 389 of 407 and 132 of 143, as before, more of them sure.
Of the 1,197 images, 19 are surer: one or two odd files (a `READ.ME` that isn't plain text) no longer cast doubt on the whole. `osv-sc2.td0`, a guess and wrong until now, is `osborne4`. Less sure: `cpm68k0a.td0`, half of
whose files have sectors never written. `cpmpm816.td0` is a guess, as its files begin after 256 directory entries and `osborne-8dd` has 128; many of its programs look wrong either way.
A raw copy of `PAINT.IMD` is medium: `atr8000-ss` fits it too, and nothing in its programs says which.

**Against another program** (HxC Floppy Emulator v2.22.2.2, git `d9e4f9e`, whose CP/M probe shares no code with this one): on the 1,197 images the files are the same on 472 discs and differ on 54. Judged by
whether programs begin like programs and text is text, 39 of those are right here, 2 there (one a damaged disc, the other `osv-sc2`, which showed that a file of nothing but E5 was taken for one that looks right), and 13 can't be told.
It also read three discs this program didn't, whose sides are formatted differently: they are read now (see "Sides formatted differently"), and two more
that neither read: five discs more in the README's figures, four of them known.

With 35 cylinders a side for the SuperBrain (v1.14.1), 11 discs of the 1,197 read differently, all SuperBrain or CompuStar: four guesses are known now. High confidence
says a known format reads the disc, not that the format itself is right, so all 755 distinct discs read so were looked through for files with blank space in
them, and no other format had them where one side ends.

Measured again on 30 Dec 2026, with the 22DISK list's formats, ALIEN.COM's and those worked out here: 1,823 distinct images (many of them new: the archives named above), 1,154 read with a known format, 58 guesses or suggestions, 611 not read. The
README's tables are these. Of the 1,901 images counted by their bytes alone, 1,171 are known with high confidence (v1.15.0: 959), and none is known less well. Raw copies: 487 of 487 in turn, 143 of 143 side after side; new discs with few files
as before. `raw-copies.py` calls five copies worse, all CompuPro or Sol-20 discs: it takes the old program's files for the truth, and those were wrong. cpmtools' `zena` has EXM 1 where these discs have an entry for each 16K (EXM 0, `22disk-comb`),
so files over 16K came out with zeros and pieces out of place, at high confidence.

Since then such files are named, without a change to the reading or its confidence: in `cpmdw info` and `check`, Check disc and Disc information, and under the file when it is viewed
(`Cpm::neverWrittenIn`: a whole sector, or the first record, all E5; not past a text's ^Z). Of 756 distinct discs called high, 68 have some (29 Dec 2026): 54 one file, 10 two, 4 more. Most are `.COM` files.

## Real-disc results
Found correctly on real discs: Osborne SD (osb1sssd, skew 2, including rotated tracks) and DD, Osborne 8"
mixed-density (FM boot track + 8x1024 MFM, skew 3, found by search), Kaypro 4 TeleDisk (kpiv), Zorba CP/M-86
TeleDisk (search), Heathkit H8D (search), z80pack 8" and 4MB hard discs; MS-DOS and UCSD p-System discs are
correctly not read as CP/M (an MS-DOS boot sector gets a hint pointing at Acorn Disk Wrangler).
The tests and the real images are in [testing.md](testing.md).
