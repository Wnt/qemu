#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Power MachTen 4.1.4 (Tenon) on Mac OS 9.2.2, Power Mac G4 (mac99): PMU, USB keyboard and
# mouse, 512 MB RAM, 1024x768 screen with millions of colours, Sun GEM Ethernet.
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-ppc ;;
Darwin-x86_64) q=bin/macos-x86_64/qemu-system-ppc ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-ppc ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-ppc ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
# The firmware is OpenBIOS with the qemu_vga.ndrv screen driver (bin/share/qemu).
# The disk is the IDE master. Notes: machines/mac99/README.md in the QEMU source.
#   CD=/full/path/file.iso ./run.sh   a CD in the second IDE channel
# Network: QEMU user networking (NAT) on 192.168.1.0/24. Mac OS gets 192.168.1.15 by DHCP:
# telnet port 41823 and ftp port 41821 on this host.
# The terminal holds the QEMU monitor.
exec "$q" \
	-name "Power MachTen 4.1.4 G4 MAC99" \
	-M mac99,via=pmu -m 512 \
	-g 1024x768x32 \
	-drive file=machten414.qcow2,format=qcow2,media=disk,if=ide,index=0 \
	${CD:+-drive "file=$CD,format=raw,media=cdrom,if=ide,index=2,readonly=on"} \
	-boot c \
	-nic user,model=sungem,net=192.168.1.0/24,host=192.168.1.10,dns=192.168.1.1,hostfwd=tcp:127.0.0.1:41823-192.168.1.15:23,hostfwd=tcp:127.0.0.1:41821-192.168.1.15:21 \
	-monitor stdio \
	"$@"
