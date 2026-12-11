# sun4u (Ultra 5/10 class)

**TL;DR** `-M sun4u` with a patched OpenBIOS
([../openbios](../openbios/README.md)). LEMU fixes the interrupt status of
the built-in IDE controller, which Solaris 10 needs, and two things
Solaris 7 needs: IDE commands while data waits, and the hme's PHY polling.
NetBSD boots from its CD as on QEMU.

## IDE interrupt status (cmd646)

- The cmd646 latches a drive's interrupt in its status bits (`MRDMODE`,
  mirrored in `CFR` and `ARTTIM23`) until the driver writes 1 to clear
  them. QEMU cleared them as soon as the drive dropped its interrupt line,
  which it does when the driver reads the drive's status.
- Solaris 10's `ata` driver reads the status first and then looks at the
  bits, so it printed `WARNING: Interrupt not seen after set_features` for
  every IDE device.
- LEMU keeps the bits until they are cleared (`hw/ide/cmd646.c`). The PCI
  interrupt line still follows the drive: driving it from the bits instead
  hangs Linux and OpenBSD, which never clear them.

## Testing

- `tests/qtest/sun4u-cmd646-test.c` checks the bits and the line through
  the sabre. In a build with `sparc64-softmmu`:
  `QTEST_QEMU_BINARY=./qemu-system-sparc64 tests/qtest/sun4u-cmd646-test`
- `tests/functional/sparc64/test_netbsd.py` boots the NetBSD 11.1 CD from
  `ide-cd,bus=ide.1,unit=0` to the installer:
  `make check-functional-sparc64`.

## Solaris

Solaris also needs OpenBIOS fixes on sun4u: the virtual memory list, the
CPU's cache properties, the names of the PCI and ebus nodes, IDE drives
under their controller and more. `pc-bios/openbios-sparc64` is built with
them; [../openbios/README.md](../openbios/README.md) lists each patch with
the guest and the symptom it fixes. With QEMU's own image, Solaris panics
early in boot (`no nucleus hblk8 to allocate`, `BOP_ALLOC failed` or `VAC
too big!`).

## Solaris 7

- IDE: Solaris 7's `ata` driver sends IDENTIFY, reads the status but not
  the data, then sends the next command. QEMU ignores a command while data
  waits (DRQ), so each disk took two `timeout: abort request` messages and
  over a minute to probe. sun4u turns on the `cmd-during-drq` property of
  `ide-hd` (as the UnixWare 1.0 guests do on `pc`): the new command ends
  the old transfer.
- Network: the `hme` driver polls the PHY's status through the MIF and
  reads it from the upper half of the MIF status register. QEMU left it
  zero, so Solaris logged `Using Internal Transceiver` and `Link Up` every
  38 seconds. `hw/net/sunhme.c` now puts the polled register there.
- 64-bit kernel: OpenBIOS patch 0044. Without it the 64-bit kernel
  panicked with `map_prom: mapping conflict`; the 32-bit one
  (`-prom-env 'boot-file=kernel/unix'`) booted.
- Power button: OpenBIOS patch 0045 gives the power node its interrupt.
  Without it Solaris 7 printed `get_intrspec: Cannot match 14.7240.1`,
  and Solaris 10 (8 and 9 too, likely) asked init to power off at boot
  (`Power off requested from power button or SC`).
- Still logged at boot, harmless: `Out of range register specification
  from device node <8042>` and `kd_attach regs map setup 2nd failed`.
