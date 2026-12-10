#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# HP-UX 9.10 on an HP 9000/370 (hp9k370): 68030 and 68882 at 33 MHz, 32 MB RAM.
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-m68k ;;
Darwin-x86_64) q=bin/macos-x86_64/qemu-system-m68k ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-m68k ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-m68k ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
# The boot ROM (hp9k370.rom), the keyboard controller's firmware
# (1820-4784.bin) and the graphics card's ROM (98550a.bin) are in this
# folder: machines/hp300/mkrom.sh makes them.
# The console is the 98550 colour display (1280 x 1024) with the HP-HIL
# keyboard and mouse; "init 4" starts VUE. GFX=none ./run.sh gives a
# serial console on this terminal instead. Ctrl-A C switches to the QEMU
# monitor. The disk is at SCSI ID 0 on the 98265A at select code 14.
# Log in as root, no password.
# The network is QEMU's user network on the 98643 card (lan0). In HP-UX:
# ifconfig lan0 10.0.2.15 netmask 255.255.255.0 up; route add default 10.0.2.2 1
# Telnet to port 2323 on this computer reaches the guest's telnet.
gfx=${GFX:-98550}
display=
[ "$gfx" = none ] && display="-display none"
exec "$q" \
	-name "HP-UX 9.10 68030 HP9000/370" \
	-M hp9k370,gfx="$gfx" -m 32 -L . \
	$display -serial mon:stdio \
	-drive file=hpux910.qcow2,if=none,id=hd0,format=qcow2 \
	-device scsi-hd,scsi-id=0,drive=hd0 \
	-nic user,model=hp98643,hostfwd=tcp:127.0.0.1:2323-:23 \
	"$@"
