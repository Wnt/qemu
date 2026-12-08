@echo off
cd /d "%~dp0"
rem the QEMU for x64 or ARM64 Windows
set arch=x86_64
if /i "%PROCESSOR_ARCHITECTURE%"=="ARM64" set arch=arm64
if /i "%PROCESSOR_ARCHITEW6432%"=="ARM64" set arch=arm64
rem HP-UX 9.07 on an HP 9000/715 (PA-7100LC): one CPU, 128 MB RAM. See run.sh.
bin\windows-%arch%\qemu-system-hppa.exe ^
 -name "HP-UX 9.07 PA-RISC 715 NNM" ^
 -machine 715 -m 128 ^
 -boot c -boot menu=off ^
 -drive if=scsi,bus=0,index=6,file=hpux907nnm.qcow2,format=qcow2 ^
 -nic user,model=lasi_82596,net=192.168.1.0/24,host=192.168.1.1,hostfwd=tcp:127.0.0.1:9733-192.168.1.208:23,hostfwd=tcp:127.0.0.1:9731-192.168.1.208:21 ^
 -monitor stdio ^
 %*
