@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem OPENSTEP 4.2 on a NeXTstation Color (next-station-color): 68040, 32 MB RAM, 1120x832 screen with 4096 colours. See run.sh.
bin\windows-%arch%\qemu-system-m68k.exe ^
 -name "OPENSTEP 4.2 68040 NeXTstation Color" ^
 -M next-station-color -bios Rev_2.5_v66.bin ^
 -drive file=nvram.bin,format=raw,if=mtd ^
 -drive file=os42.qcow2,if=none,id=hd0,format=qcow2 ^
 -device scsi-hd,scsi-id=0,drive=hd0 ^
 -nic user,hostfwd=tcp:127.0.0.1:32423-:23 ^
 -monitor stdio ^
 %*
