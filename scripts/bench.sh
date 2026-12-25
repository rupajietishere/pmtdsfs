#!/bin/sh
# Usage: scripts/bench.sh [size_mb]
set -eu
BIN=${BIN:-./build/pmtdsctl}
MB=${1:-64}
ROOT=$(mktemp -d)
trap 'rm -rf "$ROOT"' EXIT
dd if=/dev/urandom of="$ROOT/in.bin" bs=1M count="$MB" status=none
echo "size: ${MB} MiB"
for n in 1 2 4; do
    rm -rf "$ROOT/cl"
    $BIN "$ROOT/cl" setstripe bench.bin 1048576 "$n" >/dev/null
    start=$(date +%s%N)
    $BIN "$ROOT/cl" write bench.bin "$ROOT/in.bin" >/dev/null
    end=$(date +%s%N)
    wms=$(( (end - start) / 1000000 ))
    start=$(date +%s%N)
    $BIN "$ROOT/cl" read bench.bin "$ROOT/out.bin" >/dev/null
    end=$(date +%s%N)
    rms=$(( (end - start) / 1000000 ))
    cmp "$ROOT/in.bin" "$ROOT/out.bin"
    awk -v mb="$MB" -v n="$n" -v w="$wms" -v r="$rms" \
        'BEGIN { printf "stripes=%d write %d ms (%.0f MiB/s)  read %d ms (%.0f MiB/s)\n", n, w, mb*1000/w, r, mb*1000/r }'
done
