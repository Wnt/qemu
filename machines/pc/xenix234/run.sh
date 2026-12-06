#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-i386 ;;
Darwin-x86_64) q=bin/macos-x86_64/qemu-system-i386 ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-i386 ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-i386 ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
# XENIX keeps its fixed address 192.168.1.86: QEMU's NAT network is
# 192.168.1.0/24, with the gateway and DNS at 192.168.1.1, and this
# computer at 192.168.1.10.
# XENIX was installed with this disk geometry: keep it. Its WD8003E driver
# is set for I/O 0x240, IRQ 5 and memory 0xD0000.
# VGA=std ./run.sh: QEMU's standard VGA, for MGR above 800x600. The default,
# the Cirrus VGA, is for X11 at 1280x1024.
# COM2 is a Microsoft serial mouse (MGR and X11). An empty floppy drive is
# a 1.44 MB one. fd-bootchk=off: XENIX boot floppies have no 55AA signature.
exec "$q" \
 -name "SCO XENIX 386 2.3.4 486 PC" \
 -M isapc,fd-bootchk=off -cpu 486 -m 16 \
 -rtc base=localtime \
 -vga "${VGA:-cirrus}" \
 -drive file=xenix234.qcow2,if=none,id=hd0,format=qcow2 \
 -device ide-hd,drive=hd0,bus=ide.0,unit=0,cyls=1015,heads=16,secs=63,bios-chs-trans=none \
 -drive if=floppy,index=0,id=fd0 -global isa-fdc.fallback=144 \
 -boot order=c,menu=off \
 -serial null -serial msmouse \
 -netdev user,id=n0,net=192.168.1.0/24,host=192.168.1.10,dns=192.168.1.1,hostfwd=tcp:127.0.0.1:26023-192.168.1.86:23,hostfwd=tcp:127.0.0.1:26514-192.168.1.86:514 \
 -device wd8003,netdev=n0,iobase=0x240,irq=5 \
 -monitor stdio \
 "$@"
