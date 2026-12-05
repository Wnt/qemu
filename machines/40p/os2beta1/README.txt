OS/2 for PowerPC Beta 1 (OS24PPC, build of 1994-12-15) on QEMU's IBM 40P (PReP)

Run ./run.sh (macOS 26+ arm64, Linux x86_64/aarch64 with glibc 2.34+, X11/XWayland and nc) or run.cmd (Windows 10+ x64).
It boots from the Beta 1 CD (os2-ppc-b1-cd1-os.iso). The bootloader asks
"Press ENTER for manual boot" on COM1 only, which the run scripts answer; it then
reads /boot.cfg from the CD and auto-boots. The COM1 log of the running VM is
always logs/com1.log (tail -f logs/com1.log to watch it; if the screen does not
change, check this log first).
The CD's BOOT.CFG names the disk devices/scsi06 and the CD devices/scsi03, so the
VM puts hd0.raw on scsi-id 6 and the CD on scsi-id 3 - no config editing needed.
The boot then shows the "OS/2 for the PowerPC Beta Release CD-ROM Blast Utility"
and asks on the SCREEN (keyboard): "Press <Enter> to continue", then "Do you want
to run fdisk and format (Y or N)?" and a WARNING - answer Y to install onto hd0.raw
(it ends with "Install complete, Please turn computer off."). Booting the
installed system from the HD alone does not work yet (kernel hangs in a page
fault loop) - boot from the CD.
The VM needs a 601 CPU: with the default 604 the firmware's page tables leave the
LSI SCSI I/O BAR (PCI port 0x20000000, CPU 0xA0000000) unmapped and it page-faults.
Put fw/P12H0456.IMG (the "PPS" firmware, same as the os2 kit), nvram.bin, hd0.raw and
os2-ppc-b1-cd1-os.iso in this folder. Extra QEMU options are passed through, e.g.
./run.sh -display vnc=:1. The QEMU monitor is in the terminal.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-ppc" -mcp-bridge (on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard, mouse and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-ppc --version names the commit.
