@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem HP-UX 11i Version 1.5 (B.11.20) on an HP i2000: one Itanium CPU, 2 GB RAM. See run.sh.
rem The window is the HP-UX console. CDE needs an X server on this computer: see README.txt.
rem Ctrl-A c = QEMU monitor, Ctrl-A x = quit.
rem Network: QEMU NAT, telnet 127.0.0.1 6723. Port 7100 is the HP-UX X font server.
bin\windows-%arch%\qemu-system-ia64.exe ^
 -name "HP-UX 11.20 IA64 I2000" ^
 -M hp-i2000,nvram=nvram.bin,firmware-base=auto,usb=off -m 2G ^
 -serial mon:stdio ^
 -drive file=hpux1120.qcow2,format=qcow2 ^
 -drive media=cdrom,readonly=on ^
 -nic user,hostfwd=tcp:127.0.0.1:6723-:23,hostfwd=tcp:127.0.0.1:7100-:7000 ^
 %*
