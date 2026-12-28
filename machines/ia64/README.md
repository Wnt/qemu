# Itanium (IA-64)

`qemu-system-ia64` runs Itanium guests. The target, the machines and the
EFI firmware come from github.com/syunnPC/qemu-system-ia64.

| Guest | Machine | Folder |
|---|---|---|
| HP-UX 11.31 | `hp-rx2660` | `hpux1131` |
| OpenVMS 8.4 | `hp-rx2660` | `vms84` |
| Windows Server 2003 SP2 | `itanium2-vpc` | `w2k3` |
| Windows Server 2008 SP2 (R1, not R2) | `itanium2-vpc` | `w2k8` |
| AIX 5.1 | `hp-i2000,firmware-base=auto,usb=off -vga ati` | `aix51` |
| HP-UX 11.20 | `hp-i2000,firmware-base=auto,usb=off` | `hpux1120` |

Each folder has a `run.sh` for a ready-to-run disk next to it.
`release/mkrelease.sh` packs a folder into a kit: see `../release/README.md`.

- Give each VM its own NVRAM file: `-M hp-rx2660,nvram=nvram.bin`. Without
  `nvram=`, the boot options an installed system adds are lost when QEMU
  exits.
- With `-vga none`, the HP-UX and OpenVMS consoles are on the serial port.
- HP-UX with CDE: the console is on the ES1000 (the kernel's ITE) until X
  starts. X needs a USB mouse, not the tablet:
  `-use-usb-mouse-instead-of-tablet`, and the `UsbBootMouse` kernel module.
  Add `-vga ati -global ati-vga.guest_hwcursor=true`: QEMU then draws the
  pointer, and it does not jump. The `-global` alone turns the card off.
  For a login on the serial port too, add to `/etc/inittab`:
  `ser0:234:respawn:/usr/sbin/getty -h tty2p0 console`.
  `firmware-console=serial` puts the console on the serial port instead:
  then remove the `ser0` line, or two logins share the port.
- OpenVMS with DECwindows (CDE): `-vga ati -global ati-vga.guest_hwcursor=true`
  and `-use-usb-mouse-instead-of-tablet`. The VMS console (OPA0) is then the
  screen: the boot text in blue, then the login. VMS then has no login on the
  serial port: use telnet. Screen size: `decw$xsize_in_pixels == 1280` and
  `decw$ysize_in_pixels == 1024` in `SYS$MANAGER:DECW$PRIVATE_SERVER_SETUP.COM`.
  DECwindows needs the DW-MOTIF licence (PAK).
- HP-UX idle CPU: `kctune idle_cpu_hint_enable=1` in the guest. The idle
  loop then calls PAL_HALT_LIGHT, and QEMU halts the vCPU until the next
  interrupt. An idle guest uses about 6% of a host core instead of 100%.
- AIX 5.1 with CDE: `-vga ati` (Rage 128 Pro) and `usb=off`. AIX has no
  driver for the i2000's USB, so keys and mouse must go to PS/2.
  Screen size: `chdev -l rage0 -a monitor_type=Other -a Other=1280x1024@60Hz -P`,
  then reboot (`lsattr -Rl rage0 -a Other` lists the sizes).
- AIX 5.1 idle CPU: AIX's idle loop (`waitproc`) never halts, and it has no
  tunable for it. QEMU knows the loop by its address and bytes, and halts the
  vCPU there until the next interrupt. An idle AIX then uses about 3% of a
  host core instead of 100%. `-global ia64-cpu.guest-idle=off` turns it off.
- Windows Server 2003 runs only on `itanium2-vpc`: it has no driver for the
  rx2660's SAS controller.
- Windows Server 2008 install: the DVD shows "Press any key to boot from CD"
  only on the VGA screen. Without a key, the firmware says "No bootable image
  found". A key on the serial port also works.
- AIX 5.1 network: AIX has no driver for the i2000's Intel 82559.
  `-nic user,model=pcnet` puts IBM's 10/100 Mbps Ethernet PCI Adapter
  (23100020, an AMD Am79C971) in its slot. Install the driver from CD 1:
  `installp -acgXd /dev/cd0 devices.pci.23100020`, then `cfgmgr`.
- HP-UX 11.20 has no X server: HP shipped none for this release. CDE runs on
  an X server on the host, with the fonts from HP-UX's font server: see
  `hpux1120/README.txt`.

## Firmware

`pc-bios/ia64-firmware.bin` is built from `roms/ia64-firmware` with
`build-firmware.sh` (Docker). It has no HP or Intel code.
