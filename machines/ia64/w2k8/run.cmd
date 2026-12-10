@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem Windows Server 2008 (R1, not R2) for Itanium-Based Systems SP2 on QEMU's Itanium 2 virtual PC: one CPU, 2 GB RAM. See run.sh.
rem The window is the screen. The terminal holds the QEMU monitor (Ctrl-A c).
bin\windows-%arch%\qemu-system-ia64.exe ^
 -name "Windows Server 2008 IA64 VPC" ^
 -M itanium2-vpc,nvram=nvram.bin -m 2G ^
 -serial mon:stdio ^
 -drive file=w2k8.qcow2,format=qcow2 ^
 -drive media=cdrom,readonly=on ^
 -nic user,hostfwd=tcp:127.0.0.1:6690-:3389 ^
 %*
