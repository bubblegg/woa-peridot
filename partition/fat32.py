"""An empty FAT32 file system as bytes: everything up to the end of the root directory; the rest of the partition needs no writing.
Why not let Windows format the start partition: on 4096-byte sectors one PC refused it on a virtual disk ("The parameter is incorrect", cause unknown), and here nothing depends on the PC.
usage, for tests: fat32.py <size in bytes> <first sector of the partition> <out file>"""
import os, struct, sys


def empty(sectors, hidden, label='ESP', size=4096):
    res, fats = 32, 2; fat = 1
    while (sectors - res - fats * fat + 2) * 4 > fat * size: fat += 1        # one sector per cluster
    clusters = sectors - res - fats * fat; name = label.encode().ljust(11)
    if not 65525 <= clusters < 0x0ffffff5: raise ValueError(f'{clusters} clusters: not a FAT32')
    b = bytearray(size); b[0:11] = b'\xeb\x58\x90MSDOS5.0'
    struct.pack_into('<HBHBHHBHHHII', b, 11, size, 1, res, fats, 0, 0, 0xf8, 0, 63, 255, hidden & 0xffffffff, sectors)
    struct.pack_into('<IHHIHH', b, 36, fat, 0, 0, 2, 1, 6); struct.pack_into('<BBB4s11s8s', b, 64, 0x80, 0, 0x29, os.urandom(4), name, b'FAT32   '); b[90:92] = b'\xeb\xfe'; b[510:512] = b'\x55\xaa'
    i = bytearray(size); struct.pack_into('<I', i, 0, 0x41615252); struct.pack_into('<IIII', i, 484, 0x61417272, clusters - 1, 3, 0); i[510:512] = b'\x55\xaa'
    r = bytearray(res * size); r[0:size] = b; r[size:2 * size] = i; r[6 * size:7 * size] = b; r[7 * size:8 * size] = i
    t = struct.pack('<III', 0x0ffffff8, 0x0fffffff, 0x0fffffff).ljust(fat * size, b'\0')
    return bytes(r) + t * fats + (name + b'\x08').ljust(size, b'\0')


if __name__ == '__main__': open(sys.argv[3], 'wb').write(empty(int(sys.argv[1]) // 4096, int(sys.argv[2])))
