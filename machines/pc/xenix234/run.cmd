@echo off
setlocal
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
if not defined VGA set VGA=cirrus
bin\windows-%arch%\qemu-system-i386.exe ^
 -name "SCO XENIX 386 2.3.4 486 PC" ^
 -M isapc,fd-bootchk=off -cpu 486 -m 16 ^
 -rtc base=localtime ^
 -vga %VGA% ^
 -drive file=xenix234.qcow2,if=none,id=hd0,format=qcow2 ^
 -device ide-hd,drive=hd0,bus=ide.0,unit=0,cyls=1015,heads=16,secs=63,bios-chs-trans=none ^
 -drive if=floppy,index=0,id=fd0 -global isa-fdc.fallback=144 ^
 -boot order=c,menu=off ^
 -serial null -serial msmouse ^
 -netdev user,id=n0,net=192.168.1.0/24,host=192.168.1.10,dns=192.168.1.1,hostfwd=tcp:127.0.0.1:26023-192.168.1.86:23,hostfwd=tcp:127.0.0.1:26514-192.168.1.86:514 ^
 -device wd8003,netdev=n0,iobase=0x240,irq=5 ^
 -monitor stdio ^
 %*
