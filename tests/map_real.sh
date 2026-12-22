#!/bin/bash
# CP/M Disk Wrangler - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
# map_real.sh <cpmdw> <work dir> <image>... : the disc map and Clear unused space on real discs (series map-cpm).
# For each CP/M disc (a Torch CP/N disc is told by its format): `cpmdw map --json` against the independent readers
# (cpm_map_check.py for a raw disc whose sides alternate or that has one; torch_check.py --map for Torch CP/N), then
# `cpmdw wipe` on a copy (as detection opens it; the format named where detection can't confirm it, so such a disc
# is cleared too): the independent check of
# what changed, cpmtools' fsck.cpm and every file read by cpmls / cpmcp the same before and after (raw discs cpmtools
# can read), the map afterwards with no old data and no deleted file in free space. The images are never changed.
# Ends "map_real: N discs ..." and exits 1 on any FAIL line.
tool=$1; work=$2; shift 2
here=$(cd "$(dirname "$0")" && pwd)
fail=0; n=0; indep=0; ct=0; torch=0; skipped=0
rm -rf "$work"; mkdir -p "$work"
for img in "$@"; do
  t="$work/$n"; mkdir -p "$t"; n=$((n + 1))
  name=$(basename "$img")
  "$tool" info "$img" --json > "$t/info.json" 2>/dev/null || { echo "$name: not read as a CP/M disc, skipped"; skipped=$((skipped + 1)); continue; }
  python3 -I - "$t" <<'PY' || { echo "FAIL $name: no format in info"; fail=1; continue; }
import json, sys
t = sys.argv[1]
a = json.load(open(t + '/info.json'))['result']['app']
open(t + '/diskdef', 'w').write(a['format']['diskdef'] + '\n')
open(t + '/name', 'w').write(a['format']['name'])
open(t + '/raw', 'w').write('yes' if a['physical'].startswith('raw') else 'no')
open(t + '/how', 'w').write('detected' if a['safeToWrite'] else 'library' if a['fromLibrary'] else 'own')
PY
  fmt=$(cat "$t/name"); raw=$(cat "$t/raw")
  # the format is named only where detection can't confirm it (naming it reads a raw file with the format's own
  # layout, not as detection found it stored: Acorn Z80 and Research Machines discs side after side); a layout not in
  # the library is given as a diskdefs file of its own
  case $(cat "$t/how") in
    detected) fa=() ;;
    library) fa=(--format="$fmt") ;;
    own) sed "s/^diskdef .*/diskdef maptest/" "$t/diskdef" > "$t/own.diskdefs"; fa=(--diskdefs="$t/own.diskdefs" --format=maptest) ;;
  esac
  ext=${name##*.}; before="$t/before.$ext"; after="$t/after.$ext"
  cp "$img" "$before"; cp "$img" "$after"
  "$tool" map "$before" "${fa[@]}" --tracks --json > "$t/map.json" || { echo "FAIL $name: map"; fail=1; continue; }
  "$tool" wipe "$after" "${fa[@]}" --json > "$t/wipe.json" || { echo "FAIL $name: wipe: $(head -c 300 "$t/wipe.json")"; fail=1; continue; }
  "$tool" map "$after" "${fa[@]}" --tracks --json > "$t/map2.json"
  left=$(python3 -I -c "import json, sys; r = json.load(open(sys.argv[1]))['result']; print(sum(t['use'].count('o') + t['use'].count('x') for t in r['tracks']))" "$t/map2.json")
  [ "$left" = 0 ] || { echo "FAIL $name: $left sectors still old data or a deleted file's after clearing"; fail=1; }
  said=$(python3 -I -c "import json, sys; r = json.load(open(sys.argv[1]))['result']; print(r['sectors'], 'sectors filled,', r['entries'], 'deleted entries erased')" "$t/wipe.json")
  if grep -q torchcpn "$t/diskdef"; then
    python3 -I "$here/torch_check.py" "$before" "$t/a" --map "$t/map.json" > "$t/tc1" || { echo "FAIL $name: torch_check.py --map: $(grep -v '^note' "$t/tc1" | head -3)"; fail=1; continue; }
    python3 -I "$here/torch_check.py" "$after" "$t/b" > "$t/tc2" || { echo "FAIL $name: torch_check.py after clearing: $(head -3 "$t/tc2")"; fail=1; continue; }
    diff -r "$t/a" "$t/b" > /dev/null || { echo "FAIL $name: files differ after clearing"; fail=1; continue; }
    torch=$((torch + 1))
    echo "$name (torch-cpn): map as torch_check.py reads it ($(grep '^map:' "$t/tc1" | cut -d' ' -f2-)); cleared: $said; files the same"
    continue
  fi
  how=""
  if [ "$raw" = yes ]; then
    python3 -I "$here/cpm_map_check.py" map "$before" "$t/map.json" "$t/diskdef" > "$t/c1"; r=$?
    if [ $r = 0 ]; then
      python3 -I "$here/cpm_map_check.py" wipe "$before" "$after" "$t/map.json" "$t/diskdef" E5 > "$t/c2" || { echo "FAIL $name: $(tail -3 "$t/c2")"; fail=1; continue; }
      indep=$((indep + 1)); how="the independent reader agrees on every sector and on what clearing changed"
    elif [ $r = 1 ]; then echo "FAIL $name: $(tail -4 "$t/c1")"; fail=1; continue
    else how="($(cat "$t/c1"))"; fi
    # an Acorn Z80 disc: the independent Acorn Z80 reader, every file the same before and after. cpmtools reads the
    # file as its sides interleaved, so it is left out where they are stored side after side (cpm2-7.dsd)
    if [ "$fmt" = acorn-z80 ]; then
      rm -rf "$t/z1" "$t/z2"; mkdir -p "$t/z1" "$t/z2"
      st=$(python3 -I "$here/acornz80_check.py" "$before" "$t/z1" | head -1); python3 -I "$here/acornz80_check.py" "$after" "$t/z2" > /dev/null
      diff -r "$t/z1" "$t/z2" > /dev/null && [ -n "$(ls "$t/z1")" ] || { echo "FAIL $name: acornz80_check.py reads other files after clearing"; fail=1; continue; }
      how="$how; acornz80_check.py: $(ls "$t/z1" | wc -l) files the same (${st#stored: })"
      az=$((az + 1))
      [ "$st" = "stored: side after side" ] && { echo "$name ($fmt): cleared: $said; $how"; continue; }
    fi
    # cpmtools, with the disc's own definition: fsck clean after if it was before; every file the same
    cp "$t/diskdef" "$t/diskdefs"
    # (in a shell of its own: fsck.cpm aborts on hd-tools.dsk as it is, which would print "Aborted" here)
    if bash -c 'cd "$1" && fsck.cpm -f "$2" -n "$3" > fsck1 2>&1' fsck "$t" "$fmt" "$before" 2>/dev/null; then
      (cd "$t" && fsck.cpm -f "$fmt" -n "$after" > fsck2 2>&1) || { echo "FAIL $name: fsck.cpm after clearing: $(tail -2 "$t/fsck2")"; fail=1; continue; }
      d=0; k=0
      # listed once, with no pattern: a "N:" line before each user's files. (Asked for a user with no files, cpmls
      # 2.23 aborts, and the system's crash handler takes a second over each.)
      u=0
      for f in $(cd "$t" && cpmls -f "$fmt" "$before" 2>/dev/null); do
        case $f in *:) u=${f%:}; continue ;; esac
        k=$((k + 1))
        # the same before and after, whatever cpmtools makes of it (it can't read some files: "Bad parameter")
        (cd "$t" && rm -f x1 x2; cpmcp -f "$fmt" "$before" "$u:$f" x1 2>/dev/null; r1=$?; cpmcp -f "$fmt" "$after" "$u:$f" x2 2>/dev/null; r2=$?
         [ $r1 = $r2 ] && cmp -s x1 x2) || { echo "FAIL $name: $u:$f differs (cpmtools)"; d=1; }
      done
      [ $d = 0 ] || { fail=1; continue; }
      ct=$((ct + 1)); how="$how; cpmtools: fsck clean, $k files the same"
    else how="$how; cpmtools: fsck.cpm fails on the disc as it is (not compared)"
    fi
  fi
  echo "$name ($fmt): cleared: $said; $how"
done
echo "map_real: $n discs ($skipped not CP/M); $indep checked by cpm_map_check.py, $ct by cpmtools, $torch Torch CP/N by torch_check.py, ${az:-0} Acorn Z80 by acornz80_check.py"
exit $fail
