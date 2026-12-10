HP-UX 9.10 on an HP 9000/370, for LEMU (QEMU)

Start: ./run.sh. The window is the system console: a 98550 colour display
with the HP-HIL keyboard and mouse. Log in as root; there is no password.
"init 4" starts the VUE desktop. GFX=none ./run.sh gives a serial console
on the terminal instead. To stop: /etc/shutdown -h -y 0, then close QEMU.
Ctrl-A C in the terminal switches to the QEMU monitor.
