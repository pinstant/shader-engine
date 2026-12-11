"""fat32img - write a FAT32 volume holding a folder tree, and an MBR, into a disk image.

Used by `mkbootdrive sd-image` (the console's single SD layout, the console
repo's docs/single-drive.md): partition 1 is FAT32 labelled PINSTANTSYS and
holds the system tree; partition 2 is an empty FAT32 volume labelled PINSTANT
for the games (the console can erase it to exFAT on cards over 32 GB).

Files are stored contiguously, folders get "." and ".." and long file names
(VFAT LFN entries, the same as fatimg.py). The image file is written with
seeks, so only the metadata and the files take time to write.

    from fat32img import write_mbr, build_fat32
    with open('sd.img', 'r+b') as f:
        write_mbr(f, [(0x0C, 8192, p1_sectors, True), (0x0C, p2_start, p2_sectors, False)])
        build_fat32(f, 8192, p1_sectors, 'PINSTANTSYS', tree='staged/')

SPDX-License-Identifier: MIT
Copyright (c) 2026 The Pinstant SDK authors
"""
import os
import struct

from fatimg import FAT_DATE, _lfn_entries, _needs_lfn

SECTOR = 512
RESERVED = 32
MIN_CLUSTERS = 65525            # fewer and every reader (FatFs, Windows) calls it FAT16
EOC = 0x0FFFFFFF


def _short_name(name, used):
    """A unique 8.3 name (fatimg's version stops at ~99; a shell folder can hold more)."""
    base, _, ext = name.upper().rpartition('.') if '.' in name else (name.upper(), '', '')
    ok = lambda s, n: len(s) <= n and all(c.isalnum() or c in '_-' for c in s)
    if ok(base, 8) and ok(ext, 3) and base and (base, ext) not in used:
        sn = (base, ext)
    else:
        b = ''.join(c for c in base if c.isalnum()) or 'FILE'
        e = ''.join(c for c in ext if c.isalnum())[:3]
        i = 1
        while True:
            tail = f'~{i}'
            sn = (b[:8 - len(tail)] + tail, e)
            if sn not in used:
                break
            i += 1
    used.add(sn)
    return sn[0].ljust(8).encode() + sn[1].ljust(3).encode()


def write_mbr(f, parts):
    """parts = [(type, start_lba, sectors, active)], at most 4."""
    mbr = bytearray(SECTOR)
    for i, (typ, start, count, active) in enumerate(parts):
        mbr[446 + 16 * i:446 + 16 * (i + 1)] = struct.pack(
            '<B3sB3sII', 0x80 if active else 0, b'\xFE\xFF\xFF', typ, b'\xFE\xFF\xFF', start, count)
    mbr[510:512] = b'\x55\xAA'
    f.seek(0)
    f.write(mbr)


def _layout(total, spc):
    """(fat_sectors, clusters) for a volume of total sectors."""
    fat = 1
    while True:
        clusters = (total - RESERVED - 2 * fat) // spc
        need = -(-(clusters + 2) * 4 // SECTOR)
        if need <= fat:
            return fat, clusters
        fat = need


class _Node:
    def __init__(self, name, path=None, is_dir=False):
        self.name, self.path, self.is_dir = name, path, is_dir
        self.children, self.size, self.first = [], 0, 0


def _scan(path, name=''):
    n = _Node(name, path, True)
    for e in sorted(os.listdir(path)):
        p = os.path.join(path, e)
        if os.path.isdir(p):
            n.children.append(_scan(p, e))
        else:
            c = _Node(e, p)
            c.size = os.path.getsize(p)
            n.children.append(c)
    return n


def _dir_entries(node, parent_first, root_label=None):
    """The bytes of a folder (its children's first clusters must be set)."""
    out = bytearray()
    if root_label is not None:
        out += root_label.upper()[:11].ljust(11).encode() + bytes([0x08]) + bytes(20)
    else:
        for nm, clus in ((b'.          ', node.first), (b'..         ', parent_first)):
            out += nm + struct.pack('<BBBHHHHHHHI', 0x10, 0, 0, 0, FAT_DATE, FAT_DATE, clus >> 16, 0,
                                    FAT_DATE, clus & 0xFFFF, 0)
    used = set()
    for c in node.children:
        short = _short_name(c.name, used)
        if _needs_lfn(c.name):
            out += _lfn_entries(c.name, short)
        out += short + struct.pack('<BBBHHHHHHHI', 0x10 if c.is_dir else 0x20, 0, 0, 0, FAT_DATE, FAT_DATE,
                                   c.first >> 16, 0, FAT_DATE, c.first & 0xFFFF, 0 if c.is_dir else c.size)
    return out


def _dir_bytes_len(node, is_root):
    # the entry count depends on names only, so it is known before clusters are given out
    n = 1 if is_root else 2
    used = set()
    for c in node.children:
        short = _short_name(c.name, used)
        n += 1 + (len(_lfn_entries(c.name, short)) // 32 if _needs_lfn(c.name) else 0)
    return n * 32


def build_fat32(f, start, total, label, tree=None, spc=8, volume_id=0x50494E53):
    """Write a FAT32 volume of total sectors at sector start of the open image f.
    tree = a folder whose contents go in the root (None = empty). Returns the clusters used."""
    fat_sectors, clusters = _layout(total, spc)
    if clusters < MIN_CLUSTERS:
        raise ValueError(f'fat32img: {total} sectors give {clusters} clusters of {spc} sectors, '
                         f'fewer than FAT32 needs ({MIN_CLUSTERS}): use a bigger partition or smaller clusters')
    if clusters > 0x0FFFFFF5:
        raise ValueError('fat32img: volume too large')
    cs = spc * SECTOR
    root = _scan(tree) if tree else _Node('', None, True)

    # give out clusters: root first (cluster 2), then depth-first
    nxt = [2]
    chains = []                              # (first, count)

    def alloc(nbytes):
        n = max(1, -(-nbytes // cs))
        first = nxt[0]
        nxt[0] += n
        chains.append((first, n))
        return first

    def place(node, is_root):
        node.first = alloc(_dir_bytes_len(node, is_root))
        for c in node.children:
            if c.is_dir:
                place(c, False)
            elif c.size:
                c.first = alloc(c.size)
    place(root, True)
    used = nxt[0] - 2
    if used > clusters:
        raise ValueError(f'fat32img: the tree needs {used} clusters, the volume has {clusters}')
    first_data = start + RESERVED + 2 * fat_sectors

    def at(clus):
        return (first_data + (clus - 2) * spc) * SECTOR

    # folders and files
    def write(node, parent_first, is_root):
        d = _dir_entries(node, 0 if parent_first == 2 else parent_first, label if is_root else None)
        f.seek(at(node.first))
        f.write(bytes(d) + bytes(-len(d) % cs))     # unused directory entries must read as 0
        for c in node.children:
            if c.is_dir:
                write(c, node.first, False)
            elif c.size:
                f.seek(at(c.first))
                with open(c.path, 'rb') as src:
                    while True:
                        b = src.read(1 << 20)
                        if not b:
                            break
                        f.write(b)
    write(root, 2, True)

    # FAT (both copies): every chain is contiguous
    fat = bytearray(fat_sectors * SECTOR)
    struct.pack_into('<II', fat, 0, 0x0FFFFFF8, EOC)
    for first, n in chains:
        for k in range(n):
            struct.pack_into('<I', fat, (first + k) * 4, first + k + 1 if k < n - 1 else EOC)
    for k in range(2):
        f.seek((start + RESERVED + k * fat_sectors) * SECTOR)
        f.write(fat)

    # boot sector, FSInfo, and their backups at sectors 6 and 7
    bs = bytearray(SECTOR)
    struct.pack_into('<3s8sHBHBHHBHHHII', bs, 0, b'\xEB\x58\x90', b'PINSTANT', SECTOR, spc, RESERVED, 2,
                     0, 0, 0xF8, 0, 63, 255, start, total)
    struct.pack_into('<IHHIHH12sBBBI11s8s', bs, 36, fat_sectors, 0, 0, 2, 1, 6, bytes(12), 0x80, 0, 0x29,
                     volume_id, label.upper()[:11].ljust(11).encode(), b'FAT32   ')
    bs[510:512] = b'\x55\xAA'
    fsi = bytearray(SECTOR)
    struct.pack_into('<I', fsi, 0, 0x41615252)
    struct.pack_into('<III', fsi, 484, 0x61417272, clusters - used, nxt[0])
    struct.pack_into('<I', fsi, 508, 0xAA550000)
    for base in (0, 6):
        f.seek((start + base) * SECTOR)
        f.write(bs)
        f.write(fsi)
    return used
