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
# UnixWare keeps its fixed address 192.168.1.112: QEMU's NAT network is
# 192.168.1.0/24, with the gateway and DNS at 192.168.1.1 and this
# computer at 192.168.1.10. telnet localhost 25023 reaches it.
# The disk was installed with this geometry: keep it.
# cmd-during-drq: the UnixWare 1.0 IDE driver sends IDENTIFY, never reads
# its data, then sends the next command. Without it the boot stops with
# "Disk Driver Request Timed Out".
# The wd driver is set for I/O 0x300, IRQ 3 and memory 0xD0000. An empty
# floppy drive is a 1.44 MB one: QEMU's default, 2.88 MB, is unknown to
# UnixWare 1.0.
exec "$q" \
 -name "UnixWare 1.0 Pentium PC" \
 -M pc-i440fx-11.2 -cpu pentium -m 32 \
 -rtc base=localtime \
 -vga std \
 -drive file=unixware10.qcow2,if=none,id=hd0,format=qcow2 \
 -device ide-hd,drive=hd0,bus=ide.0,unit=0,cyls=987,heads=16,secs=63,bios-chs-trans=none,cmd-during-drq=on \
 -drive if=floppy,index=0,id=fd0 -global isa-fdc.fallback=144 \
 -boot order=c,menu=off \
 -serial null \
 -netdev user,id=n0,net=192.168.1.0/24,host=192.168.1.10,dns=192.168.1.1,hostfwd=tcp:127.0.0.1:25023-192.168.1.112:23 \
 -device wd8003,netdev=n0,iobase=0x300,irq=3 \
 -monitor stdio \
 "$@"
