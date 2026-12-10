@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem HP-UX 11i v1 (B.11.11) on an HP B160L (PA-7300LC): four CPUs, 512 MB RAM. See run.sh.
bin\windows-%arch%\qemu-system-hppa.exe ^
 -name "HP-UX 11i v1 PA-RISC B160L" ^
 -M B160L -smp 4 -m 512 ^
 -accel tcg,thread=multi,tb-size=512 ^
 -boot c -boot menu=off ^
 -drive if=scsi,bus=0,index=6,file=hpux11v1.qcow2,format=qcow2 ^
 -nic user,model=tulip,net=192.168.1.0/24,host=192.168.1.1,dhcpstart=192.168.1.109,hostfwd=tcp:127.0.0.1:11123-192.168.1.109:23,hostfwd=tcp:127.0.0.1:11122-192.168.1.109:22 ^
 -monitor stdio ^
 %*
