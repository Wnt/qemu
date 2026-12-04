# Acorn Archimedes and Risc PC

<!-- Copyright (c) 2026 Natalia Portillo <claunia@claunia.com> -->

**TL;DR** `ro200a3000/run.sh` boots RISC OS 2.00 on `-M a3000`, the BBC
A3000, to the desktop from Acorn's ROM. The R140, A540, A5000 and Risc PC
machines are still being written.

## The machines

| Machine | CPU | Chips | State |
|---|---|---|---|
| `a3000` | `arm2` (also `arm250`, `arm3`) | MEMC1a, IOC, VIDC1a, WD1772, 6551, printer latch, PCF8583; ICS ideA IDE card (`ics-ide-rom=`) | RISC OS 2.00: desktop, floppy, hard disc, sound, serial, printer |

The CPUs are new in `target/arm`: `arm2`, `arm250` and `arm3` have only
the 26-bit modes and no MMU of their own (the MEMC translates, through
`include/hw/arm/ext-mmu.h`); `arm610`, `arm710` and `sa110` add the
32-bit modes. In a 26-bit mode R15 holds the PSR: see the commit
`target/arm: add the 26-bit Acorn-era cores` for what that changes.

## Kit

[ro200a3000/run.sh](ro200a3000/run.sh) and [run.cmd](ro200a3000/run.cmd)
start the kit `ro200a3000-lemu` (see [README.txt](ro200a3000/README.txt));
[release/mkrelease.sh](release/mkrelease.sh) packs it from the one build of
[../release](../release/README.md):

    sh release/mkrelease.sh ro200a3000 MEDIADIR STAGE/arm ro200a3000-lemu.tar.lz

`MEDIADIR` holds the ROMs, the CMOS, the hard disc and the floppies. They
are never committed: the kit gets them from there.

## Files

| File | Option | What it is |
|---|---|---|
| `riscos200.rom` | `-bios` | RISC OS 2.00, 512 KB (`ROM200` in the arcarc.nl archive) |
| `ics-ide.rom` | `-M a3000,ics-ide-rom=` | ICS ideA A3000 internal IDE card, IDEFS 3.06 (22 Apr 1993) |
| `cmos.bin` | `-drive if=mtd` | The PCF8583's 256 bytes: the `*Configure` settings |
| `hd.qcow2` | `-drive if=ide,index=0` | 500 MB IDE disc (1015/16/63), IDEFS drive 4, "IDEDisc4" |
| `floppies/apps1.adf` | | RISC OS 2.00 Applications Disc 1 (ADFS D) |
| `floppies/apps2.adf` | | Applications Disc 2 (ADFS D) |
| `floppies/extras.adf` | | Extras (ADFS E) |
| `floppies/support.adf` | | Support (ADFS D) |
| `floppies/icsutils.adf` | | ICS "IdeA Utilities 1991": !IDEFormat, !IDEIdent and others (ADFS E) |

The kit's CMOS is RISC OS 2's defaults, then `*Configure NoCaps`,
`FontSize 64K`, `Floppies 1`, `IDEFSDiscs 1`, `FileSystem IDEFS`,
`IDEFSDrive 4` and `Boot`. The desktop starts by itself (Language 3) in
mode 12, after `$.!Boot` on the hard disc has run.

The hard disc was made in LEMU with ICS's own tools: `!IDEFormat` from
the utilities disc, `*Configure IDEFSDiscs 1`, then the four RISC OS
floppies and the utilities copied on, laid out as RISC OS 2 hard discs
were: one `!System` and `!Fonts` in the root (the Extras disc's `!System`
merged into it), the rest of each disc in `Apps1`, `Apps2`, `Extras`,
`Support`, the utilities in `ICSUtils`, and `$.!Boot` (an Obey file that
runs `!System` and `!Fonts`) with the disc's boot option set to Run.

## Floppies

- Plain sector images (`.adf`): ADFS D and E (800 KB), F (1.6 MB), L
  (640 KB), M and S, and DOS 720 KB, told apart by size.
- Change discs with `change floppy0 FILE` in the monitor or the MCP
  `media` tool. A disc change shows on IOC IRQ B bit 4 and clears when
  the head moves with a disc in, as on the real drive.
- Copy-protected originals in other formats (APD, FDI, HFE) do not work.

## The ICS ideA IDE card

ICS (Ian Copestake Software) made ideA IDE cards for the A3000's internal
slot ("A3IN"). The ROM holds IDEFS and IDEFiler, so RISC OS 2 needs no
drivers on disc; `*Podules` shows it as podule 1, "IDE Interface". MAME
lacks it; Arculator has it (`ide_a3in.c`). The hardware was worked out
from the ROM's code:

- ROM: 2 KB pages shown one byte a word at the start of the card's IOC
  space (bank 4, slot 1); writes to +0 and +4 latch the page.
- IDE registers in the card's MEMC space at +&2000, &40 apart; the
  control block (alternate status) at +&2380; IRQ status bit 0 at +0.
- The data register is 8 bits wide on D16-D23: reading +0 reads the IDE
  word and gives its low byte, +4 the high byte; writing +4 holds the
  high byte, writing +0 the low byte and writes the word.
- Format with `!IDEFormat` from ICS's utilities disc (found on stardot:
  "IdeA Utilities 1991 ICS"), then `*Configure IDEFSDiscs 1` (IDEFS 3.06
  calls it that; the manual says `IDEDiscs`). The card takes discs up to
  1024 cylinders, 16 heads, 63 sectors (about 504 MB).
- ROMs of the card are in arcarc.nl's `ROMS/Podule/Baildon Electrions
  (unsorted)` (ICS A3IN 3v5 IDEFS 3.06, 3v6 IDEFS 3.14, A3IN3 IDEFS 3.13).

## Clock

The PCF8583 counts only the year modulo 4; RISC OS keeps the year in
CMOS &80 (RAM &C0, &C1) and steps it while the machine has power. At
power on LEMU loads the host's year there, as if the clock had kept
running.

## Serial and printer ports

- The 6551 (`hw/char/mos6551.c`) is in IOC bank 3 (`&033B0000`); its IRQ
  is IRQ B bit 2. It takes `-serial`, paced at the programmed baud rate.
- The printer port: data latch `&03350010`, strobe latch B bit 4, BUSY on
  IRQ A bit 0 (reads not busy), ACK on IRQ A bit 2 and control bit 6. A
  strobe sends the byte to `-parallel` and pulses ACK for 5 us.
- Checked with `*FX 3,1` (output copied to serial), `*FX 2,1` (input from
  serial) and `*FX 5,1` with Ctrl-B/Ctrl-C (printing). Bit layouts from
  RISC OS's `Hdr:IO.IOC-A1`.

## Known problems

- RISC OS 2 misses a key that is up again within a few centiseconds; the
  keyboard holds a release back until a key has been down for 50 ms.
- The MCP `debug-run` stops (breakpoints, exceptions) do not trigger on
  this machine yet; `debug-step` works. `-d exec,cpu -dfilter A..B` with
  `-accel tcg,one-insn-per-tb=on` shows the same.
- No Econet. The A3000 has no expansion cards to model.

## Tested

2026-12-04, Linux x86_64, from a copy of the kit's files:

- The desktop comes up a few seconds after QEMU starts.
- The Filer opens Applications Disc 1; `*Cat` lists the Extras disc
  after `change floppy0 floppies/extras.adf`.
- Zarch (Superior Software, 1987, an ADFS E disc) loads and runs its
  demo with 256 colours and sound. Ctrl-G beeps.
- The kit's hard disc boots: `$.!Boot` runs `!System` and `!Fonts` from
  IDEFS::4; 8 KB of random data saved to it reads back intact.

## Ground truth

- MAME `aa3000` (ROMs in "MAME 0.278 ROMs (merged)") runs the same ROM. It
  boots to the desktop; type into it from a Lua script through
  `manager.machine.ioport.ports[":keyboard:ROW.n"].fields[...]:set_value()`
  (`natkeyboard:post` does not reach this keyboard). A write tap on
  0x3200000-0x33fffff logs the IOC banks: bank 1 is the WD1772, bank 5 the
  latches.
- Arculator and RPCEmu sources describe the chips; RISC OS's own ADFS
  sources (the 1772 driver is `ADFS/s/Adfs15`) say what it expects.
