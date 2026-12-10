Power MachTen 4.1.4 (Tenon Intersystems, 1999) on Mac OS 9.2.2, on QEMU's Power Mac G4 (mac99: 512 MB, 1024x768 with millions of colours, IDE disk, Sun GEM Ethernet)

Run ./run.sh (macOS 26+ arm64 or 13+ x86_64, Linux x86_64/aarch64 with glibc 2.34+ and X11/XWayland) or run.cmd (Windows 10+ x64 or arm64).
MachTen is 4.4BSD UNIX on a Mach kernel that runs as a Mac program. OpenBIOS starts Mac OS 9.2.2, Mac OS starts MachTen, and within a minute the MachTen Console window shows a login prompt.
Log in as root, password MachTen: in the MachTen Console window, with telnet localhost 41823, or with ftp localhost 41821. Both ports listen on this computer only. If telnet shows no login prompt, press Return; right after a start, connect again if nothing comes. The Mac OS Finder stays usable next to MachTen.
Installed: gcc and g++ 2.8.1, gdb, gmake, perl 5.005, tcsh, ssh 1, and X11R6 in /usr/X11R6 with XMachTen, an X server that draws on the Mac screen, the window managers AfterStep, mwm, olvwm and twm, and xterm, nedit, xv, xearth, xsnow and NCSA Mosaic.
Also in /usr/local/bin, which is first in root's PATH: bash 2.05b, pico 4.9, ue (MicroEMACS 4.0), less 382, zip 3.0, unzip 5.52, joe 1.0.8, bzip2 1.0.8 and screen 4.0.3. The old bash 1.14.6 (/bin) and bzip2 0.1 (/usr/bin) stay. The old bash can freeze the Mac in configure scripts: use the new bash, or CONFIG_SHELL=/bin/sh. These programs, their source and how they were built: https://files.42718.net/mirror/tenox/os/machten/apps/
X11: log in at the MachTen Console window, then type startX in the terminal window that opens: XMachTen starts with AfterStep and an xterm. X clients also run from telnet with DISPLAY=:0, but startX from telnet hangs the VM.
Click in the QEMU window to grab the mouse; Ctrl-Alt-G (Ctrl-Option-G on a Mac) lets it go.
CD-ROM: CD=/full/path/file.iso ./run.sh puts a CD in the second IDE channel.
Extra QEMU options are passed through, e.g. ./run.sh -display vnc=127.0.0.1:1.
The terminal holds the QEMU monitor. quit there stops QEMU at once.
Network is QEMU user mode NAT on 192.168.1.0/24: Mac OS gets 192.168.1.15 by DHCP (TCP/IP control panel), the host side is 192.168.1.10, and QEMU is the gateway and DNS at 192.168.1.1. MachTen uses Open Transport, so it reaches the Internet too.
MachTen's licence is tied to the network card's address. With QEMU's default address it is ready; with another mac= MachTen asks for its licence number at start: 1-5-11-3fff99eff-2418048-95-4MT.
Shut down with halt as root: MachTen quits, Mac OS shuts down and QEMU exits. After X has run, halt (and File > Quit) hangs: type sync, then quit in the QEMU monitor. At the next start, press Return at the Disk First Aid note, and MachTen checks its disks. Don't use Restart in the Finder: it hangs in OpenBIOS.
macOS: if the binary is blocked, run xattr -cr . in this folder.

AI agents (macOS, Linux): in this folder, claude mcp add lemu -s user -- "$PWD/bin/macos-arm64/qemu-system-ppc" -mcp-bridge (on an Intel Mac bin/macos-x86_64, on Linux bin/linux-x86_64 or bin/linux-aarch64) lets an agent such as Claude Code see the screen and use the keyboard, mouse and serial ports of the running VM. See MCP.md in the QEMU source.
QEMU source: https://github.com/tenox7/lemu branch master (GPLv2, see bin/COPYING). qemu-system-ppc --version names the commit.
