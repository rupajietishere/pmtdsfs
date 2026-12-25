#!/bin/sh
set -eu
BIN=${BIN:-./build/pmtdsctl}
ROOT=$(mktemp -d)
trap 'rm -rf "$ROOT"' EXIT

printf 'ABCDEFGHIJKLMNOPQRSTUVWXYZ' > "$ROOT/in.txt"
$BIN "$ROOT/cl" setstripe a.txt 4 2 >/dev/null
$BIN "$ROOT/cl" write a.txt "$ROOT/in.txt" >/dev/null
$BIN "$ROOT/cl" read a.txt "$ROOT/out.txt" >/dev/null
cmp "$ROOT/in.txt" "$ROOT/out.txt"

printf 'HELLO' > "$ROOT/in2.txt"
$BIN "$ROOT/cl" write a.txt "$ROOT/in2.txt" >/dev/null
$BIN "$ROOT/cl" read a.txt "$ROOT/out2.txt" >/dev/null
cmp "$ROOT/in2.txt" "$ROOT/out2.txt"

$BIN "$ROOT/cl" setstripe hole.txt 4 2 >/dev/null
printf 'XYZ' > "$ROOT/xyz.txt"
$BIN "$ROOT/cl" pwrite hole.txt "$ROOT/xyz.txt" 10 >/dev/null
$BIN "$ROOT/cl" read hole.txt "$ROOT/hole.out" >/dev/null
printf '\0\0\0\0\0\0\0\0\0\0XYZ' > "$ROOT/hole.exp"
cmp "$ROOT/hole.exp" "$ROOT/hole.out"

head -c 10485763 /dev/urandom > "$ROOT/big.bin"
$BIN "$ROOT/cl" setstripe big.bin 1048576 4 >/dev/null
$BIN "$ROOT/cl" write big.bin "$ROOT/big.bin" >/dev/null
$BIN "$ROOT/cl" read big.bin "$ROOT/big.out" >/dev/null
cmp "$ROOT/big.bin" "$ROOT/big.out"

$BIN "$ROOT/cl" pread hole.txt "$ROOT/pr.out" 10 3 >/dev/null
printf 'XYZ' > "$ROOT/pr.exp"
cmp "$ROOT/pr.exp" "$ROOT/pr.out"
$BIN "$ROOT/cl" pread hole.txt "$ROOT/pr2.out" 100 >/dev/null
test ! -s "$ROOT/pr2.out"

$BIN "$ROOT/cl" rm a.txt >/dev/null
$BIN "$ROOT/cl" ls | grep -q 'hole.txt'
if $BIN "$ROOT/cl" ls | grep -q 'a.txt'; then echo "rm failed"; exit 1; fi

printf 'DATA' > "$ROOT/d.txt"
$BIN "$ROOT/cl2" setstripe f.txt 4 1 >/dev/null
$BIN "$ROOT/cl2" write f.txt "$ROOT/d.txt" >/dev/null
OBJ=$(echo "$ROOT"/cl2/ost*/obj_*)
mv "$OBJ" "$ROOT/saved_obj"
if $BIN "$ROOT/cl2" read f.txt "$ROOT/f.out" 2>/dev/null; then
    echo "read should fail with missing OST object"; exit 1
fi
mv "$ROOT/saved_obj" "$OBJ"

$BIN "$ROOT/cl" setstripe sparse.txt 4 2 >/dev/null
printf 'XYZ' > "$ROOT/xyz.txt"
$BIN "$ROOT/cl" pwrite sparse.txt "$ROOT/xyz.txt" 10 >/dev/null
$BIN "$ROOT/cl" read sparse.txt "$ROOT/sp.out" >/dev/null
printf '\0\0\0\0\0\0\0\0\0\0XYZ' > "$ROOT/sp.exp"
cmp "$ROOT/sp.exp" "$ROOT/sp.out"

$BIN "$ROOT/cl" truncate sparse.txt 5 >/dev/null
$BIN "$ROOT/cl" read sparse.txt "$ROOT/tr.out" >/dev/null
printf '\0\0\0\0\0' > "$ROOT/tr.exp"
cmp "$ROOT/tr.exp" "$ROOT/tr.out"
$BIN "$ROOT/cl" truncate sparse.txt 13 >/dev/null
$BIN "$ROOT/cl" read sparse.txt "$ROOT/tr2.out" >/dev/null
printf '\0\0\0\0\0\0\0\0\0\0\0\0\0' > "$ROOT/tr2.exp"
cmp "$ROOT/tr2.exp" "$ROOT/tr2.out"

$BIN "$ROOT/cl" setstripe ow.txt 4 2 >/dev/null
printf 'ABCDEFGHIJKLMNOPQRSTUVWXYZ' > "$ROOT/long.txt"
printf 'ABC' > "$ROOT/short.txt"
$BIN "$ROOT/cl" write ow.txt "$ROOT/long.txt" >/dev/null
$BIN "$ROOT/cl" write ow.txt "$ROOT/short.txt" >/dev/null
$BIN "$ROOT/cl" truncate ow.txt 26 >/dev/null
$BIN "$ROOT/cl" read ow.txt "$ROOT/ow.out" >/dev/null
printf 'ABC\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0' > "$ROOT/ow.exp"
cmp "$ROOT/ow.exp" "$ROOT/ow.out"

if $BIN "$ROOT/cl" setstripe ow.txt 4 2 2>/dev/null; then
    echo "setstripe on existing file should fail"; exit 1
fi
$BIN "$ROOT/cl" read ow.txt "$ROOT/ow2.out" >/dev/null
cmp "$ROOT/ow.exp" "$ROOT/ow2.out"

if $BIN "$ROOT/cl" setstripe ../evil.txt 4 1 2>/dev/null; then
    echo "path traversal should fail"; exit 1
fi
test ! -e "$ROOT/evil.txt"
if $BIN "$ROOT/cl" setstripe .next_oid 4 1 2>/dev/null; then
    echo "dotfile should fail"; exit 1
fi
if $BIN "$ROOT/cl" rm ../evil.txt 2>/dev/null; then
    echo "rm traversal should fail"; exit 1
fi

for bad in "-5" "4x" "99999999999999999999999" ""; do
    if $BIN "$ROOT/cl" truncate ow.txt "$bad" 2>/dev/null; then
        echo "truncate '$bad' should fail"; exit 1
    fi
done
if $BIN "$ROOT/cl" setstripe bad.txt 4x 2 2>/dev/null; then
    echo "setstripe 4x should fail"; exit 1
fi
test ! -e "$ROOT/cl/mdt/bad.txt"
if $BIN "$ROOT/cl" pwrite ow.txt "$ROOT/short.txt" -1 2>/dev/null; then
    echo "pwrite -1 should fail"; exit 1
fi

$BIN "$ROOT/cl" fsck >/dev/null
touch "$ROOT/cl/ost0/obj_deadbeef_999"
if $BIN "$ROOT/cl" fsck >/dev/null; then
    echo "fsck should catch orphan"; exit 1
fi
rm "$ROOT/cl/ost0/obj_deadbeef_999"
OBJ=$(ls "$ROOT"/cl/ost*/obj_* | head -1)
mv "$OBJ" "$OBJ.away"
if $BIN "$ROOT/cl" fsck >/dev/null; then
    echo "fsck should catch missing object"; exit 1
fi
touch "$ROOT/cl/ost1/obj_deadbeef_998"
$BIN "$ROOT/cl" fsck repair >/dev/null
test ! -e "$ROOT/cl/ost1/obj_deadbeef_998"
test -e "$OBJ"
$BIN "$ROOT/cl" fsck >/dev/null
rm -f "$OBJ.away"

$BIN "$ROOT/cl" setstripe mvsrc.txt 4 2 >/dev/null
$BIN "$ROOT/cl" write mvsrc.txt "$ROOT/ow.exp" >/dev/null
$BIN "$ROOT/cl" mv mvsrc.txt mvdst.txt >/dev/null
if $BIN "$ROOT/cl" stat mvsrc.txt 2>/dev/null; then
    echo "mv source should be gone"; exit 1
fi
$BIN "$ROOT/cl" read mvdst.txt "$ROOT/mv.out" >/dev/null
cmp "$ROOT/ow.exp" "$ROOT/mv.out"
if $BIN "$ROOT/cl" mv mvdst.txt ow.txt 2>/dev/null; then
    echo "mv onto existing should fail"; exit 1
fi
if $BIN "$ROOT/cl" mv mvdst.txt ../evil.txt 2>/dev/null; then
    echo "mv traversal should fail"; exit 1
fi
$BIN "$ROOT/cl" fsck >/dev/null

$BIN "$ROOT/cl" df | grep -q "^OST-0:"
$BIN "$ROOT/cl" df | grep -q "^MDT:"

$BIN "$ROOT/cl" cp mvdst.txt cp.txt >/dev/null
$BIN "$ROOT/cl" read cp.txt "$ROOT/cp.out" >/dev/null
cmp "$ROOT/ow.exp" "$ROOT/cp.out"
if $BIN "$ROOT/cl" cp mvdst.txt cp.txt 2>/dev/null; then
    echo "cp onto existing should fail"; exit 1
fi
$BIN "$ROOT/cl" fsck >/dev/null

$BIN "$ROOT/cl" restripe cp.txt 3 3 >/dev/null
$BIN "$ROOT/cl" getstripe cp.txt | grep -q "stripe_count: 3"
$BIN "$ROOT/cl" read cp.txt "$ROOT/rs.out" >/dev/null
cmp "$ROOT/ow.exp" "$ROOT/rs.out"
$BIN "$ROOT/cl" fsck >/dev/null

$BIN "$ROOT/cl" append cp.txt "$ROOT/xyz.txt" >/dev/null
cat "$ROOT/ow.exp" "$ROOT/xyz.txt" > "$ROOT/app.exp"
$BIN "$ROOT/cl" read cp.txt "$ROOT/app.out" >/dev/null
cmp "$ROOT/app.exp" "$ROOT/app.out"
$BIN "$ROOT/cl" fsck >/dev/null

$BIN "$ROOT/cl" cat cp.txt > "$ROOT/cat.out"
cmp "$ROOT/app.exp" "$ROOT/cat.out"

$BIN "$ROOT/cl" cp cp.txt ck.txt >/dev/null
[ "$($BIN "$ROOT/cl" cksum cp.txt | cut -d' ' -f1)" = "$($BIN "$ROOT/cl" cksum ck.txt | cut -d' ' -f1)" ]
$BIN "$ROOT/cl" restripe ck.txt 5 2 >/dev/null
[ "$($BIN "$ROOT/cl" cksum cp.txt | cut -d' ' -f1)" = "$($BIN "$ROOT/cl" cksum ck.txt | cut -d' ' -f1)" ]

echo "ALL TESTS PASSED"
