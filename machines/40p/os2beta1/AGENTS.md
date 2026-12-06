# Agent guide for the OS/2 for PowerPC Beta 1 kit

- **Test-run logs in one place:** while porting this guest, every test VM
  run logs to `temp/os2b1/logs/` under fixed names (`com1.log`, `mon.log`,
  `int.log`, `scr-*.ppm`), with the previous run archived in `logs/archive/`,
  so anyone can watch live with `tail -f temp/os2b1/logs/com1.log`. The
  kit's own `run.sh` logs into its `logs/` folder (gitignored), i.e.
  `machines/40p/os2beta1/logs/com1.log`.
