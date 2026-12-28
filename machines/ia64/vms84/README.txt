OpenVMS 8.4 for Integrity (Itanium) on QEMU's HP rx2660 (one Itanium 2 CPU, 4 GB, LSI SAS disk, Broadcom BCM5704 network, ATI ES1000 graphics, USB keyboard and mouse)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or arm64).
VMS boots by itself in about 1 minute. The window shows the boot text, then the DECwindows (CDE) login at 1280x1024: log in as SYSTEM, password PASSWORD. Or telnet 127.0.0.1 6623. The terminal shows only the firmware: VMS has no login there.
Installed: HP OpenVMS I64 V8.4 with TCP/IP Services V5.7 ECO5, DECwindows Motif V1.7, SSL, Kerberos, CDSA, Availability Manager and WBEM. Compilers and tools: HP C 7.3, C++ 7.4, Fortran 8.2, COBOL 3.0, BASIC 1.7, Pascal 6.1, DECset 12.8 (CMS, MMS, LSE, PCA, SCA, DTM), DATATRIEVE 7.3.
Apps, as DCL commands: MOZILLA (HP Secure Web Browser 1.7-13), VIM and GVIM (Vim 8.2), XPDF (Xpdf 3.04), PYTHON (Python 3.8.2, no ssl module), ARCHAIC (Archaic 0.14, a web browser through WRP: ARCHAIC 10.0.2.2:8080 for a WRP on this computer), ZIP, UNZIP, GZIP.
HP hobbyist licences (PAKs) are loaded. They ended on 26-AUG-2020, so the VMS clock is set to 2013. Do not set the real date.
Click in the window to use the mouse. Ctrl-Alt-G lets it go.
Ctrl-A c switches to the QEMU monitor and back. Ctrl-A x stops QEMU at once.
Network: EWA0 (Broadcom BCM5704) on QEMU user mode NAT. TCP/IP Services gets 10.0.2.15 by DHCP, the gateway 10.0.2.2 (the host) and the DNS server 10.0.2.3. telnet: 127.0.0.1 port 6623, which listens on 127.0.0.1 only.
To halt: @SYS$SYSTEM:SHUTDOWN 0 STOP NO YES LATER NO POWER_OFF in a DECterm or over telnet, then answer YES. QEMU then ends by itself.
The CD-ROM drive is empty. To use a CD: in the QEMU monitor, info block shows the drive's name; then change NAME file.iso.
The firmware is LEMU's own EFI firmware (bin/share/qemu/ia64-firmware.bin). nvram.bin keeps its boot options.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-ia64" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard, mouse and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-ia64 --version names the commit. Notes on Itanium in QEMU: machines/ia64/README.md there.
