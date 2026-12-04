#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
# RISC OS 2.00 on a BBC A3000: ARM2, 4 MB RAM, VIDC1a, one 800 KB floppy drive.
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-arm ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-arm ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-arm ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
# The A3000 starts from the RISC OS 2.00 ROM, riscos200.rom. cmos.bin holds its
# CMOS RAM (the settings of *Configure). Drive 0 starts with Applications Disc 1;
# the other RISC OS discs are in floppies/. Notes: machines/acorn/README.md in the
# QEMU source. The terminal holds the QEMU monitor.
exec "$q" \
	-name "RISC OS 2.00 ARM2 A3000" \
	-M a3000 -m 4M -bios riscos200.rom \
	-drive file=cmos.bin,format=raw,if=mtd \
	-drive file=floppies/apps1.adf,format=raw,if=floppy,index=0 \
	-monitor stdio \
	"$@"
