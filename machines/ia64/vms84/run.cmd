@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem OpenVMS 8.4 for Integrity (Itanium) on an HP rx2660: one CPU, 4 GB RAM. See run.sh.
rem The terminal is the VMS console (OPA0). Ctrl-A c = QEMU monitor, Ctrl-A x = quit.
bin\windows-%arch%\qemu-system-ia64.exe ^
 -name "OpenVMS 8.4 IA64 RX2660" ^
 -M hp-rx2660,nvram=nvram.bin -m 4G ^
 -nographic -vga none -serial mon:stdio ^
 -drive file=vms84.qcow2,format=qcow2 ^
 -drive media=cdrom,readonly=on ^
 -nic user ^
 %*
