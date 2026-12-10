@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
qemu\windows-%arch%\qemu-system-mips64el.exe ^
 -name "Windows NT 4.0 MIPS RM200" ^
 -M sni-rm200,nvram=nvram-nt.bin ^
 -m 64 ^
 -icount shift=3,align=on ^
 -rtc base=localtime ^
 -bios "RM200C-NT-AM29F040@PLCC32.BIN" ^
 -monitor stdio ^
 -nic user,model=pcnet,hostfwd=tcp:127.0.0.1:41514-:514,hostfwd=tcp:127.0.0.1:41389-:3389 ^
 -drive file=nt40.hda,if=none,id=hd0,format=raw ^
 -device scsi-hd,drive=hd0,scsi-id=0 ^
 %*
