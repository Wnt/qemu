OS/2 for PowerPC Beta 1 (OS24PPC, build of 1994-12-15) on LEMU's IBM 40P (PReP)

Run ./run.sh (macOS 26+ arm64, Linux x86_64/aarch64 with glibc 2.34+, X11/XWayland
and nc) or run.cmd (Windows 10+ x64). Put fw/P12H0456.IMG (the "PPS" firmware, same
as the os2 kit), nvram.bin and os2-ppc-b1-cd1-os.iso in this folder; hd0.raw is
created automatically as an empty 2 GB disk on the first run.

The run scripts pick one of two modes from hd0.raw's MBR:

- Empty disk: INSTALL. The firmware boots the CD into the "OS/2 for the
  PowerPC Beta Release CD-ROM Blast Utility", which asks on the SCREEN
  (keyboard): "Press <Enter> to continue", then "Do you want to run fdisk and
  format (Y or N)?" and a WARNING - answer Y to both. It formats hd0.raw, copies
  the whole CD to it and ends with "Install complete, Please turn computer
  off." Quit and run the script again.

- Installed disk (MBR signature 55 AA found): BOOT. The VM boots the installed
  OS/2 from the HD all the way to the Workplace Shell desktop. The installed
  config lists the CD too (devices/scsi03), but the firmware boots a bootable
  CD before the HD, so the scripts attach a non-bootable copy of the CD
  (cd-nb.iso: your ISO with the boot block zeroed, created once, same folder)
  and the HD wins.

The bootloader itself asks "Press ENTER for manual boot" on COM1 only; the run
scripts answer it (the PowerShell helper on Windows, a nc loop on macOS and
Linux). The COM1 log of the running VM is always logs/com1.log (tail -f
logs/com1.log to watch it; if the screen does not change, check this log first).
The boot takes a few minutes: POST, then the kernel's serial log pauses during
the drivers, and the desktop appears with the OS/2 splash.

The CD's BOOT.CFG names the disk devices/scsi06 and the CD devices/scsi03, so
the VM always puts hd0.raw on scsi-id 6 and the CD on scsi-id 3 - no config
editing needed. The VM needs a 601 CPU: with the default 604 the firmware's
page tables leave the LSI SCSI I/O BAR (PCI port 0x20000000, CPU 0xA0000000)
unmapped and it page-faults. The S3 video is emulated as a Vision864 with 2 MB,
like the real 40p adapters (FRU 8185291).

Extra QEMU options are passed through, e.g. ./run.sh -display vnc=:1. The QEMU
monitor is in the terminal. macOS: if the binary is blocked, run xattr -cr . in
this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-ppc" -mcp-bridge (on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard, mouse and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-ppc --version names the commit.
