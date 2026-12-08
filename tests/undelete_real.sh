#!/bin/bash
# CP/M Disk Wrangler - Copyright (C) 2026 Daniel Jameson - GPL v3 or later
# undelete_real.sh <cpmdw> <work dir> [<real images dir>] : undelete against real systems (series undelete).
#
# CP/M: for formats of several kinds (2.2 and 3, 1K and 2K blocks, 8- and 16-bit pointers, boot tracks), cpmtools
# makes the disc, copies files in (one record, several extents, other users) and deletes some with its own cpmrm.
# Then `cpmdw ls --deleted` must list what the independent reader (cpm_map_check.py deleted) lists, `cpmdw undelete`
# restores each (a user number and a new name given), cpm_map_check.py undelete checks what changed and that the
# file reads as the original, cpmtools reads it back the same (cpmcp) and fsck.cpm finds the disc clean. A file
# whose blocks cpmtools has used again must be refused, naming them, with the image unchanged.
#
# Torch CP/N (given the real images): WordStar.dsd's deleted files, whose contents are known (Microsoft's M80 and
# L80 3.44, CREF80, the TEN.MAC source): the four with one candidate each restored and checked by torch_check.py
# --undeleted (only the directory and map changed, the index sector the only one that fits, the map exact), LIB.COM
# and LIB80.COM refused. SIG0.dsd's SHOW.C, whose index sector is gone, refused.
# Ends "undelete_real: ..." and exits 1 on any FAIL line.
tool=$1; work=$2; real=$3
here=$(cd "$(dirname "$0")" && pwd)
fail=0; n=0
rm -rf "$work"; mkdir -p "$work"
python3 -I -c "
import os, sys
w = sys.argv[1]
def put(name, n, seed):
    open(os.path.join(w, name), 'wb').write(bytes((i * 7 + seed) & 255 for i in range(n)))
put('one.txt', 100, 1); put('big.bin', 70000, 2); put('mid.dat', 17000, 3); put('keep.com', 3000, 4); put('u5.txt', 2500, 5)
put('taker.bin', 3000, 6)" "$work"
size_of() {     # the full image size of a cpmtools format, from its diskdef
  python3 -I - "$1" <<'PY'
import sys
d, cur = {}, None
for line in open('/etc/cpmtools/diskdefs'):
    w = line.split()
    if not w: continue
    if w[0] == 'diskdef': cur = w[1] == sys.argv[1]
    elif cur and len(w) >= 2: d[w[0]] = w[1]
print(int(d['seclen']) * int(d['sectrk']) * int(d['tracks']))
PY
}
for fmt in ibm-3740 kpii pcw p112 cpcdata; do
  t="$work/$fmt"; mkdir -p "$t"; img="$t/d.img"
  mkfs.cpm -f "$fmt" "$img" > /dev/null || { echo "FAIL $fmt: mkfs.cpm"; fail=1; continue; }
  truncate -s "$(size_of "$fmt")" "$img"          # our save writes the whole disc; cpmtools leaves it short
  (cd "$work" && cpmcp -f "$fmt" "$img" one.txt big.bin mid.dat keep.com 0: && cpmcp -f "$fmt" "$img" u5.txt 5:) || { echo "FAIL $fmt: cpmcp"; fail=1; continue; }
  cpmrm -f "$fmt" "$img" 0:one.txt 0:big.bin 0:mid.dat 5:u5.txt || { echo "FAIL $fmt: cpmrm"; fail=1; continue; }
  F=(--format="$fmt")
  "$tool" info "$img" "${F[@]}" --json | python3 -I -c "import json, sys; print(json.load(sys.stdin)['result']['app']['format']['diskdef'])" > "$t/dd"
  python3 -I "$here/cpm_map_check.py" deleted "$img" "$t/dd" | sort > "$t/want"
  "$tool" ls "$img" "${F[@]}" --deleted --json | python3 -I -c "
import json, sys
for e in json.load(sys.stdin)['result']['entries']: print(e['name'], 'yes' if e['restorable'] else 'no')" | sort > "$t/got"
  diff -q "$t/want" "$t/got" > /dev/null || { echo "FAIL $fmt: ls --deleted lists $(tr '\n' ' ' < "$t/got"), the reader $(tr '\n' ' ' < "$t/want")"; fail=1; continue; }
  ok=1
  # name user new-name original
  for spec in "ONE.TXT 0 ONE.TXT one.txt" "BIG.BIN 3 BIGGER.BIN big.bin" "MID.DAT 0 MID.DAT mid.dat" "U5.TXT 5 U5.TXT u5.txt"; do
    set -- $spec
    cp "$img" "$t/before.img"
    "$tool" undelete "$img" "${F[@]}" "$1" --user="$2" --as="$3" > "$t/out" 2>&1 || { echo "FAIL $fmt: undelete $1: $(cat "$t/out")"; ok=0; break; }
    python3 -I "$here/cpm_map_check.py" undelete "$t/before.img" "$img" "$t/dd" "$1" "$2" "$3" "$work/$4" > "$t/chk" || { echo "FAIL $fmt: $1: $(head -3 "$t/chk")"; ok=0; break; }
    lower=$(echo "$3" | tr A-Z a-z)
    rm -f "$t/back"; cpmcp -f "$fmt" "$img" "$2:$lower" "$t/back" 2>/dev/null
    # cpmtools gives back the whole last record on a 2.2 disc (no byte count), the exact bytes on CP/M 3
    python3 -I -c "
import sys
a, b = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
sys.exit(0 if b[:len(a)] == a and len(b) == len(a) + (-len(a)) % 128 * (len(b) != len(a)) else 1)" "$work/$4" "$t/back" || { echo "FAIL $fmt: cpmtools reads $2:$lower differently"; ok=0; break; }
    fsck.cpm -f "$fmt" -n "$img" > "$t/fsck" 2>&1 || { echo "FAIL $fmt: fsck.cpm after undeleting $1: $(tail -2 "$t/fsck")"; ok=0; break; }
  done
  [ $ok = 1 ] || { fail=1; continue; }
  # space used again: cpmrm KEEP.COM, then a new file takes its blocks (and a slot before its entry)
  cpmrm -f "$fmt" "$img" 0:keep.com && cpmrm -f "$fmt" "$img" 0:one.txt && (cd "$work" && cpmcp -f "$fmt" "$img" taker.bin 0:)
  cp "$img" "$t/before.img"
  "$tool" undelete "$img" "${F[@]}" KEEP.COM --user=0 > "$t/out" 2>&1; r=$?
  if [ $r != 1 ] || ! grep -q "now part of 0:TAKER.BIN" "$t/out" || ! cmp -s "$img" "$t/before.img"; then
    echo "FAIL $fmt: KEEP.COM, its blocks used again: exit $r, $(cat "$t/out")"; fail=1; continue
  fi
  n=$((n + 1))
  echo "$fmt: 4 files deleted by cpmrm undeleted (3 users, up to $(($(stat -c %s "$work/big.bin") / 16384 + 1)) extents): the independent reader and cpmtools read them as the originals, fsck clean; one whose blocks cpmtools reused refused: $(sed 's/^cpmdw: //' "$t/out")"
done
torch=0
if [ -n "$real" ] && [ -f "$real/torch/wordstar.dsd" ]; then
  t="$work/wordstar"; mkdir -p "$t"; cp "$real/torch/wordstar.dsd" "$t/ws.dsd"
  for f in CREF80.COM L80.COM M80.COM TEN.MAC; do
    "$tool" undelete "$t/ws.dsd" "20:$f" > "$t/out" 2>&1 || { echo "FAIL wordstar.dsd: undelete 20:$f: $(cat "$t/out")"; fail=1; }
  done
  for f in LIB.COM LIB80.COM; do
    "$tool" undelete "$t/ws.dsd" "20:$f" > "$t/out" 2>&1; r=$?
    [ $r = 1 ] && grep -q "can't be told" "$t/out" || { echo "FAIL wordstar.dsd: 20:$f not refused as two candidates: exit $r, $(cat "$t/out")"; fail=1; }
  done
  python3 -I "$here/torch_check.py" "$t/ws.dsd" "$t/out.d" --undeleted "$real/torch/wordstar.dsd" > "$t/chk" || { echo "FAIL wordstar.dsd: torch_check.py --undeleted: $(grep -v '^note' "$t/chk" | head -4)"; fail=1; }
  # the known contents
  strings -n 8 "$t/out.d/20/m80.com" | grep -q "MACRO-80 3.44" && strings -n 8 "$t/out.d/20/l80.com" | grep -q "Link-80  3.44" &&
    grep -q "END	BEG" "$t/out.d/20/ten.mac" || { echo "FAIL wordstar.dsd: the restored files are not M80 3.44, L80 3.44 and TEN.MAC"; fail=1; }
  "$tool" check "$t/ws.dsd" > /dev/null 2>&1 || { echo "FAIL wordstar.dsd: cpmdw check after undeleting"; fail=1; }
  [ $fail = 0 ] && { torch=1; echo "wordstar.dsd (torch-cpn): $(grep -c '^undeleted:' "$t/chk") undeleted as torch_check.py expects (M80 3.44, L80 3.44, CREF80, TEN.MAC); LIB.COM and LIB80.COM refused"; }
  cp "$real/torch/SIG0.dsd" "$t/sig0.dsd"
  "$tool" undelete "$t/sig0.dsd" 0:SHOW.C > "$t/out" 2>&1; r=$?
  [ $r = 1 ] && cmp -s "$t/sig0.dsd" "$real/torch/SIG0.dsd" || { echo "FAIL SIG0.dsd: SHOW.C not refused: exit $r"; fail=1; }
fi
echo "undelete_real: $n CP/M formats against cpmtools, $torch Torch CP/N disc"
exit $fail
