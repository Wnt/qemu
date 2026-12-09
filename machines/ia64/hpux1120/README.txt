HP-UX 11i Version 1.5 (B.11.20) for Itanium on QEMU's HP i2000 workstation (one Itanium CPU, 2 GB, QLogic 12160 SCSI disk, IDE CD-ROM, Intel 82559 network, NVIDIA Quadro2 Pro text console)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or arm64).
HP-UX boots by itself in about 5 minutes. The window is the HP-UX console: log in as root, no password. Or telnet 127.0.0.1 6723.
HP-UX 11.20 was the first HP-UX for Itanium (2001). It runs most PA-RISC programs for HP-UX up to 11i without a recompile, through Aries, HP's PA-RISC emulator.

CDE: HP-UX 11.20 has no X server (HP: no local graphics in this release). CDE and X programs show on an X server on this computer that listens on TCP (on macOS XQuartz, on Windows VcXsrv, on Linux Xorg):
  1. On this computer: xset +fp tcp/127.0.0.1:7100 (the CDE fonts come from HP-UX's font server).
  2. In HP-UX (telnet): export DISPLAY=10.0.2.2:0 (for display :0 here), then /usr/dt/bin/Xsession & for the CDE desktop (it takes about 5 minutes), or start any X program.
  Tested with Xvfb from XQuartz: Xvfb :1 -listen tcp -screen 0 1280x1024x24, then DISPLAY=10.0.2.2:1.

Installed: the Install CD (core OS on a whole-disk VxFS, CDE, KernDevKit), the Apps CD (OpenGL and 3D API kit, Netscape 4.77, Apache 1.3.12, Java 2 SDK 1.3, Object COBOL, Software Transition Kit 1.7), the SDK CD (HP C B.11.20, aC++ A.05.30, Fortran 90 v2.5, X11/Motif dev kit, WDB, Caliper, CXperf, GlancePlus, MeasureWare, HP-MPI, MLIB), Instant Information (books in /opt/hpii_books). bash and GNU make in /usr/local/bin.
Software Transition Kit (/opt/STK): scansummary and scandetail find the APIs that changed in your C, C++, Fortran and COBOL sources. scandetail -o text file.c prints the report.
Cross Development Kit (/opt/xdk-ia64): HP's C, aC++ and Fortran 90 compilers for Itanium that run on PA-RISC HP-UX 11. They are PA-RISC programs, so here they run through Aries and make Itanium programs: X=/opt/xdk-ia64; $X/opt/ansic/bin/cc -tc,$X/opt/ansic/lbin/ccom -tl,$X/usr/ccs/bin/ld -o hello hello.c
PA-RISC programs to try, in /opt/parisc: Internet Explorer 5 for UNIX (ie5/bin/iexplorer, starts in about 4 minutes), NCSA Mosaic 2.7b4 (bin/Mosaic), SimCity 2.17 (cd SimCity; ./SimCity, needs an 8-bit X display: Xvfb ... -screen 0 1280x1024x8), battalion (cd battalion; ./battalion, needs GLX: Xvfb +iglx). SAM (sam) and Netscape 4.77 (/opt/netscape/netscape) are PA-RISC programs too. PA-RISC programs start slowly: about a minute.
Known: PA-RISC programs cannot look up host names here: give them IP addresses.
Idle CPU: HP-UX 11.20 never halts the CPU when it is idle, so QEMU always uses one full host core.
Ctrl-A c switches to the QEMU monitor and back. Ctrl-A x stops QEMU at once.
Network is QEMU user mode NAT. HP-UX has the fixed address 10.0.2.15 (hostname hpux1120), the gateway 10.0.2.2 (this computer) and the DNS server 10.0.2.3. telnet: 127.0.0.1 port 6723. The X font server: 127.0.0.1 port 7100. Both listen on 127.0.0.1 only.
To halt, run shutdown -h -y 0 as root on the console (not from telnet). This takes about 5 minutes, then QEMU ends by itself.
The CD-ROM drive is empty. To use a CD: in the QEMU monitor, info block shows the drive's name; then change NAME file.iso. In HP-UX: mount -F cdfs -o ro /dev/dsk/c1t0d0 /cdrom
The firmware is LEMU's own EFI firmware (bin/share/qemu/ia64-firmware.bin). nvram.bin keeps its boot options.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-ia64" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard, mouse and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-ia64 --version names the commit. Notes on Itanium in QEMU: machines/ia64/README.md there.
