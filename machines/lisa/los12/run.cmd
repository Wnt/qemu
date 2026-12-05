@echo off
cd /d "%~dp0"
rem Copyright (c) 2026 Natalia Portillo <claunia@claunia.com>
rem Lisa Office System 1.2 on a Lisa (lisa, the Lisa 1): 68000, 1 MB RAM, 720x364 screen, 5 MB ProFile, two Twiggy drives. See run.sh.
bin\windows-x86_64\qemu-system-m68k.exe ^
 -name "Lisa Office System 1.2 68000 LISA" ^
 -M lisa -m 1 ^
 -icount shift=11,align=on,sleep=on ^
 -global lisa-fdc.pram=pram.bin ^
 -drive file=profile.aif,if=ide,format=aaruformat ^
 -drive if=floppy,index=0 ^
 -drive if=floppy,index=1 ^
 -monitor stdio ^
 %*
