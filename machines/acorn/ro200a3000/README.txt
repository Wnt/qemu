RISC OS 2.00 on a BBC A3000 (ARM2, 4 MB, VIDC1a video and 8-channel sound, one 800 KB floppy drive)

Run ./run.sh (macOS 26+ arm64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64).
The A3000 starts from its ROM (riscos200.rom, Acorn's RISC OS 2.00) and comes up at the desktop in a few seconds. cmos.bin keeps its settings (*Configure); the kit's are: desktop at start, mode 12, Caps Lock off, one floppy drive.
Drive 0 starts with the RISC OS 2.00 Applications Disc 1. The other discs of RISC OS 2.00 are in floppies/: apps2.adf (Applications Disc 2), extras.adf (Extras) and support.adf (Support). To change discs, type in the terminal: change floppy0 floppies/extras.adf  (eject floppy0 empties the drive). Other ADFS D, E or L disc images (.adf) work the same way.
Click the drive icon on the icon bar to open the disc. F12 gives the * command line at the bottom of the screen; Return on an empty line goes back to the desktop. The middle mouse button is Menu; on a two-button mouse or a laptop, the Menu key or the left Windows/Command key is Menu too.
Serial port (6551) and printer port: give them a QEMU character device, e.g. ./run.sh -serial tcp:127.0.0.1:4555,server=on,wait=off -parallel file:printer.txt. In RISC OS, *FX 3,1 copies screen output to the serial port and *FX 2,1 takes input from it; *FX 5,1 selects the printer port, Ctrl-B starts printing what goes to the screen and Ctrl-C stops it.
Click in the QEMU window to grab the mouse; Ctrl-Alt-G (Ctrl-Option-G on a Mac) lets it go.
Extra QEMU options are passed through, e.g. ./run.sh -display vnc=127.0.0.1:1.
The terminal holds the QEMU monitor. quit there stops QEMU at once. RISC OS has no shut down: close the window or type quit when the drive light is off.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-arm" -mcp-bridge (on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard and mouse of the running VM, and change floppies. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-arm --version names the commit.
