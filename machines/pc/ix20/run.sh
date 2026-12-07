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
# A 486 PC AT: 8 MB, VGA, a 136 MB IDE disk with an MFM-style geometry
# (1024 cylinders, 16 heads, 17 sectors: 386/ix was installed with it, keep
# it) and a 1.2 MB 5.25" floppy drive. 386/ix 2.0 has no driver for a
# network card that QEMU has. kbd-reply-us: the keyboard answers 1 ms
# after a command, as a real one does; an answer at once breaks 386/ix's
# keyboard driver (VP/ix crashes the system).
exec "$q" \
 -name "386/ix 2.0 486 PC AT" \
 -M isapc,fd-bootchk=off -cpu 486 -m 8 \
 -rtc base=localtime \
 -global i8042.kbd-reply-us=1000 \
 -vga std \
 -drive file=ix20.qcow2,if=none,id=hd0,format=qcow2 \
 -device ide-hd,drive=hd0,bus=ide.0,unit=0,cyls=1024,heads=16,secs=17,bios-chs-trans=none \
 -drive if=floppy,index=0,id=fd0 -global isa-fdc.fallback=120 \
 -boot order=c,menu=off \
 -serial telnet:127.0.0.1:20386,server=on,wait=off \
 -nic none \
 -monitor stdio \
 "$@"
