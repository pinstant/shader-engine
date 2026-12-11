#!/usr/bin/env python3
"""mkbootdrive - make a Pinstant USB boot/system drive (PLATFORM_PLAN.md 3a).

    mkbootdrive.py check-disk N --name "JetFlash Transcend 4GB" --size 3911188480
    mkbootdrive.py format-cmd N --name ... --size ...    # prints the (elevated) PowerShell to run
    mkbootdrive.py stage OUT --firmware DIR --kernel kernel8.img [--os-version V]
                   [--shell-pkg pkg.tar.zst ...] [--shell ID] [--pak0 pak0.pak]
                   [--remote on|off] [--store URL] [--dormant]
    mkbootdrive.py stage OUT --core --firmware DIR --kernel kernel8.img --os-version V [--channel dev]
    mkbootdrive.py os-package STAGING --kernel kernel8.img --version N --abi 1.0 [--channel dev]
                   [--ca-bundle cacert.pem | --no-ca-bundle] [--dist DIR]   # -> DIR/org.pinstant.os-N.tar.zst
    mkbootdrive.py core-zip --firmware DIR --kernel kernel8.img --os-version V [--os-version-name N]
                   [--channel stable|dev] [--abi 1.0] [--dist DIR]   # -> DIR/core-<V>.zip
    mkbootdrive.py sd-format-cmd N --name ... --size ... [--size-sys 2G]   # the same for an SD card, single layout:
                                         # p1 FAT32 PINSTANTSYS (the system), p2 PINSTANT (games)
    mkbootdrive.py sd-image OUT.img [--size 8G] (--tree STAGED | --firmware DIR --kernel K --os-version V)
                                         # a raw SD image with that layout, for rpi-imager / Etcher
    mkbootdrive.py write OUT E:          # copy a staged tree to the drive labelled PINSTANTSYS
    mkbootdrive.py arm E: | disarm E:    # make the drive bootable / not (start4.elf <-> start4.elf.off)
    mkbootdrive.py eject E:              # flush + eject (Windows)
    mkbootdrive.py bootimg OUT.img --firmware DIR --kernel kernel8.img [--os-version V] [--pak0 P]
                                         # boot.img for boot_ramdisk (+ OUT.json); stage --bootimg puts one on the key

Layout written (3a):
    start4.elf fixup4.dat bcm2711-rpi-400.dtb bcm2711-rpi-4-b.dtb   firmware
    config.txt   kernel=os/current/kernel8.img          tryboot.txt  kernel=os/next/kernel8.img
    os/current/kernel8.img + os.json                     os/next/ os/previous/
    system/shells/<id>/<version>/   unpacked shell packages (manifest.json + files, sha256-checked)
    system/shell.json  system/config/  system/stores.json  system/remote.json  system/update.log
    pak0.pak (optional: Quake shareware data loaded by the firmware as initramfs)

--core stages the CORE image (PLATFORM_PLAN.md 3a, v1.9d): firmware (+ its
licence files), config.txt, tryboot.txt, os/current/kernel8.img + os.json, an
empty system/, core.json and README.txt - no dashboard, no stores.json (= the
built-in default store), no remote.json (remote tools off), never pak0.pak. On
first boot the console lands in the recovery screen, which downloads and
installs the latest dashboard from the default store. `core-zip` stages that
into a temp folder and zips it as core-<os version>.zip for the store's
download page (validated by the store: core.json, no system/shell.json etc.).

--bootimg (EXPERIMENTAL, 3a v1.9b; needs a bootloader with boot_ramdisk, see
PLATFORM_PLAN 2026-12-06) also writes boot.img + boot.json at the root and
boot_ramdisk=1 into config.txt and tryboot.txt. The bootloader then boots from
the image (tryboot.img on a tryboot); one without boot_ramdisk, or a key with no
boot.img, boots the plain files exactly as before. The image holds the firmware,
both DTBs, kernel8.img and an inner config.txt + tryboot.txt (kernel=kernel8.img).

--dormant writes start4.elf as start4.elf.off: the Pi then skips the key and
netboots (boot order SD -> USB -> network), so a dev kernel can use the key as
its system drive before the key boots by itself. `arm` makes it bootable.

Formatting needs an elevated PowerShell on Windows; this tool never formats a
disk itself: `format-cmd` prints the exact commands, guarded by checks of the
disk's name, bus type and size.

SPDX-License-Identifier: MIT
Copyright (c) 2026 The Pinstant SDK authors
"""
import argparse
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import time

LABEL = 'PINSTANTSYS'
FIRMWARE = ('start4.elf', 'fixup4.dat', 'bcm2711-rpi-400.dtb', 'bcm2711-rpi-4-b.dtb')
# Licences of the firmware files (raspberrypi/firmware boot/): LICENCE.broadcom
# covers start4.elf + fixup4.dat (redistributable for use with a Raspberry Pi),
# COPYING.linux the DTBs (GPL-2.0). A core image must carry them.
FIRMWARE_LICENCES = ('LICENCE.broadcom', 'COPYING.linux')
CORE_README = """Pinstant core image {version_name} (OS version {version}, {channel} channel)
==========================================================================

This is the smallest Pinstant system drive: the Raspberry Pi firmware, the
Pinstant OS (os/current/kernel8.img) and an empty system/ folder. It has no
dashboard: the first time it boots, the console connects to the network
(Ethernet), downloads the latest Pinstant dashboard from the default store
({store}) and installs it on the key. After that it boots straight to
the dashboard.

Make a Pinstant USB key
-----------------------
1. Format a USB key as FAT32 with the volume label PINSTANTSYS
   (exactly that, 11 letters, no dash). On Windows: right-click the key in
   Explorer > Format... > File system FAT32, Volume label PINSTANTSYS. Keys
   over 32 GB: use a FAT32 tool (e.g. Raspberry Pi Imager > Erase).
2. Unzip this whole zip onto the ROOT of the key, so that config.txt and
   start4.elf sit at the top level (not in a sub-folder).
3. Eject the key safely, plug it into the Pi 400 (or Pi 4), with an Ethernet
   cable connected, and switch on.

The first boot shows "The dashboard is not installed" and then a progress bar
while it downloads (about 1 MB). Without a network it says it is waiting for
the network and tries again every few seconds.

If the Pi does not boot from the key
------------------------------------
- Take out any SD card that has another operating system on it.
- Older bootloaders may not try USB: use Raspberry Pi Imager > Choose OS >
  Misc utility images > Bootloader > USB Boot, write it to a spare SD card,
  boot the Pi from it once (the green light flashes steadily when done), then
  remove that card. This sets the boot order to USB first.

Licences
--------
start4.elf and fixup4.dat: Raspberry Pi firmware, (c) Broadcom / Raspberry Pi
Ltd, see LICENCE.broadcom. bcm2711-*.dtb: GPL-2.0, see COPYING.linux.
os/current/kernel8.img: the Pinstant OS, GPL-2.0-only; source code:
{source}
"""
CORE_SOURCE = '<forgejo>/madninjaskillz/pinstant-console'
DEFAULT_STORE = 'https://pinstant.ezmuze.co.uk'   # = PINSYS_DEFAULT_STORE_URL / SYSUPDATE_DEFAULT_STORE

CONFIG = """# Pinstant system drive (PLATFORM_PLAN.md 3a), written by mkbootdrive.
# Firmware boots os/current; tryboot.txt (one-shot, set by the kernel through
# the mailbox) boots os/next and the kernel promotes it once healthy.
arm_64bit=1
kernel_address=0x80000
kernel={kernel}
disable_splash=1
boot_delay=0
os_check=0
disable_overscan=1
# CEA 1080p60 (148.5 MHz) on both HDMI ports: the plain hdmi_* lines set HDMI0
# only, and a TV on HDMI1 otherwise gets its preferred mode (2560x1080 on one).
# Not VESA CVT 1080p60 (hdmi_group=2 / hdmi_mode=87 / hdmi_cvt, 173 MHz): many
# TVs can't lock to it (the picture rolls).
hdmi_group=1
hdmi_mode=16
hdmi_group:1=1
hdmi_mode:1=16
config_hdmi_boost=4
gpu_mem=64
{initramfs}"""


RAMDISK = ('# boot.img (3a v1.9b): the bootloader loads it (tryboot.img on a tryboot) and boots from it;\n'
           '# without one, or on a bootloader without boot_ramdisk, the lines below apply as before.\n'
           'boot_ramdisk=1\n')


def make_bootimg(a, path):
    """boot.img for boot_ramdisk + its json (os.json fields + sha256/size of the image)."""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import fatimg
    files = []
    for fw in FIRMWARE:
        src = os.path.join(a.firmware, fw)
        if not os.path.isfile(src):
            sys.exit(f'mkbootdrive: firmware file {src} missing')
        files.append((fw, open(src, 'rb').read()))
    initramfs = ''
    if getattr(a, 'pak0', None):
        files.append(('pak0.pak', open(a.pak0, 'rb').read()))
        initramfs = 'initramfs pak0.pak 0x18000000\n'
    cfg = CONFIG.format(kernel='kernel8.img', initramfs=initramfs).encode()
    files += [('config.txt', cfg), ('tryboot.txt', cfg),          # start4.elf may read tryboot.txt on a tryboot
              # the firmware passes this in the DTB's /chosen/bootargs: the kernel (USE_BOOTIMG)
              # knows it came from boot.img / tryboot.img, not from the plain files
              ('cmdline.txt', b'pinstant.boot=img\n'),
              ('kernel8.img', open(a.kernel, 'rb').read())]
    size = fatimg.build(path, files)
    if size > 180 << 20:
        sys.exit(f'mkbootdrive: {path} is {size} bytes; boot_ramdisk takes at most 180 MB')
    j = {'id': 'org.pinstant.os', 'version': a.os_version, 'version_name': a.os_version_name or str(a.os_version),
         'format': 'boot.img', 'sha256': sha256(path), 'size': size,
         'kernel_sha256': sha256(a.kernel), 'kernel_size': os.path.getsize(a.kernel), 'built': int(time.time())}
    write_json(os.path.splitext(path)[0] + '.json', j)
    return j


def cmd_bootimg(a):
    j = make_bootimg(a, os.path.abspath(a.out))
    print(f'mkbootdrive: {a.out} {j["size"]} bytes, sha256 {j["sha256"]} (os {j["version"]})')
    return 0


def ps(cmd):
    r = subprocess.run(['powershell', '-NoProfile', '-Command', cmd], capture_output=True, text=True)
    return r.returncode, r.stdout.strip(), r.stderr.strip()


def disk_info(n):
    rc, out, err = ps(f'Get-Disk -Number {int(n)} | Select-Object Number,FriendlyName,BusType,Size,IsBoot,IsSystem '
                      '| ConvertTo-Json')
    if rc or not out:
        sys.exit(f'mkbootdrive: Get-Disk {n} failed: {err}')
    d = json.loads(out)
    bus = d.get('BusType')
    d['BusType'] = {7: 'USB'}.get(bus, bus) if isinstance(bus, int) else bus
    return d


def cmd_check_disk(a):
    d = disk_info(a.disk)
    ok = (d['FriendlyName'] == a.name and str(d['BusType']) == 'USB' and int(d['Size']) == a.size
          and not d.get('IsBoot') and not d.get('IsSystem'))
    print(f'disk {a.disk}: {d["FriendlyName"]!r} bus={d["BusType"]} size={d["Size"]} boot={d.get("IsBoot")} '
          f'system={d.get("IsSystem")} -> {"MATCHES" if ok else "DOES NOT MATCH"}')
    return 0 if ok else 1


def cmd_format_cmd(a):
    n = int(a.disk)
    print(f"""# Run in an ELEVATED PowerShell (Run as administrator). Erases disk {n} only after checking it.
$d = Get-Disk -Number {n}
if ($d.FriendlyName -ne '{a.name}' -or $d.BusType -ne 'USB' -or $d.Size -ne {a.size} -or $d.IsBoot -or $d.IsSystem) {{ throw 'disk {n} is not the expected USB key - nothing done' }}
Clear-Disk -Number {n} -RemoveData -RemoveOEM -Confirm:$false
Initialize-Disk -Number {n} -PartitionStyle MBR
$p = New-Partition -DiskNumber {n} -UseMaximumSize -IsActive -AssignDriveLetter
Format-Volume -Partition $p -FileSystem FAT32 -NewFileSystemLabel {LABEL} -Confirm:$false
Get-Volume -FileSystemLabel {LABEL}""")
    return 0


SYS_MB_DEFAULT = 2048          # the system partition (docs/single-drive.md: 2 GiB, user decision 2026-12-06)
SD_ALIGN = 8192                # partitions start on 4 MiB boundaries (SD erase blocks)


def parse_size(s):
    """'8G', '2048M', '512K' or a byte count -> bytes."""
    s = str(s).strip().upper().rstrip('B').rstrip('I')
    mult = {'K': 1 << 10, 'M': 1 << 20, 'G': 1 << 30, 'T': 1 << 40}.get(s[-1:], 1)
    return int(float(s[:-1] if mult > 1 else s) * mult)


def cmd_sd_format_cmd(a):
    """The single SD layout on a PC: MBR, p1 FAT32 PINSTANTSYS (2 GiB), p2 the games (FAT32 <= 32 GB, else exFAT)."""
    n = int(a.disk)
    sys_mb = parse_size(a.size_sys) >> 20
    games_fs = 'exFAT' if a.size > (32 << 30) + (512 << 20) else 'FAT32'
    if a.size < (sys_mb << 20) + (1 << 30):
        sys.exit(f'mkbootdrive: a {a.size} byte card has no room for a {sys_mb} MB system partition and games')
    print(f"""# Run in an ELEVATED PowerShell (Run as administrator). Erases disk {n} (an SD card) only after checking it.
# Result: partition 1 FAT32 {LABEL} {sys_mb} MB (the system: write it with `mkbootdrive write OUT <letter>:`),
#         partition 2 {games_fs} PINSTANT, the rest (games; the console sets it up on first use).
$d = Get-Disk -Number {n}
if ($d.FriendlyName -ne '{a.name}' -or $d.Size -ne {a.size} -or $d.IsBoot -or $d.IsSystem -or @('USB','SD','MMC') -notcontains [string]$d.BusType) {{ throw 'disk {n} is not the expected SD card - nothing done' }}
Clear-Disk -Number {n} -RemoveData -RemoveOEM -Confirm:$false
Initialize-Disk -Number {n} -PartitionStyle MBR
$p1 = New-Partition -DiskNumber {n} -Size {sys_mb}MB -IsActive -AssignDriveLetter
Format-Volume -Partition $p1 -FileSystem FAT32 -AllocationUnitSize 4096 -NewFileSystemLabel {LABEL} -Confirm:$false
$p2 = New-Partition -DiskNumber {n} -UseMaximumSize -AssignDriveLetter
Format-Volume -Partition $p2 -FileSystem {games_fs} -NewFileSystemLabel PINSTANT -Confirm:$false
Get-Partition -DiskNumber {n} | Get-Volume""")
    return 0


def cmd_sd_image(a):
    """A raw SD card image (rpi-imager, Etcher): MBR, p1 FAT32 PINSTANTSYS with a staged tree, p2 empty FAT32 PINSTANT."""
    import tempfile
    from fat32img import build_fat32, write_mbr
    total = parse_size(a.size) // 512
    p1n = parse_size(a.size_sys) // 512
    p2s = SD_ALIGN + p1n
    p2n = (total - p2s) // SD_ALIGN * SD_ALIGN
    if p2n < (256 << 20) // 512:
        sys.exit(f'mkbootdrive: --size {a.size} leaves no room for games after a {a.size_sys} system partition')
    if p2n > (32 << 30) // 512:
        sys.exit('mkbootdrive: images over ~34 GB are not supported (FAT32 games partition); the console can erase '
                 'a bigger card to exFAT')

    def build(tree):
        if not os.path.isfile(os.path.join(tree, 'config.txt')) or not os.path.isfile(os.path.join(tree, 'start4.elf')):
            sys.exit(f'mkbootdrive: {tree} is not a staged tree (config.txt, start4.elf)')
        out = os.path.abspath(a.out)
        if os.path.exists(out):
            os.remove(out)
        with open(out, 'w+b') as f:
            f.truncate((p2s + p2n) * 512)
            write_mbr(f, [(0x0C, SD_ALIGN, p1n, True), (0x0C, p2s, p2n, False)])
            used = build_fat32(f, SD_ALIGN, p1n, LABEL, tree=tree)
            build_fat32(f, p2s, p2n, 'PINSTANT', volume_id=0x50494E47)
        print(f'mkbootdrive: {out}: {(p2s + p2n) >> 11} MB image; p1 {LABEL} {p1n >> 11} MB ({used * 4} KB used), '
              f'p2 PINSTANT {p2n >> 11} MB')
        return 0

    if a.tree:
        return build(a.tree)
    if not (a.firmware and a.kernel and a.os_version):
        sys.exit('mkbootdrive: sd-image needs --tree DIR, or --firmware --kernel --os-version (a core image)')
    a.core, a.dormant, a.pak0, a.shell_pkg, a.shell, a.remote, a.bootimg = True, False, None, None, None, 'off', False
    with tempfile.TemporaryDirectory() as tmp:
        a.out_img, a.out = a.out, os.path.join(tmp, 'core')
        rc = cmd_stage(a)
        if rc:
            return rc
        tree, a.out = a.out, a.out_img
        return build(tree)


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for c in iter(lambda: f.read(1 << 20), b''):
            h.update(c)
    return h.hexdigest()


def unpack_package(pkg, dest_root):
    """Unpack a .tar.zst shell package into dest_root/<id>/<version>/, verifying sha256s."""
    import zstandard
    with open(pkg, 'rb') as f:
        data = zstandard.ZstdDecompressor().stream_reader(f).read()
    tf = tarfile.open(fileobj=io.BytesIO(data))
    m = json.loads(tf.extractfile('manifest.json').read())
    if m.get('type') != 'shell':
        sys.exit(f'mkbootdrive: {pkg}: not a shell package (type {m.get("type")!r})')
    out = os.path.join(dest_root, m['id'], str(m['version']))
    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(out)
    want = {f['path']: f for f in m.get('files', [])}
    for ti in tf.getmembers():
        if not ti.isfile():
            continue
        if ti.name.startswith('/') or '..' in ti.name.split('/'):
            sys.exit(f'mkbootdrive: {pkg}: bad path {ti.name}')
        p = os.path.join(out, *ti.name.split('/'))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'wb') as fo:
            fo.write(tf.extractfile(ti).read())
        if ti.name != 'manifest.json':
            f = want.pop(ti.name, None)
            if not f or f['size'] != os.path.getsize(p) or f['sha256'] != sha256(p):
                sys.exit(f'mkbootdrive: {pkg}: {ti.name} does not match its manifest')
    if want:
        sys.exit(f'mkbootdrive: {pkg}: missing files {sorted(want)}')
    return m


def write_json(path, obj):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(obj, f, indent=2)
        f.write('\n')


def stage_core(a, out):
    """The rest of `stage --core`: empty system/, core.json, README.txt."""
    for d in ('os/next', 'os/previous', 'system'):
        os.makedirs(os.path.join(out, *d.split('/')), exist_ok=True)
    major, minor = (int(x) for x in a.abi.split('.'))
    name = a.os_version_name or str(a.os_version)
    write_json(os.path.join(out, 'core.json'), {
        'format': 1, 'os': {'id': 'org.pinstant.os', 'version': a.os_version, 'version_name': name},
        'channel': a.channel, 'abi': {'major': major, 'minor': minor},
        'built': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())})
    with open(os.path.join(out, 'README.txt'), 'w', encoding='utf-8', newline='\r\n') as f:
        f.write(CORE_README.format(version=a.os_version, version_name=name, channel=a.channel,
                                   store=DEFAULT_STORE, source=CORE_SOURCE))
    check_core(out)
    print(f'mkbootdrive: staged CORE image {out} (os {a.os_version} "{name}", {a.channel}; no dashboard: '
          f'installed from {DEFAULT_STORE} on first boot)')
    return 0


def check_core(out):
    """A core tree must not carry a dashboard, store list, remote tools or Quake data."""
    bad = []
    for dirpath, dirnames, filenames in os.walk(out):
        rel = os.path.relpath(dirpath, out).replace(os.sep, '/')
        for n in filenames + [d + '/' for d in dirnames]:
            p = n if rel == '.' else f'{rel}/{n}'
            if (p in ('system/shell.json', 'system/stores.json', 'system/remote.json')
                    or p.startswith(('system/shells/', 'system/config/', 'pinstant/'))
                    or n.lower() == 'pak0.pak'):
                bad.append(p)
    for need in ('core.json', 'config.txt', 'tryboot.txt', 'os/current/kernel8.img', 'os/current/os.json',
                 'start4.elf', 'LICENCE.broadcom'):
        if not os.path.isfile(os.path.join(out, *need.split('/'))):
            bad.append('missing ' + need)
    if bad:
        sys.exit(f'mkbootdrive: not a valid core image: {bad}')


def cmd_core_zip(a):
    """Stage --core into a temp folder and zip it as core-<os version>.zip."""
    import tempfile
    import zipfile
    a.core, a.dormant, a.pak0, a.shell_pkg, a.shell, a.remote = True, False, None, None, None, 'off'
    os.makedirs(a.dist, exist_ok=True)
    zpath = os.path.join(os.path.abspath(a.dist), f'core-{a.os_version}.zip')
    with tempfile.TemporaryDirectory() as tmp:
        a.out = os.path.join(tmp, 'core')
        stage_rc = cmd_stage(a)
        if stage_rc:
            return stage_rc
        if os.path.exists(zpath):
            os.remove(zpath)
        with zipfile.ZipFile(zpath, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for dirpath, dirnames, filenames in os.walk(a.out):
                dirnames.sort()
                rel = os.path.relpath(dirpath, a.out).replace(os.sep, '/')
                if rel != '.':
                    z.writestr(zipfile.ZipInfo(rel + '/', time.gmtime()[:6]), b'')   # keeps empty folders
                for fn in sorted(filenames):
                    z.write(os.path.join(dirpath, fn), fn if rel == '.' else f'{rel}/{fn}')
    print(f'mkbootdrive: {zpath}: {os.path.getsize(zpath)} bytes, sha256 {sha256(zpath)}')
    return 0


def cmd_stage(a):
    if a.core and (a.shell_pkg or a.shell or a.pak0 or a.remote == 'on' or a.dormant):
        sys.exit('mkbootdrive: --core takes no --shell-pkg/--shell/--pak0/--remote on/--dormant '
                 '(a core image has no dashboard, store list, remote tools or Quake data)')
    if a.core and a.os_version < 1:
        sys.exit('mkbootdrive: --core needs --os-version >= 1')
    out = os.path.abspath(a.out)
    if os.path.exists(out):
        shutil.rmtree(out)
    os.makedirs(out)
    for fw in FIRMWARE:
        src = os.path.join(a.firmware, fw)
        if not os.path.isfile(src):
            sys.exit(f'mkbootdrive: firmware file {src} missing')
        shutil.copy2(src, os.path.join(out, fw + ('.off' if a.dormant and fw == 'start4.elf' else '')))
    for lic in FIRMWARE_LICENCES:
        src = os.path.join(a.firmware, lic)
        if os.path.isfile(src):
            shutil.copy2(src, os.path.join(out, lic))
        elif a.core:
            sys.exit(f'mkbootdrive: {src} missing: a core image must carry the firmware licences '
                     '(raspberrypi/firmware boot/LICENCE.broadcom and COPYING.linux)')
    initramfs = ''
    if a.pak0:
        shutil.copy2(a.pak0, os.path.join(out, 'pak0.pak'))
        initramfs = ('# Quake shareware data (id1/pak0.pak) loaded into RAM at 384 MB for the kernel\n'
                     'initramfs pak0.pak 0x18000000\n')
    rd = RAMDISK if getattr(a, 'bootimg', False) else ''
    with open(os.path.join(out, 'config.txt'), 'w', newline='\n') as f:
        f.write(rd + CONFIG.format(kernel='os/current/kernel8.img', initramfs=initramfs))
    with open(os.path.join(out, 'tryboot.txt'), 'w', newline='\n') as f:
        f.write(rd + CONFIG.format(kernel='os/next/kernel8.img', initramfs=initramfs))
    if rd:
        make_bootimg(a, os.path.join(out, 'boot.img'))
    cur = os.path.join(out, 'os', 'current')
    os.makedirs(cur)
    shutil.copy2(a.kernel, os.path.join(cur, 'kernel8.img'))
    write_json(os.path.join(cur, 'os.json'), {
        'id': 'org.pinstant.os', 'version': a.os_version, 'version_name': a.os_version_name or str(a.os_version),
        'sha256': sha256(a.kernel), 'size': os.path.getsize(a.kernel), 'installed': int(time.time())})
    if a.core:
        return stage_core(a, out)
    for d in ('os/next', 'os/previous', 'system/config', 'system/shells'):
        os.makedirs(os.path.join(out, *d.split('/')), exist_ok=True)
    shells = [unpack_package(p, os.path.join(out, 'system', 'shells')) for p in a.shell_pkg or []]
    sid = a.shell or (shells[-1]['id'] if shells else 'builtin')
    write_json(os.path.join(out, 'system', 'shell.json'), {'shell': sid, 'version': 'latest', 'pinned': False})
    write_json(os.path.join(out, 'system', 'stores.json'), [
        {'id': '', 'name': 'Pinstant store', 'url': a.store, 'enabled': True,
         'added': int(time.time()), 'account': None}])
    write_json(os.path.join(out, 'system', 'remote.json'), {
        'enabled': a.remote == 'on', 'port': 7800, 'lan_only': True, 'tokens': []})
    with open(os.path.join(out, 'system', 'update.log'), 'w', newline='\n') as f:
        f.write(f'{time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())} mkbootdrive: created '
                f'(os {a.os_version}, shell {sid}, remote {a.remote}{", dormant" if a.dormant else ""})\n')
    print(f'mkbootdrive: staged {out} (shell {sid}; {len(shells)} shell package(s); '
          f'{"DORMANT (netboots)" if a.dormant else "bootable"})')
    return 0


def volume_letter(drive):
    d = drive.rstrip(':\\/')[:1].upper()
    rc, out, _ = ps(f'(Get-Volume -DriveLetter {d}).FileSystemLabel')
    if out.strip().upper() != LABEL:
        sys.exit(f'mkbootdrive: {d}: is labelled {out!r}, not {LABEL!r} - refusing')
    return d + ':\\'


def cmd_write(a):
    root = volume_letter(a.drive)
    for dirpath, dirnames, filenames in os.walk(a.out):
        rel = os.path.relpath(dirpath, a.out)
        dst = os.path.join(root, rel) if rel != '.' else root
        os.makedirs(dst, exist_ok=True)
        for fn in filenames:
            shutil.copyfile(os.path.join(dirpath, fn), os.path.join(dst, fn))
    bad = []
    for dirpath, _, filenames in os.walk(a.out):
        for fn in filenames:
            s = os.path.join(dirpath, fn)
            d = os.path.join(root, os.path.relpath(s, a.out))
            if sha256(s) != sha256(d):
                bad.append(d)
    if bad:
        sys.exit(f'mkbootdrive: verify FAILED: {bad}')
    print(f'mkbootdrive: wrote and verified {a.out} -> {root}')
    return 0


def cmd_arm(a, on):
    root = volume_letter(a.drive)
    s, o = os.path.join(root, 'start4.elf'), os.path.join(root, 'start4.elf.off')
    if on and os.path.isfile(o):
        os.replace(o, s)
    elif not on and os.path.isfile(s):
        os.replace(s, o)
    print(f'mkbootdrive: {root} is {"BOOTABLE" if os.path.isfile(s) else "dormant (netboots)"}')
    return 0


CA_BUNDLE = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),
                         'runtime', 'libpinhttp', 'ca', 'cacert.pem')


def ca_bundle_date(path):
    """The "Certificate data from Mozilla as of" date of a curl bundle as YYYY-MM-DD, or None."""
    import re
    with open(path, 'rb') as f:
        head = f.read(4096).decode('utf-8', 'replace')
    m = re.search(r'as of: \w{3} (\w{3}) +(\d+) [\d:]+ (\d{4})', head)
    if not m:
        return None
    mon = 'JanFebMarAprMayJunJulAugSepOctNovDec'.find(m.group(1))
    return f'{m.group(3)}-{mon // 3 + 1:02d}-{int(m.group(2)):02d}' if mon >= 0 and mon % 3 == 0 else None


def cmd_os_package(a):
    """Build the OS system package (type "os"): kernel8.img + os.json at the root, and
    certs/cacert.pem + certs/README.md (Mozilla's roots, MPL-2.0), which the console
    installs as sys:/system/certs/ when newer than the bundle it has."""
    sdk = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    sys.path.insert(0, os.path.join(sdk, 'tools'))
    sys.path.insert(0, os.path.join(sdk, 'tools', 'pinpkg'))
    import pin
    import pinpkg
    st = os.path.abspath(a.out)
    if os.path.exists(st):
        shutil.rmtree(st)
    os.makedirs(os.path.join(st, 'media'))
    shutil.copy2(a.kernel, os.path.join(st, 'kernel8.img'))
    major, minor = (int(x) for x in a.abi.split('.'))
    osj = {'id': 'org.pinstant.os', 'version': a.version, 'version_name': a.version_name or f'os.{a.version}',
           'abi': {'major': major, 'minor': minor}, 'sha256': sha256(a.kernel),
           'size': os.path.getsize(a.kernel), 'built': int(time.time())}
    if a.notes:
        osj['notes'] = a.notes
    if not a.no_ca_bundle:
        ca = a.ca_bundle or CA_BUNDLE
        date = ca_bundle_date(ca)
        if not date:
            sys.exit(f'mkbootdrive: {ca}: no "Certificate data from Mozilla as of" date (not a curl bundle?)')
        os.makedirs(os.path.join(st, 'certs'))
        shutil.copy2(ca, os.path.join(st, 'certs', 'cacert.pem'))
        shutil.copy2(os.path.join(os.path.dirname(CA_BUNDLE), 'README.md'), os.path.join(st, 'certs', 'README.md'))
        osj['ca_bundle'] = {'path': 'certs/cacert.pem', 'date': date, 'sha256': sha256(ca),
                            'size': os.path.getsize(ca), 'license': 'MPL-2.0'}
    write_json(os.path.join(st, 'os.json'), osj)
    art = a.art or os.path.join(sdk, 'tools', 'mkbootdrive', 'os-art')
    os.makedirs(art, exist_ok=True)
    pin.make_art_set(art, 'Pinstant OS', 'Pinstant', 'org.pinstant.os')
    for k in ('icon', 'hero', 'logo', 'card', 'cover'):
        if os.path.isfile(os.path.join(art, k + '.png')):
            shutil.copy2(os.path.join(art, k + '.png'), os.path.join(st, 'media', k + '.png'))
    m = {'id': 'org.pinstant.os', 'type': 'os', 'title': 'Pinstant OS', 'version': a.version,
         'version_name': osj['version_name'], 'channel': a.channel,
         'creator': {'id': 'pinstant', 'name': 'Pinstant'}, 'category': 'System',
         'age_rating': {'system': 'PEGI', 'value': 3},
         'description': a.notes or 'The Pinstant console operating system (kernel).',
         'license': 'GPL-2.0-only', 'links': [{'type': 'source', 'url': a.source_url}] if a.source_url else [],
         'abi': {'major': major, 'minor': minor}, 'sdk_version': pin.sdk_version(),
         'media': {k: f'media/{k}.png' for k in ('icon', 'hero', 'logo', 'card', 'cover')
                   if os.path.isfile(os.path.join(st, 'media', k + '.png'))}}
    write_json(os.path.join(st, 'manifest.json'), m)
    pkg, _ = pinpkg.build_package(st, a.dist)
    print(f'mkbootdrive: OS package {pkg}')
    return 0


def cmd_eject(a):
    d = a.drive.rstrip(':\\/')[:1].upper()
    rc, out, err = ps(f"$s = New-Object -ComObject Shell.Application; "
                      f"Write-VolumeCache -DriveLetter {d}; $s.Namespace(17).ParseName('{d}:').InvokeVerb('Eject'); "
                      f"for ($i = 0; $i -lt 20 -and (Get-Volume -DriveLetter {d} -ErrorAction SilentlyContinue); $i++) {{ Start-Sleep 1 }}; "
                      f"if (Get-Volume -DriveLetter {d} -ErrorAction SilentlyContinue) {{ 'still there' }} else {{ 'ejected' }}")
    print(f'mkbootdrive: {d}: {out or err}')
    return 0 if out == 'ejected' else 1


def main():
    ap = argparse.ArgumentParser(prog='mkbootdrive', description=__doc__.split('\n')[0])
    sub = ap.add_subparsers(dest='cmd', required=True)
    for n in ('check-disk', 'format-cmd'):
        p = sub.add_parser(n); p.add_argument('disk', type=int)
        p.add_argument('--name', required=True); p.add_argument('--size', type=int, required=True)
    p = sub.add_parser('sd-format-cmd', help='print the PowerShell that makes an SD card with the single layout')
    p.add_argument('disk', type=int); p.add_argument('--name', required=True); p.add_argument('--size', type=int, required=True)
    p.add_argument('--size-sys', default=f'{SYS_MB_DEFAULT}M', help='system partition (default 2G)')
    p = sub.add_parser('sd-image', help='build a raw SD card image with the single layout (core or a staged tree)')
    p.add_argument('out'); p.add_argument('--size', default='8G'); p.add_argument('--size-sys', default=f'{SYS_MB_DEFAULT}M')
    p.add_argument('--tree', help='a staged tree (mkbootdrive stage) for partition 1')
    p.add_argument('--firmware'); p.add_argument('--kernel'); p.add_argument('--os-version', type=int)
    p.add_argument('--os-version-name'); p.add_argument('--channel', choices=['stable', 'dev'], default='dev')
    p.add_argument('--abi', default='1.0'); p.add_argument('--store', default=DEFAULT_STORE)
    p = sub.add_parser('stage'); p.add_argument('out')
    p.add_argument('--firmware', required=True); p.add_argument('--kernel', required=True)
    p.add_argument('--os-version', type=int, default=1); p.add_argument('--os-version-name')
    p.add_argument('--shell-pkg', action='append'); p.add_argument('--shell')
    p.add_argument('--pak0'); p.add_argument('--remote', choices=['on', 'off'], default='off')
    p.add_argument('--store', default=DEFAULT_STORE); p.add_argument('--dormant', action='store_true')
    p.add_argument('--core', action='store_true', help='core image: no dashboard/stores/remote (3a, v1.9d)')
    p.add_argument('--bootimg', action='store_true',
                   help='EXPERIMENTAL: also boot.img + boot_ramdisk=1 (needs a bootloader with boot_ramdisk)')
    p.add_argument('--channel', choices=['stable', 'dev'], default='dev', help='core.json channel (--core)')
    p.add_argument('--abi', default='1.0', help='core.json ABI the kernel provides (--core)')
    p = sub.add_parser('core-zip', help='build core-<os version>.zip (the core image) for the store')
    p.add_argument('--firmware', required=True); p.add_argument('--kernel', required=True)
    p.add_argument('--os-version', type=int, required=True); p.add_argument('--os-version-name')
    p.add_argument('--channel', choices=['stable', 'dev'], default='dev')
    p.add_argument('--abi', default='1.0'); p.add_argument('--store', default=DEFAULT_STORE)
    p.add_argument('--dist', default='dist')
    p = sub.add_parser('write'); p.add_argument('out'); p.add_argument('drive')
    p = sub.add_parser('os-package', help='build the org.pinstant.os system package from a kernel8.img')
    p.add_argument('out', help='staging folder'); p.add_argument('--kernel', required=True)
    p.add_argument('--version', type=int, required=True); p.add_argument('--version-name')
    p.add_argument('--abi', required=True, help='ABI the kernel provides, e.g. 1.0')
    p.add_argument('--channel', choices=['stable', 'dev'], default='dev')
    p.add_argument('--notes'); p.add_argument('--art'); p.add_argument('--dist', default='dist')
    p.add_argument('--source-url')
    p.add_argument('--ca-bundle', help='root bundle to ship as certs/cacert.pem '
                   '(default: the SDK runtime/libpinhttp/ca/cacert.pem)')
    p.add_argument('--no-ca-bundle', action='store_true', help='ship no root bundle')
    p = sub.add_parser('bootimg', help='EXPERIMENTAL: build boot.img (boot_ramdisk, 3a v1.9b) + its .json')
    p.add_argument('out'); p.add_argument('--firmware', required=True); p.add_argument('--kernel', required=True)
    p.add_argument('--os-version', type=int, default=1); p.add_argument('--os-version-name'); p.add_argument('--pak0')
    for n in ('arm', 'disarm', 'eject'):
        p = sub.add_parser(n); p.add_argument('drive')
    a = ap.parse_args()
    f = {'check-disk': cmd_check_disk, 'format-cmd': cmd_format_cmd, 'sd-format-cmd': cmd_sd_format_cmd, 'sd-image': cmd_sd_image, 'stage': cmd_stage, 'core-zip': cmd_core_zip, 'write': cmd_write, 'os-package': cmd_os_package, 'bootimg': cmd_bootimg,
         'arm': lambda a: cmd_arm(a, True), 'disarm': lambda a: cmd_arm(a, False), 'eject': cmd_eject}[a.cmd]
    sys.exit(f(a))


if __name__ == '__main__':
    main()
