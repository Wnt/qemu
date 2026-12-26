#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# NCR UNIX 3.01 on an NCR Tower 1632 (tower1632): 68010, 4 MB RAM.
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-m68k ;;
Darwin-x86_64) q=bin/macos-x86_64/qemu-system-m68k ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-m68k ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-m68k ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
# The console is this terminal; Ctrl-A C switches to the QEMU monitor.
# "change floppy0 FILE.img raw" there puts a floppy into the drive.
# Log in as root, no password. UNIX starts in single-user mode: log in as
# startup for multi-user mode, as shutdown or sa for NCR's menus.
# Stop UNIX with /etc/shutdown before you quit QEMU.
# The second serial port is /dev/ttya: add -serial telnet:127.0.0.1:3401,server=on,wait=off
exec "$q" \
	-name "NCR UNIX 3.01 68010 TOWER 1632" \
	-M tower1632 -m 4 \
	-drive file=ncrunix301.img,format=raw,if=ide \
	-drive if=floppy \
	-display none -serial mon:stdio \
	"$@"
