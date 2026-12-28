#!/bin/sh
cd "$(dirname "$0")"
case "$(uname -s)-$(uname -m)" in
Darwin-arm64) Q=qemu/macos-arm64/qemu-system-mips64 ;;
Darwin-x86_64) Q=qemu/macos-x86_64/qemu-system-mips64 ;;
Linux-x86_64) Q=qemu/linux-x86_64/qemu-system-mips64 ;;
Linux-aarch64) Q=qemu/linux-aarch64/qemu-system-mips64 ;;
*) echo "unsupported host: $(uname -sm)" >&2; exit 1 ;;
esac
exec $Q \
	-name "SINIX-N 5.45 MIPS RM200" \
	-M sni-rm200,nvram=nvram-5.45.bin \
	-m 64 \
	-bios 'RM200_SIEMENS_M29F040B@PLCC32.BIN' \
	-monitor stdio \
	-nic user,model=pcnet,net=10.10.16.0/24,host=10.10.16.2,dns=10.10.16.3,hostfwd=tcp::2323-10.10.16.1:23,hostfwd=tcp::2121-10.10.16.1:21 \
	-drive file=gnu.hda,if=none,id=hd0,format=raw \
	-device scsi-hd,drive=hd0,scsi-id=0,cyls=3832,heads=20,secs=110,vendor=QUANTUM,product=XP34300 \
	"$@"
