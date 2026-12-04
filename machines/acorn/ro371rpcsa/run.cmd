@echo off
cd /d "%~dp0"
rem RISC OS 3.71 on an Acorn Risc PC with StrongARM: SA-110, 16 MB RAM, 2 MB VRAM, VIDC20, a 1.6 MB floppy drive, a 2 GB IDE hard disc and an IDE CD-ROM drive. See run.sh.
bin\windows-x86_64\qemu-system-arm.exe ^
 -name "RISC OS 3.71 SA-110 RISC PC" ^
 -M riscpcsa -m 16M -bios riscos371.rom ^
 -drive file=cmos.bin,format=raw,if=mtd ^
 -drive file=hd.qcow2,format=qcow2,if=ide,index=0 ^
 -drive if=ide,index=1,media=cdrom ^
 -nic user,model=ether3 ^
 -monitor stdio ^
 %*
