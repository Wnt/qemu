@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
qemu\windows-%arch%\qemu-system-mips64el.exe ^
 -name "Windows NT 4.0 MIPS JAZZ" ^
 -M magnum -m 128 ^
 -icount shift=3,align=on ^
 -bios NTPROM.RAW ^
 -global ds1225y.filename=nvram.bin ^
 -rtc base=1995-07-08T11:12:13,clock=vm ^
 -monitor stdio ^
 -nic user,hostfwd=tcp:127.0.0.1:47514-:514,hostfwd=tcp:127.0.0.1:47389-:3389 ^
 -drive file=nt40.qcow2,if=none,id=hd0,format=qcow2 ^
 -device scsi-hd,drive=hd0,scsi-id=0 ^
 %*
