#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Zero the free allocation blocks of the HFS volume (Mac OS Standard) in an
# Apple-partitioned raw disk image, before a kit is packed. Free = clear bit in
# the volume bitmap. Run it on a copy, after Mac OS was shut down cleanly (it
# checks the "unmounted" bit). MachTen 2.3 keeps all its UNIX files on HFS, so
# this zeroes the old data of deleted files and logs.
# Without --write it only counts.
# usage: python3 -I hfszero.py IMAGE [--write]
import struct, sys

def main():
    path = sys.argv[1]
    write = '--write' in sys.argv[2:]
    f = open(path, 'r+b' if write else 'rb')
    f.seek(0)
    if f.read(2) != b'ER':
        sys.exit('no Apple partition map (no ER block 0)')
    part = None
    n = 1
    while True:
        f.seek(512 * n)
        b = f.read(512)
        if b[:2] != b'PM':
            break
        mapblks, start, count = struct.unpack('>III', b[4:16])
        ptype = b[48:80].split(b'\0')[0].decode('latin-1')
        print('partition %d: %s start %d count %d' % (n, ptype, start, count))
        if ptype == 'Apple_HFS':
            part = (start, count)
        n += 1
        if n > mapblks:
            break
    if not part:
        sys.exit('no Apple_HFS partition')
    base = part[0] * 512
    f.seek(base + 1024)
    mdb = f.read(512)
    sig, = struct.unpack('>H', mdb[0:2])
    if sig != 0x4244:
        sys.exit('no HFS MDB (signature %04x)' % sig)
    vbmst, = struct.unpack('>H', mdb[14:16])
    nmalblks, = struct.unpack('>H', mdb[18:20])
    alblksiz, = struct.unpack('>I', mdb[20:24])
    alblst, = struct.unpack('>H', mdb[28:30])
    freebks, = struct.unpack('>H', mdb[34:36])
    atrb, = struct.unpack('>H', mdb[10:12])
    print('blocks %d of %d bytes, start sector %d, bitmap sector %d, free %d, attrib %04x'
          % (nmalblks, alblksiz, alblst, vbmst, freebks, atrb))
    if not atrb & 0x0100:
        sys.exit('volume was not unmounted cleanly (attrib bit 8 clear)')
    f.seek(base + vbmst * 512)
    bm = f.read((nmalblks + 7) // 8)
    free = [i for i in range(nmalblks) if not bm[i >> 3] & (0x80 >> (i & 7))]
    print('free in bitmap %d' % len(free))
    if len(free) != freebks:
        sys.exit('bitmap free count %d != MDB free count %d' % (len(free), freebks))
    if not write:
        return
    zero = bytes(alblksiz)
    for i in free:
        f.seek(base + alblst * 512 + i * alblksiz)
        f.write(zero)
    f.close()
    print('zeroed %d blocks, %d MB' % (len(free), len(free) * alblksiz >> 20))

main()
