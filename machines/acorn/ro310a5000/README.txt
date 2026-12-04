RISC OS 3.10 on an Acorn A5000 (ARM3, 4 MB, VIDC1a video and 8-channel sound, a 1.6 MB floppy drive and a 512 MB IDE hard disc on the Chips and Technologies 82C710)

Run ./run.sh (macOS 26+ arm64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64).
The A5000 starts from its ROM (riscos310.rom, Acorn's RISC OS 3.10) and boots from the hard disc (IDEDisc4, hd.qcow2) to the desktop in a few seconds. The disc is 512 MB, the most RISC OS 3.10 handles on one disc; it was made with HForm with a 2048-byte large file allocation unit. cmos.bin keeps the settings (*Configure); the kit's are: desktop at start, mode 27 (640x480), Caps Lock off, one floppy drive, one IDE disc, boot from ADFS drive 4.
The hard disc holds !System, !Fonts and !Scrap in the root, run by the boot file $.!Boot at start-up, and the applications of the RISC OS 3.10 discs in Apps1, Apps2 and Support (HForm is in Apps2).
The floppy drive starts empty. floppies/ holds the RISC OS 3.10 discs (apps1.adf, apps2.adf, support.adf). To put one in, type in the terminal: change floppy0 floppies/apps1.adf  (eject floppy0 empties the drive). ADFS D, E and F disc images (.adf, 800 KB or 1.6 MB) and DOS 720 KB and 1.44 MB images work the same way.
Click a drive icon on the icon bar to open the disc (:0 the floppy, IDEDisc4 the hard disc). F12 gives the * command line at the bottom of the screen; Return on an empty line goes back to the desktop. The middle mouse button is Menu; on a two-button mouse or a laptop, the Menu key or the left Windows/Command key is Menu too.
Serial port (16450) and printer port: give them a QEMU character device, e.g. ./run.sh -serial tcp:127.0.0.1:4555,server=on,wait=off -parallel file:printer.txt.
Click in the QEMU window to grab the mouse; Ctrl-Alt-G (Ctrl-Option-G on a Mac) lets it go.
Extra QEMU options are passed through, e.g. ./run.sh -display vnc=127.0.0.1:1.
The terminal holds the QEMU monitor. quit there stops QEMU at once. RISC OS has no shut down: close the window or type quit when the drive light is off.
The ARM3 runs at a fixed pace (-icount): RISC OS times the processor when it starts and would otherwise see a nonsense speed.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-arm" -mcp-bridge (on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard and mouse of the running VM, and change floppies. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-arm --version names the commit.
