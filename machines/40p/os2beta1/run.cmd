@echo off
cd /d "%~dp0"
if not exist logs mkdir logs
set ISO=os2-ppc-b1-cd1-os.iso
set NB=cd-nb.iso

rem hd0.raw holds the installed system. The Blast install writes an MBR
rem (bytes 55 AA at offset 510) at its fdisk step, so that signature tells
rem an empty disk from an installed one.
if not exist hd0.raw (
    powershell -NoProfile -Command "$f=[IO.File]::Create('hd0.raw');$f.SetLength(2GB);$f.Close()"
    echo hd0.raw: created a new empty 2 GB disk ^(the install will write it^)
)
for /f %%m in ('powershell -NoProfile -Command "$b=New-Object byte[] 2; $fs=[IO.File]::OpenRead((Resolve-Path hd0.raw)); $fs.Position=510; [void]$fs.Read($b,0,2); $fs.Close(); if ($b[0] -eq 0x55 -and $b[1] -eq 0xAA) {'boot'} else {'install'}"') do set MODE=%%m
if "%MODE%"=="boot" (
    if not exist %NB% powershell -NoProfile -Command "Copy-Item '%ISO%' '%NB%'; $z=New-Object byte[] 32768; $fs=[IO.File]::Open('%NB%','Open','ReadWrite'); $fs.Write($z,0,32768); $fs.Close()"
    set CDFILE=%NB%
    echo Booting the installed OS/2 from the HD ^(CD kept at scsi-id 3 as a non-bootable copy^).
) else (
    set CDFILE=%ISO%
    echo hd0.raw is empty: INSTALL MODE.
    echo The Blast utility on the screen asks 'Do you want to run fdisk and
    echo format (Y or N)?' and a WARNING - answer Y to both. When it says
    echo 'Install complete, Please turn computer off.', quit and run again.
)
start "" /min powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File os2beta1-com1.ps1
bin\windows-x86_64\qemu-system-ppc.exe ^
 -name "OS/2 PPC BETA1 40P 601" ^
 -M 40p -cpu 601 -m 128 ^
 -bios fw\P12H0456.IMG ^
 -drive file=nvram.bin,if=none,id=nvram,format=raw -global isa-m48t59.drive=nvram ^
 -global mc146818rtc.base_year=1900 ^
 -vga none -device s3-trio,model=1,vram_size_mb=2 ^
 -global lsi53c810.select-latency-us=200 -global lsi53c810.select-timeout=on ^
 -monitor stdio ^
 -chardev socket,id=com1,host=127.0.0.1,port=4556,server=on,wait=off,logfile=logs\com1.log -serial chardev:com1 ^
 -drive file=hd0.raw,if=none,id=hd0,format=raw ^
 -device scsi-hd,drive=hd0,scsi-id=6 ^
 -drive file=%CDFILE%,if=none,id=cd0,format=raw,readonly=on ^
 -device scsi-cd,drive=cd0,scsi-id=3 ^
 %*
