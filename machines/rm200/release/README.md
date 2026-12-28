# MIPS kit release

Scripts that build the portable QEMU for the MIPS kits on macOS, Linux and
Windows, check that nothing is missing, and pack the kits. One build serves
all eight kits:

| Kit | Binary | Machine | Run scripts |
|---|---|---|---|
| nt31mips-lemu | qemu-system-mips64el | magnum (NT 3.1) | `machines/jazz/nt31` |
| nt4-jazz-lemu | qemu-system-mips64el | magnum (NT 4.0) | `machines/jazz/nt40` |
| nt351-jazz-lemu | qemu-system-mips64el | magnum (NT 3.51) | `machines/jazz/nt351` |
| nt4-rm200-lemu | qemu-system-mips64el | sni-rm200 (NT 4.0) | `machines/rm200/nt40` |
| nt351-rm200-lemu | qemu-system-mips64el | sni-rm200 (NT 3.51) | `machines/rm200/nt351` |
| nt4-rm200-smp-lemu | qemu-system-mips64el | sni-rm300, 2 CPUs (NT 4.0) | `machines/rm200/nt40smp` |
| nt4srv-rm300-smp4-lemu | qemu-system-mips64el | sni-rm300, 4 CPUs (NT 4.0 Server) | `machines/rm200/nt40srv` |
| sinixn545-lemu | qemu-system-mips64 | sni-rm200 (SINIX-N 5.45) | `machines/rm200/sinix545` |

## Build

Commit first: the scripts build the working tree. Linux and Windows copy it
without .git and pass the git id, so `--version` still names the commit.

Kits come from the one build in `../../release` (`buildall.sh`, then
`stage.sh`; give pack.sh `STAGE/mips` or the build's `OUT`). It makes all
six platforms: macOS arm64 and x86_64, Linux x86_64 and aarch64, Windows
x64 and arm64. A kit's `qemu/` folder has the same six folder names.

The scripts here build the two MIPS binaries alone, for three platforms
under older names (`linux-x64`, `windows-x64`), so pack.sh no longer
takes their output. They stay for quick tests and the feature check:

    OUT=/path/to/relbin
    sh build-mac.sh ../../.. $OUT
    sh build-linux.sh amd64 ../../.. $OUT
    sh build-windows.sh ../../.. $OUT

The binaries land in `$OUT/macos-arm64`, `$OUT/linux-x64` and
`$OUT/windows-x64`. Each script ends with the feature check and fails if
the check fails.

## Feature check

A guest that boots can still hide a missing window, silent sound or a
missing git id. The check catches those:

- `features.sh` lists what a binary has: displays, sound, network, disk
  formats, machines, devices, the monitor and the git id.
- `check.sh` compares the list with `required.txt` (must have, with the
  reason) and with `features/` (what the last release had). Anything the
  last release had and the new build lacks fails the check, unless
  `not-needed.txt` says why it is left out.
- After the user has tested a release, save its lists as the new baseline:
  `cp $OUT/macos-qemu-system-mips64el.features features/macos-qemu-system-mips64el.txt`,
  and the same for the other three (`$OUT/linux-x64-*.features` become
  `features/linux-*.txt`).
- The Windows build is not run. `build-windows.sh` checks the configure
  summary and the git id instead.

## Pack and test

    sh pack.sh KITDIR qemu-system-mips64el STAGE/mips nt31mips-lemu.tar.lz
    sh verify.sh WORKDIR nt31mips-lemu.tar.lz
    sh ltest.sh amd64 ubuntu:24.04 KITCOPY
    sh ltest.sh arm64 ubuntu:24.04 KITCOPY

- `KITDIR` is an unpacked kit (run.sh, run.cmd, README.txt, disk,
  firmware). `pack.sh` replaces its qemu/ folder, and puts in run.sh and
  run.cmd from the folder in the table above (run.cmd with Windows line
  ends). Change the run scripts there, not in the kit.
- README.txt lives in the kit, not here. Its first lines name the
  platforms: keep them in step with the six above.
- `verify.sh` runs the feature check on the Mac binary from the tarball.
- `ltest.sh` runs the Linux binary in a clean container: the feature check,
  then a 40 s boot. Use a copy of the kit, because the boot writes to the
  disk. Run it for amd64 and arm64.
- Then boot each kit on the Mac and look at every screen, not only the
  main one: on the NT 3.1 kit, screen 1 is the front panel LED and shows
  digits during boot.
