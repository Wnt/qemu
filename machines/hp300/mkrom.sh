#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Make the boot ROM images of -M hp9k370 and -M hp9k380 from MAME's ROM
# sets, and take the keyboard controller's firmware out of them.
#   sh mkrom.sh hp9k370.zip hp9k380.zip OUTDIR
# Writes OUTDIR/hp9k370.rom, OUTDIR/hp9k380.rom and OUTDIR/1820-4784.bin.
set -e
[ $# -eq 3 ] || { echo "usage: $0 hp9k370.zip hp9k380.zip OUTDIR" >&2; exit 1; }
z370=$1 z380=$2 out=$3
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
unzip -q -j -o "$z370" -d "$t/370"
unzip -q -j -o "$z380" -d "$t/380"
mkdir -p "$out"
python3 -I - "$t" "$out" <<'PY'
import sys
t, out = sys.argv[1], sys.argv[2]
# 370: 1818-4416 on the even bytes (D15-D8), 1818-4417 on the odd bytes
hi = open(t + '/370/1818-4416.bin', 'rb').read()
lo = open(t + '/370/1818-4417.bin', 'rb').read()
rom = bytearray(len(hi) * 2)
rom[0::2], rom[1::2] = hi, lo
open(out + '/hp9k370.rom', 'wb').write(rom)
# 380: one 16-bit EPROM, dumped low byte first
w = open(t + '/380/1818-5062_98754_9000-380_27c210.bin', 'rb').read()
rom = bytearray(len(w))
rom[0::2], rom[1::2] = w[1::2], w[0::2]
open(out + '/hp9k380.rom', 'wb').write(rom)
PY
cp "$t/380/1820-4784.bin" "$out/"
echo "wrote $out/hp9k370.rom $out/hp9k380.rom $out/1820-4784.bin"
