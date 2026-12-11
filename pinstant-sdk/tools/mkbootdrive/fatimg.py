"""fatimg - build a small FAT12/FAT16 image holding files in its root folder.

Used by mkbootdrive's boot.img (PLATFORM_PLAN.md 3a v1.9b: the Raspberry Pi
bootloader's boot_ramdisk loads boot.img / tryboot.img into RAM and boots
from it). Root folder only, long file names (VFAT LFN entries), files
stored contiguously, no partition table (a "superfloppy", which is what
boot_ramdisk expects). The size is rounded up to fit the files plus slack.

    from fatimg import build
    build('boot.img', [('config.txt', b'...'), ('kernel8.img', data)])

SPDX-License-Identifier: MIT
Copyright (c) 2026 The Pinstant SDK authors
"""
import struct

SECTOR = 512
CLUSTER_SECTORS = 8                 # 4 KB clusters
ROOT_ENTRIES = 512                  # 32 sectors of root directory
RESERVED = 4                        # boot sector + 3 spare (FAT12/16 need 1)
FAT_DATE = (2026 - 1980) << 9 | 1 << 5 | 1    # 2026-01-01: fixed, so images are reproducible


def _short_name(name, used):
    """An 8.3 name for the directory entry (unique; ~N tail if the name isn't 8.3)."""
    base, _, ext = name.upper().rpartition('.') if '.' in name else (name.upper(), '', '')
    ok = lambda s, n: len(s) <= n and all(c.isalnum() or c in '_-' for c in s)
    if ok(base, 8) and ok(ext, 3) and base and (base, ext) not in used:
        sn = (base, ext)
    else:
        b = ''.join(c for c in base if c.isalnum())[:6] or 'FILE'
        e = ''.join(c for c in ext if c.isalnum())[:3]
        for i in range(1, 100):
            sn = (f'{b}~{i}'[:8], e)
            if sn not in used:
                break
    used.add(sn)
    return sn[0].ljust(8).encode() + sn[1].ljust(3).encode()


def _lfn_entries(name, short11):
    chk = 0
    for c in short11:
        chk = ((chk >> 1) | ((chk & 1) << 7)) + c & 0xFF
    u = [ord(c) for c in name] + [0]
    u += [0xFFFF] * (-len(u) % 13)
    parts = [u[i:i + 13] for i in range(0, len(u), 13)]
    out = []
    for n, p in enumerate(parts, 1):
        seq = n | (0x40 if n == len(parts) else 0)
        out.append(struct.pack('<B', seq) + struct.pack('<5H', *p[:5]) + bytes([0x0F, 0, chk]) +
                   struct.pack('<6H', *p[5:11]) + b'\0\0' + struct.pack('<2H', *p[11:13]))
    return b''.join(reversed(out))


def _needs_lfn(name):
    """Anything but an upper-case 8.3 name keeps its exact spelling in LFN entries."""
    base, _, ext = name.rpartition('.') if '.' in name else (name, '', '')
    return name != name.upper() or name.count('.') > 1 or len(base) > 8 or len(ext) > 3


def build(path, files, label='PINSTANTBT', slack=64 << 10):
    """Write a FAT image with files = [(name, bytes)] in its root. Returns its size."""
    if len(files) > 60:
        raise ValueError('fatimg: too many files for the root folder')
    cs = CLUSTER_SECTORS * SECTOR
    data_clusters = sum(max(1, -(-len(d) // cs)) for _, d in files) + -(-slack // cs)
    fat16 = data_clusters >= 4085 - 16
    if fat16:
        data_clusters = max(data_clusters, 4085 + 16)      # stay clearly FAT16 for every reader
        if data_clusters > 65524:
            raise ValueError('fatimg: image too large for FAT16 with 4 KB clusters')
    fat_bytes = (data_clusters + 2) * 2 if fat16 else -(-(data_clusters + 2) * 3 // 2)
    fat_sectors = -(-fat_bytes // SECTOR)
    root_sectors = ROOT_ENTRIES * 32 // SECTOR
    first_data = RESERVED + 2 * fat_sectors + root_sectors
    total = first_data + data_clusters * CLUSTER_SECTORS
    img = bytearray(total * SECTOR)

    # boot sector (BPB)
    bs = struct.pack('<3s8sHBHBHHBHHHII', b'\xEB\x3C\x90', b'PINSTANT', SECTOR, CLUSTER_SECTORS, RESERVED, 2,
                     ROOT_ENTRIES, total if total < 65536 else 0, 0xF8, fat_sectors, 32, 64, 0,
                     total if total >= 65536 else 0)
    bs += struct.pack('<BBBI11s8s', 0x80, 0, 0x29, 0x50494E53, label.upper()[:11].ljust(11).encode(),
                      (b'FAT16   ' if fat16 else b'FAT12   '))
    img[:len(bs)] = bs
    img[510:512] = b'\x55\xAA'

    fat = [0] * (data_clusters + 2)
    fat[0], fat[1] = (0xFFF8, 0xFFFF) if fat16 else (0xFF8, 0xFFF)
    eoc = 0xFFFF if fat16 else 0xFFF
    root = bytearray()
    root += label.upper()[:11].ljust(11).encode() + bytes([0x08]) + bytes(20)   # volume label entry
    used, clus = set(), 2
    for name, data in files:
        n = max(1, -(-len(data) // cs)) if data else 0
        start = clus if data else 0
        for k in range(n):
            fat[clus + k] = clus + k + 1 if k < n - 1 else eoc
        if data:
            off = (first_data + (clus - 2) * CLUSTER_SECTORS) * SECTOR
            img[off:off + len(data)] = data
        clus += n
        short = _short_name(name, used)
        if _needs_lfn(name):
            root += _lfn_entries(name, short)
        root += short + struct.pack('<BBBHHHHHHHI', 0x20, 0, 0, 0, FAT_DATE, FAT_DATE, 0, 0, FAT_DATE,
                                    start, len(data))
    if len(root) > ROOT_ENTRIES * 32:
        raise ValueError('fatimg: root folder full')
    if fat16:
        fb = b''.join(struct.pack('<H', v) for v in fat)
    else:
        fb = bytearray()
        for i in range(0, len(fat), 2):
            a, b = fat[i], fat[i + 1] if i + 1 < len(fat) else 0
            fb += bytes([a & 0xFF, (a >> 8) | ((b & 0xF) << 4), b >> 4])
    for k in range(2):
        o = (RESERVED + k * fat_sectors) * SECTOR
        img[o:o + len(fb)] = fb
    ro = (RESERVED + 2 * fat_sectors) * SECTOR
    img[ro:ro + len(root)] = root
    with open(path, 'wb') as f:
        f.write(img)
    return len(img)


def read(path):
    """Read back {name: bytes} from an image made by build() (for tests)."""
    img = open(path, 'rb').read()
    ss, spc, res, nf, nroot, tot16, _, fsz = struct.unpack_from('<HBHBHHBH', img, 11)
    tot = tot16 or struct.unpack_from('<I', img, 32)[0]
    root_off = (res + nf * fsz) * ss
    first_data = res + nf * fsz + nroot * 32 // ss
    clusters = (tot - first_data) // spc
    fat16 = clusters >= 4085
    fat = img[res * ss:(res + fsz) * ss]

    def nxt(c):
        if fat16:
            return struct.unpack_from('<H', fat, c * 2)[0]
        v = struct.unpack_from('<H', fat, c * 3 // 2)[0]
        return v >> 4 if c & 1 else v & 0xFFF
    eoc = 0xFFF8 if fat16 else 0xFF8
    out, lfn = {}, []
    for i in range(nroot):
        e = img[root_off + i * 32:root_off + i * 32 + 32]
        if e[0] == 0:
            break
        if e[11] == 0x0F:
            u = struct.unpack_from('<5H', e, 1) + struct.unpack_from('<6H', e, 14) + struct.unpack_from('<2H', e, 28)
            lfn.insert(0, ''.join(chr(x) for x in u if x not in (0, 0xFFFF)))
            continue
        if e[11] & 0x08:
            lfn = []
            continue
        name = ''.join(lfn) if lfn else (e[:8].decode().rstrip() + ('.' + e[8:11].decode().rstrip()
                                                                   if e[8:11].strip() else ''))
        lfn = []
        start, size = struct.unpack_from('<HI', e, 26)
        data, c = bytearray(), start
        while c and c < eoc and len(data) < size:
            o = (first_data + (c - 2) * spc) * ss
            data += img[o:o + spc * ss]
            c = nxt(c)
        out[name] = bytes(data[:size])
    return out, ('FAT16' if fat16 else 'FAT12')
