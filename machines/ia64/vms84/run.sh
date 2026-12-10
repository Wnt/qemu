#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# OpenVMS 8.4 for Integrity (Itanium) on an HP rx2660: one Itanium 2 CPU, 4 GB RAM,
# LSI SAS1068 disk, Broadcom BCM5704 network (EWA0), ATI ES1000 graphics with
# DECwindows Motif (CDE), USB keyboard and mouse.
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
# The window is the VMS console (OPA0): the boot text in blue, then the CDE
#   login. The terminal shows only the firmware: VMS has no login there.
#   Ctrl-A c = QEMU monitor (again = back), Ctrl-A x = quit.
# -use-usb-mouse-instead-of-tablet: the DECwindows X server takes a USB mouse,
#   not a tablet.
# guest_hwcursor=true: QEMU draws the mouse pointer into the screen, so it
#   does not jump. -global alone turns the card off, so -vga ati comes too.
#   Click in the window to use the mouse, Ctrl-Alt-G lets it go.
# EWA0 gets 10.0.2.15 by DHCP on QEMU user mode NAT. telnet 127.0.0.1 6623.
exec "$q" \
 -name "OpenVMS 8.4 IA64 RX2660" \
 -M hp-rx2660,nvram=nvram.bin -m 4G \
 -vga ati -global ati-vga.guest_hwcursor=true \
 -use-usb-mouse-instead-of-tablet -serial mon:stdio \
 -drive file=vms84.qcow2,format=qcow2 \
 -drive media=cdrom,readonly=on \
 -nic user,hostfwd=tcp:127.0.0.1:6623-:23 \
 "$@"
