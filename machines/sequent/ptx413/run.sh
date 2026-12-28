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
# The window is the console. ./desktop.sh is the Motif desktop.
# TCP 23413 is the guest's telnet, UDP 23413 its xdm.
# This terminal is the QEMU monitor. "change t0 FILE.tap raw" puts a tape
# into the drive: /dev/rmt/tm0.
exec "$q" \
 -name "DYNIX/ptx V4.1.3 i486 Sequent EISA" \
 -M sequent-els -m 64 \
 -drive if=scsi,index=0,format=qcow2,file=dynixptx.qcow2 \
 -drive if=none,id=t0 -device scsi-tape,scsi-id=6,drive=t0 \
 -netdev user,id=n0,hostfwd=tcp:127.0.0.1:23413-:23,hostfwd=udp:127.0.0.1:23413-:177 \
 -device wd8003,model=8013ebt,netdev=n0,iobase=0x2a0,irq=10,membase=0x84000 \
 -monitor stdio \
 "$@"
