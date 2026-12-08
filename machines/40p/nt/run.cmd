@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
bin\windows-%arch%\qemu-system-ppc.exe ^
 -name "Windows NT 4.0 POWERPC 40P" ^
 -M 40p -m 128 ^
 -bios fw/P12H0456.IMG ^
 -drive file=nvram.bin,if=none,id=nvram,format=raw -global isa-m48t59.drive=nvram ^
 -vga none -device s3-trio64,romfile=fw/gxt110p.bin ^
 -monitor stdio ^
 -nic none -netdev user,id=n0,hostfwd=tcp:127.0.0.1:46514-:514,hostfwd=tcp:127.0.0.1:46389-:3389 -device ne2k_isa,iobase=0x300,irq=5,netdev=n0 ^
 -drive if=floppy,index=0,id=fd0 ^
 -drive file=nt40.qcow2,if=none,id=hd0,format=qcow2 ^
 -device scsi-hd,drive=hd0,scsi-id=0 ^
 -drive if=none,id=cd0,media=cdrom,readonly=on ^
 -device scsi-cd,drive=cd0,scsi-id=3 ^
 %*
