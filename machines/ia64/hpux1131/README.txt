HP-UX 11i v3 (B.11.31) for Itanium on QEMU's HP rx2660 (one Itanium 2 CPU, 4 GB, LSI SAS disk, Broadcom BCM5704 network, ATI ES1000 graphics, serial console)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or arm64).
HP-UX boots by itself in about 3 minutes. The window shows the boot, then the CDE login: log in as root, no password. The terminal shows the firmware and the boot loader, then a login of its own ("Console Login:"). Or telnet 127.0.0.1 6423.
When idle, HP-UX halts the CPU (kctune idle_cpu_hint_enable=1), so QEMU uses little host CPU.
Installed: HP-UX 11i v3 Data Center Operating Environment (B.11.31.2005, the May 2020 release), with CDE. HP Integrity VM is not installed. GNU tools: gcc/g++ 4.7.2 in /usr/local/ia64/bin; bash 5.2, gmake 4.4.1, binutils, coreutils 9.5, bison, flex, m4, autoconf, perl 5.34, xz, lzip, bzip2, gzip, screen, 7za, lsof, ncftp, hexedit, tcl/tk, nedit and rdesktop in /usr/local/bin. These folders are at the end of the PATH, so the HP-UX tools come first.
Click in the window to use the mouse. Ctrl-Alt-G lets it go.
Ctrl-A c switches to the QEMU monitor and back. Ctrl-A x stops QEMU at once.
Network is QEMU user mode NAT. HP-UX has the fixed address 10.0.2.15 (hostname lemu64), the gateway 10.0.2.2 (the host) and the DNS server 10.0.2.3. telnet: 127.0.0.1 port 6423. ssh: 127.0.0.1 port 6422, after you give root a password (passwd). Both listen on 127.0.0.1 only.
To halt, run shutdown -h -y 0 as root. This takes about 5 minutes, then QEMU ends by itself.
The CD-ROM drive is empty. To use a CD: in the QEMU monitor, info block shows the drive's name; then change NAME file.iso.
The firmware is LEMU's own EFI firmware (bin/share/qemu/ia64-firmware.bin). nvram.bin keeps its boot options.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-ia64" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard, mouse and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-ia64 --version names the commit. Notes on Itanium in QEMU: machines/ia64/README.md there.
