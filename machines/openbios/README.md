# OpenBIOS for sun4m

**TL;DR** `pc-bios/openbios-sparc32` is built from OpenBIOS at the commit of
`roms/openbios` with the patches in [patches/](patches). They fix the
default disk boot on the SPARCstation 5, Stop-A in a running guest, the
boot of Solaris 2.3 and 2.4, the console bell under Solaris and SunOS, the
sound card's interrupt on the SS-5 and SS-4, and Linux and NetBSD on the LX
and the Voyager. [build.sh](build.sh) makes the image again.
`pc-bios/openbios-sparc64` is still QEMU's image.

## What the patches fix

| Patch | Guest and symptom |
|---|---|
| 0001 esp: a selection timeout is no device | All guests: every empty SCSI target was listed as a device of type `UNKNOWN`, the disk on target 3 got only `disk3`, there was no `disk` alias, and the default boot (`disk:a disk`) failed with `No valid state has been set by load or init-program` |
| 0008 op_enter enters the prompt | Solaris and SunOS: Stop-A (L1-A), or a break on Solaris's serial console, turned the machine off (`abort, power off`). It now stops at the prompt, `go` resumes the guest, `boot` resets first |
| 0018 cs4231 `intr` 9 | Sound on the SS-5: the codec's node had `interrupts` 5 (SBus level 5, processor level 9) and `intr` 5 (processor level 5), so Solaris and SunOS 4 waited at different levels. It now gives level 9, as the SS-5's own PROM does |
| 0019 OBP words of the Solaris 2.1 to 2.4 boot block | The boot block of those releases is FCode that looks up words of the OpenBoot 2.x PROMs by name. It printed `(is ?` and stopped with `Unhandled Exception 0x00000009` |
| 0020 Forth heap inside the firmware's range | Solaris 2.3 and 2.4: `panic - kernel: can't remove OBP hole`. The heap was mapped right below `0xffd00000`, outside the range a Sun PROM keeps to |
| 0021 node 0 is the root node | Solaris 2.3: a data fault at `0xfffff000` right after its banner. The romvec's property operations answered -1 for node 0 |
| 0022 romvec calls with interrupts masked | Solaris 2.4: a data fault at address 0 in the firmware in two of four boots. An interrupt during a romvec call entered the Forth engine a second time |
| 0023 client: `call-method` with no return cells | A client that passes `nret` 0 had the cell after its argument array overwritten. Found with OpenBSD 8.0 on sun4u; generic code that sparc32 runs too |
| 0026 fb8: the screen blink ends | Solaris 2.x and SunOS 4.1.4 on a frame buffer console: on the first BEL the screen stayed inverted and the console hung. The blink waited on a counter that stands still once the guest has its own trap table |
| 0027 no APC node on the LX and the Voyager | Linux on `-M LX` and `-M Voyager` crashed the first time the CPU went idle (`Trap 0x07 ... while interrupts disabled`): its apc driver took the node of a chip those machines don't have |
| 0029 no CS4231 node where there is no codec | NetBSD 9.3 on `-M LX` panicked while it attached `audiocs0`. The node is now only on the SS-5 and the SS-4, the APC node only where QEMU has one |
| 0034 cs4231 `intr` 0x39 | Linux on the SS-5: it read `intr` 9 as software interrupt 9 and left SBus level 5 masked, so playback stopped after the first buffer (`EIO`). `0x39` is an SBus interrupt at level 9, as the Sun PROM encodes it |
| 0040 SRMMU tables from chunks of a larger heap | Solaris with 1 GB or more on the SS-20: `out of malloc memory (28)!`, then a kernel write fault in the firmware. Each 256-byte table took 512 bytes of a 256K heap |

Each patch header has the details. 0018 and 0034 go with the QEMU change
that raises the SS-5's CS4231 at SBus level 5 (`hw/sparc/sun4m.c`). One
without the other leaves SunOS 4 and Linux without the codec's interrupt.

The numbers and file names match another tree that carries the same
patches, and later patches keep their numbers from there. The gaps:

- **0002**, the cg3's FCode ROM for screens of any size, is
  [../sun4m/cgthree/cgthree.fs](../sun4m/cgthree/README.md) in LEMU.
- **0003 to 0007, 0009 to 0011, 0013 to 0017, 0024, 0025, 0030 to 0033, 0035
  to 0039, 0041 and 0042** are for sun4u and are not here yet.
- **0012** was dropped; 0030 replaces it.
- **0028** names the SPARCserver 600MP's `dma` and `lebuffer` nodes as
  SunOS 4.1.2 knows them. It needs QEMU changes to that machine that LEMU
  does not have yet.

## Rebuild

```sh
machines/openbios/build.sh
```

It clones OpenBIOS from the URL of `roms/openbios` in `.gitmodules`, checks
out the commit `roms/openbios` points at (the submodule need not be checked
out), applies the patches and builds in a `debian:13` container with
`gcc-sparc64-linux-gnu`, `fcode-utils` and `xsltproc`, then writes
`pc-bios/openbios-sparc32` and prints its SHA-256.

- The sparc32 build takes the patches whose names don't have `-sparc64-`.
- The build gets `../sun4m/cgthree/cgthree.fs` as `drivers/cgthree.fs`, and
  the script says whether the `QEMU,cgthree.bin` it makes is the same as
  `pc-bios/QEMU,cgthree.bin`. It does not write it;
  `../sun4m/cgthree/build.sh` does.
- `build.sh sparc64` builds `pc-bios/openbios-sparc64` the same way. With
  no sun4u patches here that only adds 0023 to QEMU's image, so the image in
  `pc-bios/` is left as it is.
- `pc-bios/openbios-ppc` is QEMU's image and is not touched.
- Without network in the container, give it a clone:
  `OPENBIOS_IMAGE=builder OPENBIOS_GIT=/w/openbios.git DOCKER_ARGS="-v vol:/w"`,
  where `vol` holds the clone and `builder` has the tools.

The image is not byte for byte reproducible: it holds its build date
(`Welcome to OpenBIOS v1.1 built on ...`).

When `roms/openbios` moves to a new commit, check that the patches still
apply and run the tests below.

## Testing

- `tests/functional/sparc/test_openbios.py` stops at the OpenBIOS prompt on
  the serial console and checks the device tree there: no device on an empty
  SCSI target and the `disk` alias (0001), the codec's `intr` (0018, 0034),
  and the slot 4 nodes per machine (0027, 0029). It needs no downloads and
  fails with QEMU's image: `make check-functional-sparc`.
- `prom-env-test` and `boot-serial-test` (`make check-qtest-sparc`) start
  OpenBIOS on every sun4m machine.
- No test here runs 0008, 0019 to 0022, 0026 or 0040: they need Solaris or
  SunOS as the guest.

To try another image, give it with `-bios`.
