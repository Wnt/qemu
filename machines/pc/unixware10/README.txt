UnixWare 1.0 Personal Edition (Univel, 1992: UNIX System V Release 4.2) on QEMU's PC (Pentium, 32 MB, i440FX, IDE disk, VGA (Bochs VBE), PS/2 mouse, WD8003E Ethernet)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or arm64).
UnixWare boots to the graphical login of the UnixWare Desktop. Log in as root, password root, or as user, password user: type the Login ID, press Enter, type the password, press Enter.
X: 1280x1024 with 256 colours. UnixWare 1.0 has no driver for QEMU's VGA: the one in this disk was made from UnixWare's ET4000 driver, with code for the Bochs VBE registers. The files are /usr/X/lib/libv256i.so.1 and /usr/X/lib/libvga256.so (the originals are *.orig), set in /usr/X/defaults/Xwinconfig.
The disk is the 86Box install of 2020 (UnixWare10-86Box.rar: PE with TCP/IP, bash and gzip), with more added in 2026:
- cc: the USL C Compilation System 3.0 from UnixWare 2.01, made to run on 1.0, in /usr/ccs. X11 headers from the UnixWare 2.0 SDK in /usr/X/include.
- /opt/bin, from the Walnut Creek "Sys V r4" CD (LEMIS, May 1994): gcc and g++ 2.5.8, GNU make 3.70 (gmake; make is USL's), gdb 4.11, bison, flex, m4, gawk, grep, find, diff, patch, gzip, GNU tar, less, rcs, perl 4.036, emacs 19.22, screen and indent.
- FrameMaker 3.0X for iABI, licensed, in /usr/frame: type /usr/frame/bin/maker & in a Terminal (Accessories > Terminal on the desktop). Open files with its Open button: maker takes no file name. Its windows can open under the "UnixWare Desktop" window: move that window if you do not see them.
- Archaic, a web browser for WRP (https://github.com/tenox7/archaic): /usr/local/bin/archaic & in a Terminal. It looks for WRP at 192.168.1.10:8080, port 8080 on this computer. The source is in /usr/local/src/archaic.
- CorelDRAW 3.0 for UnixWare 1.x (Corel, 1993), in /usr/local/corel30: type /usr/local/bin/coreldraw & in a Terminal. corelchart, corelpaint, corelshow, corelmosaic and coreltrace start the other programs. Samples are in /usr/local/corel30/draw/samples.
- NCSA Mosaic 2.1 (the Metro Link build for UnixWare): /usr/local/bin/mosaic & in a Terminal. /usr/local/bin/mosaic http://192.168.1.10:8080/ & opens WRP on this computer. Close CorelDRAW first: it takes most of the 256 colours.
- MicroEMACS 3.71: /usr/local/bin/me.
- DOS (Merge): the NetWare IPX lines in /autoexec.bat are off (rem): with them DOS hung the whole system.
Network: a Western Digital WD8003E ISA card, set as UnixWare's driver wants it (I/O 0x300, IRQ 3, memory 0xD0000). QEMU user mode NAT; UnixWare keeps its address 192.168.1.112 (host name uxw), and this computer is 192.168.1.10. There is no default route and no DNS. telnet localhost 25023 reaches UnixWare; the port listens on this computer only. Telnet does not take root: log in as user, answer n to "Display Desktop", then su - (password root).
Mouse: PS/2. QEMU grabs it when you click in the window; Ctrl-Alt-G lets it go.
The clock is the host's local time.
QEMU halts the CPU while UnixWare is idle, so an idle VM uses about 1% of a host core.
Shut down as root (in a Terminal, or telnet then su -) with cd /; shutdown -y -g0 -i0. Quit QEMU when the screen says "The system is down", or, if the desktop stays on the screen, when it stops changing. The Shutdown icon on the desktop only ends the desktop session: the system stays up, without the graphical login.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-i386" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard, mouse and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-i386 --version names the commit. LEMU changed for this kit: cmd-during-drq on the IDE disk. The UnixWare 1.0 IDE driver sends IDENTIFY, never reads its data, then sends the next command; QEMU ignored that command, and the boot stopped with "Disk Driver Request Timed Out". LEMU also has the WD8003E card.
