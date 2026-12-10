@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem HP-UX 11i v3 (B.11.31) for Itanium on an HP rx2660: one CPU, 4 GB RAM. See run.sh.
rem The window shows the boot, then the CDE login. The terminal has its own login.
rem Ctrl-A c = QEMU monitor, Ctrl-A x = quit. Click in the window for the mouse, Ctrl-Alt-G lets it go.
bin\windows-%arch%\qemu-system-ia64.exe ^
 -name "HP-UX 11.31 IA64 RX2660" ^
 -M hp-rx2660,nvram=nvram.bin -m 4G ^
 -vga ati -global ati-vga.guest_hwcursor=true ^
 -use-usb-mouse-instead-of-tablet -serial mon:stdio ^
 -drive file=hpux1131.qcow2,format=qcow2 ^
 -drive media=cdrom,readonly=on ^
 -nic user,hostfwd=tcp:127.0.0.1:6423-:23,hostfwd=tcp:127.0.0.1:6422-:22 ^
 %*
