#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# HP-UX 11i Version 1.5 (B.11.20) on an HP i2000 workstation: one Itanium
# (Merced) CPU, 2 GB RAM, QLogic 12160 SCSI disk, IDE CD-ROM, Intel 82559
# network, NVIDIA Quadro2 Pro graphics console, PS/2 keyboard.
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-ia64 ;;
Darwin-x86_64) q=bin/macos-x86_64/qemu-system-ia64 ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-ia64 ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-ia64 ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
# The firmware is LEMU's EFI firmware (bin/share/qemu/ia64-firmware.bin).
# nvram.bin keeps the EFI boot options.
# The window is the HP-UX console (ITE, text). HP-UX 11.20 has no X server:
#   CDE and X programs show on an X server on this computer, see README.txt.
# The terminal shows the firmware and the boot loader.
#   Ctrl-A c = QEMU monitor (again = back), Ctrl-A x = quit.
# usb=off: the keys go to the PS/2 keyboard.
# Network: QEMU user mode NAT. HP-UX has the fixed address 10.0.2.15, the
#   gateway 10.0.2.2 (this computer) and the DNS server 10.0.2.3.
#   telnet 127.0.0.1 6723. Port 7100 here is the HP-UX X font server, for CDE.
exec "$q" \
 -name "HP-UX 11.20 IA64 I2000" \
 -M hp-i2000,nvram=nvram.bin,firmware-base=auto,usb=off -m 2G \
 -serial mon:stdio \
 -drive file=hpux1120.qcow2,format=qcow2 \
 -drive media=cdrom,readonly=on \
 -nic user,hostfwd=tcp:127.0.0.1:6723-:23,hostfwd=tcp:127.0.0.1:7100-:7000 \
 "$@"
