RISC OS 3.50 on an Acorn Risc PC 600 (ARM610 (30 MHz), 16 MB RAM, 2 MB VRAM, VIDC20 video and sound, IOMD, a 1.6 MB floppy drive and a 512 MB IDE hard disc on the SMC FDC37C665)

Run ./run.sh (macOS 26+ arm64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64).
The Risc PC starts from its ROM (riscos350.rom, Acorn's RISC OS 3.50) and boots from the hard disc (HardDisc4 or IDEDisc4, hd.qcow2) to the desktop. The disc is 512 MB, the most RISC OS 3.50 handles on one disc (bigger discs came with RISC OS 3.6); it was made with HForm with a 2048-byte large file allocation unit. cmos.bin keeps the settings (*Configure); the kit's are: desktop at start, boot from ADFS drive 4, Caps Lock off, one floppy drive, one IDE disc, a VGA monitor, sound on.
The hard disc holds the RISC OS 3.50 boot sequence of the Risc PC 600 (!Boot, Apps, Diversions, Printing, Public and Utilities; HForm is in Utilities), installed from Acorn's boot sequence archives. The boot sequence sets the screen mode and the backdrop.
The floppy drive starts empty. To put in a disc image, type in the terminal: change floppy0 mydisc.adf  (eject floppy0 empties the drive). ADFS D, E and F disc images (.adf, 800 KB or 1.6 MB) and DOS 720 KB and 1.44 MB images work.
Click a drive icon on the icon bar to open the disc. F12 gives the * command line at the bottom of the screen; Return on an empty line goes back to the desktop. The middle mouse button is Menu; on a two-button mouse or a laptop, the Menu key or the left Windows/Command key is Menu too.
Serial port (16550) and printer port: give them a QEMU character device, e.g. ./run.sh -serial tcp:127.0.0.1:4555,server=on,wait=off -parallel file:printer.txt.
More memory: ./run.sh -m 32M (4 to 128 MB, a power of two).
Click in the QEMU window to grab the mouse; Ctrl-Alt-G (Ctrl-Option-G on a Mac) lets it go.
Extra QEMU options are passed through, e.g. ./run.sh -display vnc=127.0.0.1:1.
The terminal holds the QEMU monitor. quit there stops QEMU at once. Before that, use Shutdown from the Task Manager menu (the Acorn icon at the right of the icon bar), or close the window when the drive light is off.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-arm" -mcp-bridge (on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard and mouse of the running VM, and change floppies. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-arm --version names the commit.
