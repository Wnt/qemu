#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
cd "$(dirname "$0")" || exit 1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) q=bin/macos-arm64/qemu-system-ppc ;;
Linux-x86_64) q=bin/linux-x86_64/qemu-system-ppc ;;
Linux-aarch64) q=bin/linux-aarch64/qemu-system-ppc ;;
*) echo "No QEMU binary for $(uname -sm)" >&2; exit 1 ;;
esac
mkdir -p logs
LOG=logs/com1.log
SOCK=logs/com1.sock

# the OS/2 Beta 1 bootloader asks for the boot device and config on COM1 only
waitfor() {
	i=0
	while [ $i -lt 3000 ] && kill -0 $$ 2>/dev/null; do
		tail -c 600 $LOG 2>/dev/null | tr -d '\r' | grep -q -- "$1" && return 0
		sleep 0.1
		i=$((i+1))
	done
	return 1
}

send() {
	[ -z "$1" ] || printf '%s\n' "$1" | fold -w 1 | while read -r c; do printf '%s' "$c"; sleep 0.15; done
	printf '\r'
}

# Beta 1's bootloader only asks "Press ENTER for manual boot" on COM1, then reads
# /boot.cfg from the CD and auto-boots. The CD's BOOT.CFG points the boot disk at
# devices/scsi06 and the CD at devices/scsi03, so the VM puts hd0 on scsi-id 6 and
# cd0 on scsi-id 3 - no config editing needed. The Blast utility's questions
# ("Press <Enter>", "run fdisk and format (Y or N)?", the erase WARNING) are on the
# screen/keyboard, not COM1.
bootloader() {
	waitfor "Press ENTER" || return
	send ""
}

boot() {
	bootloader
}

rm -f $LOG $SOCK
(export LC_ALL=C; while [ ! -S $SOCK ]; do sleep 0.1; done; boot | nc -U $SOCK > /dev/null) &
# SDL on macOS drops the click that focuses a window
export SDL_MOUSE_FOCUS_CLICKTHROUGH=1
exec "$q" \
 -name "OS/2 PPC BETA1 40P" \
 -M 40p -cpu 601 -m 128 \
 -bios fw/P12H0456.IMG \
 -drive file=nvram.bin,if=none,id=nvram,format=raw -global isa-m48t59.drive=nvram \
 -global mc146818rtc.base_year=1900 \
 -vga none -device s3-trio,model=1 \
 -global lsi53c810.select-latency-us=200 -global lsi53c810.select-timeout=on \
 -monitor stdio \
 -chardev socket,id=com1,path=$SOCK,server=on,wait=off,logfile=$LOG -serial chardev:com1 \
 -drive file=hd0.raw,if=none,id=hd0,format=raw \
 -device scsi-hd,drive=hd0,scsi-id=6 \
 -drive file=os2-ppc-b1-cd1-os.iso,if=none,id=cd0,format=raw,readonly=on \
 -device scsi-cd,drive=cd0,scsi-id=3 \
 "$@"
