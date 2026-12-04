@echo off
cd /d "%~dp0"
rem Arthur 1.20 on an Acorn Archimedes 420: ARM2, 2 MB RAM, an 800 KB floppy drive, a 20 MB ST506 hard disc. See run.sh.
bin\windows-x86_64\qemu-system-arm.exe ^
 -name "Arthur 1.20 ARM2 A420" ^
 -M a420 -m 2M -bios arthur120.rom ^
 -icount shift=7,align=on,sleep=on ^
 -drive file=cmos.bin,format=raw,if=mtd ^
 -drive file=hd.qcow2,format=qcow2,if=ide,index=0 ^
 -nic none ^
 -monitor stdio ^
 %*
