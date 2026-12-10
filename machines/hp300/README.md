# HP 9000/300 (hp9k370, hp9k380)

**TL;DR** `-M hp9k370` runs HP-UX 9.10 on an HP 9000/370 from HP's boot
ROM. The console is the serial card. `hpux910/run.sh` starts it.

## Machines

| Machine | CPU | Boot ROM | State |
|---|---|---|---|
| `hp9k370` | 68030 + 68882, 33 MHz | `hp9k370.rom` (1818-4416/4417) | HP-UX 9.10 boots to multi-user |
| `hp9k380` | 68040, 25 MHz | `hp9k380.rom` (1818-5062) | ROM boots the loader; HP-UX does not start yet |

RAM: up to `-m 256`, in whole MB (default 32). It ends at 0xffffffff.

## ROMs

None are in this source tree. `mkrom.sh` makes them from MAME's ROM sets:

    sh mkrom.sh hp9k370.zip hp9k380.zip OUTDIR

It writes `hp9k370.rom`, `hp9k380.rom` and `1820-4784.bin`. Give QEMU the
folder with `-L OUTDIR`.

## Devices

| Address | Device | Source |
|---|---|---|
| 0x000000 | Boot ROM, 128 KB | `hp300.c` |
| 0x420000 | Human interface: 8042 (runs HP's own firmware), HIL keyboard and mouse, MSM58321 clock, beeper | `hp300-hi.c`, `upi41.c` |
| 0x470000 | Internal HP-IB, TMS9914, select code 7 (no devices) | `hp300-hi.c` |
| 0x500000 | 98620C DMA, two channels | `hp98620.c` |
| 0x5f8000 | MC6840 timer, level 6 | `hw/timer/mc6840.c` |
| 0x690000 | 98644 serial (8250), select code 9, level 5: the console | `hp98644.c` |
| 0x6e0000 | 98265A SCSI (MB87030), select code 14, level 4 | `hp98265a.c` |
| 0x750000 | 98643 LAN (AM7990 LANCE), select code 21, level 5, only with `-nic ...,model=hp98643` | `hp98643.c` |

Disks and CD-ROMs: `-device scsi-hd,scsi-id=N` or `scsi-cd`. HP-UX names
SCSI ID N on select code 14 `/dev/dsk/cEdNs0` (minor 0x0eN000).

Network: `-nic user,model=hp98643`. HP-UX calls it `lan0`. With QEMU's
user network, give it 10.0.2.15 and the gateway 10.0.2.2. The MAC starts
with HP's 08:00:09.

Not done yet: graphics (98544 topcat, 98550 catseye).

## Notes

- Written from MAME's hp9k_3xx driver and its DIO cards (Sven Schnelle
  and others), the TI TMS9914, Fujitsu MB87030 and Motorola MC68030 manuals.
- The 98644 holds each byte it sends for one character time. With an
  8250 that is empty again at once, HP-UX's tty driver stops output after
  about 256 bytes.
- HP-UX uses the 68030's indirect page descriptors.
- The 98643 self-tests (ROM and kernel) loop frames back through the
  LANCE. The PCnet core does that as the LANCE does only with
  `lance_loop` set: no padding, the FCS as on the wire, forced collisions.
  The kernel also tests all 64 nibbles of the NOVRAM.
