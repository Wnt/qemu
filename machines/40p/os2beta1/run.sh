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

ISO=os2-ppc-b1-cd1-os.iso
NB=cd-nb.iso

# hd0.raw holds the installed system. The Blast install writes an MBR (bytes
# 55 AA at offset 510) as its first step, so that signature tells an empty disk
# from an installed one.
if [ ! -f hd0.raw ]; then
	echo "hd0.raw: creating a new empty 2 GB disk (the install will write it)"
	case "$(uname -s)" in
	Darwin) mkfile -n 2g hd0.raw ;;
	*) truncate -s 2G hd0.raw ;;
	esac
fi
sig=$(LC_ALL=C dd if=hd0.raw bs=1 skip=510 count=2 2>/dev/null | LC_ALL=C od -An -tx1 | tr -d ' \n')
if [ "$sig" = "55aa" ]; then
	# Boot the installed system. The firmware boots a bootable CD before the
	# HD, so hand it a copy of the CD with the boot block zeroed: the OS/2
	# config still lists the CD (devices/scsi03), the firmware boots the HD.
	if [ ! -f $NB ] || [ $ISO -nt $NB ]; then
		echo "$NB: creating a non-bootable copy of the CD (first 32 KB zeroed)"
		cp -c "$ISO" "$NB" 2>/dev/null || cp --reflink=auto "$ISO" "$NB"
		dd if=/dev/zero of="$NB" bs=512 count=64 conv=notrunc 2>/dev/null
	fi
	CDFILE=$NB
else
	echo "hd0.raw is empty: INSTALL MODE."
	echo "The Blast utility on the screen asks 'Do you want to run fdisk and"
	echo "format (Y or N)?' and a WARNING - answer Y to both. When it says"
	echo "'Install complete, Please turn computer off.', quit and run again."
	CDFILE=$ISO
fi

# the OS/2 Beta 1 bootloader asks "Press ENTER for manual boot" on COM1 only
waitfor() {
	ti=0
	while [ $ti -lt 3000 ] && kill -0 $$ 2>/dev/null; do
		tail -c 600 $LOG 2>/dev/null | tr -d '\r' | grep -q -- "$1" && return 0
		sleep 0.1
		ti=$((ti+1))
	done
	return 1
}

send() {
	[ -z "$1" ] || printf '%s\n' "$1" | fold -w 1 | while read -r c; do printf '%s' "$c"; sleep 0.15; done
	printf '\r'
}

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
 -name "OS/2 PPC BETA1 40P 601" \
 -M 40p -cpu 601 -m 128 \
 -bios fw/P12H0456.IMG \
 -drive file=nvram.bin,if=none,id=nvram,format=raw -global isa-m48t59.drive=nvram \
 -global mc146818rtc.base_year=1900 \
 -vga none -device s3-trio,model=1,vram_size_mb=2 \
 -global lsi53c810.select-latency-us=200 -global lsi53c810.select-timeout=on \
 -monitor stdio \
 -chardev socket,id=com1,path=$SOCK,server=on,wait=off,logfile=$LOG -serial chardev:com1 \
 -drive file=hd0.raw,if=none,id=hd0,format=raw \
 -device scsi-hd,drive=hd0,scsi-id=6 \
 -drive file=$CDFILE,if=none,id=cd0,format=raw,readonly=on \
 -device scsi-cd,drive=cd0,scsi-id=3 \
 "$@"
