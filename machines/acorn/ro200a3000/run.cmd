@echo off
cd /d "%~dp0"
rem RISC OS 2.00 on a BBC A3000: ARM2, 4 MB RAM, VIDC1a, one 800 KB floppy drive. See run.sh.
bin\windows-x86_64\qemu-system-arm.exe ^
 -name "RISC OS 2.00 ARM2 A3000" ^
 -M a3000 -m 4M -bios riscos200.rom ^
 -drive file=cmos.bin,format=raw,if=mtd ^
 -drive file=floppies/apps1.adf,format=raw,if=floppy,index=0 ^
 -monitor stdio ^
 %*
