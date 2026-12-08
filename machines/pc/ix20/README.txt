386/ix 2.0 (INTERACTIVE Systems Corporation, a Kodak company, 1988) on QEMU's ISA PC (486, 8 MB, VGA, 136 MB IDE disk)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or arm64).
386/ix is INTERACTIVE's UNIX System V/386 Release 3.2 for 386 PCs. It was installed here from its floppies.
386/ix boots by itself to the Console Login: prompt in a few seconds. Log in as root, no password. The console is the QEMU window, VGA text.
COM1: telnet localhost 20386 gives a second login (tty00 in 386/ix).
Installed: all of 386/ix 2.0 but TCP/IP. The core system, Software Development System (cc, as, ld, sdb, lex, yacc, make), Software Integration Tools, Kernel Configuration (idbuild), STREAMS, Basic Networking (UUCP), File Management, Help Utilities, Spell, Terminal Utilities, Text Processing Workbench 2.1, TEN/PLUS 2.2, the XENIX and 2 KB file systems, and VP/ix.
TEN/PLUS: INed, INTERACTIVE's full-screen editor, as on PC/IX: e FILE. Alt+D saves and exits.
VP/ix runs MS-DOS 3.30 under UNIX: type vpix on the console (not from telnet). The first DOS prompt shows ^@: press Backspace. Z: is the UNIX file system, C: is VP/ix's own DOS disk. GW-BASIC 3.22: \usr\vpix\dosbin\gwbasic. Type quit to go back to UNIX.
No network: TCP/IP for 386/ix 2.0 needs the MICOM-Interlan NP622A card, which QEMU does not have. UUCP works over the serial port. No X11: these floppies have none, so the console is text only.
The disk is 136 MB with an MFM-style geometry (1024 cylinders, 16 heads, 17 sectors): / 30 MB, /usr 45 MB, /usr2 45 MB, about 93 MB free.
The clock is the host's local time; 386/ix shows 2026 fine. Its time zone is EST5EDT: change TZ in /etc/TIMEZONE.
The terminal holds the QEMU monitor: change fd0 file.img inserts a 1.2 MB 5.25" floppy image.
Shut down: as root on the console (not from telnet), cd /; shutdown -y -g0 -i0. Wait for "The system is down.", then type quit at the (qemu) prompt.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-i386" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-i386 --version names the commit. LEMU added i8042.kbd-reply-us: the keyboard answers a command after 1 ms, as a real one does. With QEMU's answer at once, 386/ix's keyboard driver overwrites kernel memory and VP/ix crashes the system.
