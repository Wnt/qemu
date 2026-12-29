# The `museum` branch

This is the one QEMU that runs every QEMU machine of the computer museum
[Kernel Hive](https://kernelhive.fi). It is a merge of several lines of work
on top of a QEMU release, so that one build can start all of them.

| Part | Source |
|---|---|
| Base | QEMU 11.2.0 |
| Old workstations, PReP, Lisa, NeXT, MIPS, Alpha and much more | [tenox7/lemu](https://github.com/tenox7/lemu), merged with its history |
| Power Mac G5 | [cat7/qemu](https://github.com/cat7/qemu), branch `G5-openbios`, merged with its history |
| Museum patches | the commits after the two merges |

The museum commits do these things:

- **Pointer that lands where the visitor clicks**, without a guest driver:
  `kh-ramabs` writes the position into guest memory (`ps2-resync=on` is for a
  PS/2 driver that loses its place in the packets, as in Rhapsody), the HP Artist card steers
  its hardware cursor, ADB queues button presses, and `gallery-hid-pci` is a
  small input device for guests that have a driver for it.
- **Snapshots that work**: `loadvm` into a fresh process for hppa, ppc, the
  Power Mac G5, the ISA Cirrus card and rtl8139. Sections that the Proxmox VE
  build of QEMU writes into a snapshot are read and dropped.
- **Speed for PowerPC**: single precision on the host's FPU, and translated
  code that is kept when the guest changes address space.
- **Speed for SPARC**: translations that outlive the 64 entries of an
  UltraSPARC II and a change of context, and a direct lookup of the next block.
- **A reset that keeps the translations**: `-accel tcg,keep-tbs=on`. A `loadvm`
  drops only the translated code of pages whose contents it changed, so a
  machine that is reset to one snapshot all day is quick from the start. Off by
  default; ppc and mips must not use it.
- **Devices**: a Matrox MGA G200 for AIX 4.3 (`-vga mga`), the Screamer
  sound chip on `mac99`, and `usb-modem`, a CDC ACM modem whose line is a
  character device. It can be migrated.
- **HP Color LaserJet MFP M477** (`-M hp-neptune`): the printer's own SoC, with
  panel, scanner, fax modem and print pipeline. It needs a firmware that this
  tree does not have.
- **KVM for old systems**: `-accel kvm,lenient-msrs=on`. An MSR that KVM does
  not know reads as 0 instead of faulting in the guest, for this machine alone.
- **A checkpoint saved under TCG loads under KVM**: the busy bit of the task
  register, the level of the timer's line in the PIC, and XSTATE_BV, without
  which KVM clears the FPU.
- **Port I/O of old drivers under KVM costs less**: a string instruction finds
  its port once, and the Cirrus card maps its bank window only when the guest
  has stopped moving it.
- **ET4000 and standard VGA under KVM**: the bank window is host memory of its
  own, a second mapping of the video memory, and a bank switch moves that
  mapping instead of a KVM memory slot. X draws 4 to 44 times faster on the
  ET4000, and PC/GEOS redraws a window in 0.3 s instead of 3 s.
- **sb16,reset-irq=off**: no interrupt pulse at a DSP reset, for Rhapsody.
- **AC97** lets go of its interrupt line when only bits with their interrupt
  disabled are left. BeOS R5 hung in its first sound without this.
- **Hooks in TCG** for a board that models its bus and caches cycle by cycle.
  They do nothing unless a machine asks for them.

## Left out on purpose

- Sun's OpenBoot firmware. LEMU carries images of it; this branch does not,
  neither in the tree nor in its history. Machines that need one take it from
  a local file.
- From the G5 branch: the ATI R350 card, CD audio, the changes to USB OHCI,
  9pfs, audio, the user interface, networking and the parts for macOS and
  Windows hosts. LEMU or QEMU has its own version of most of them.

- From the printer: its firmware, the delta-row codec
  (`hw/misc/hp-neptune-delta-codec.c.inc`), the list of busy-wait loops and the
  tests that replay the firmware's drivers. A build that has the codec puts it
  in that place.

## Building

`scripts/provision/build-museum-qemu.sh` in
[Wnt/kernel-hive](https://github.com/Wnt/kernel-hive) has the configure flags
and the library versions.
