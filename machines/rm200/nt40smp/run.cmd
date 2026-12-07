@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
qemu\windows-%arch%\qemu-system-mips64el.exe ^
 -name "Windows NT 4.0 MIPS RM300" ^
 -M sni-rm300,nvram=nvram-smp.bin,scsi-delay=0 ^
 -smp 2 ^
 -m 64 ^
 -rtc base=localtime ^
 -accel tcg,thread=multi ^
 -bios "RM200C-NT-SMP.BIN" ^
 -monitor stdio ^
 -nic user,model=pcnet,hostfwd=tcp:127.0.0.1:42514-:514,hostfwd=tcp:127.0.0.1:42389-:3389 ^
 -drive file=nt40-smp.hda,if=none,id=hd0,format=raw ^
 -device scsi-hd,drive=hd0,scsi-id=0 ^
 %*
