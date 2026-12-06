"""Synthetic images only; contains no proprietary firmware or device identifiers."""
import gzip
import hashlib
import io
import json
import struct
import tarfile
import zlib


BOARD = "skyworth_sk-d840n"
PREFIX = "sysupgrade-" + BOARD
F7005_BOARD = "zte_f7005mv3"
F7005_PREFIX = "sysupgrade-" + F7005_BOARD
SG350H_BOARD = "star_sg350h"
SG350H_PREFIX = "sysupgrade-" + SG350H_BOARD
# ZWRT (ImmortalWrt) star,sg350h table, exactly as sg350h-inner.dtb declares it.
# ubi0 is concat(ubiconcat0,ubiconcat1) = 211 MiB and is described under
# /ubi-concat; kernel1 sits between the two halves. No mtd aliases, no /chosen.
SG350H_PARTS = [("boot", 0x0, 0x200000, True),
                ("ubiconcat0", 0x200000, 0x2000000, False),
                ("kernel1", 0x2200000, 0x2000000, False),
                ("others", 0x4200000, 0x600000, True),
                ("parameter tags", 0x4800000, 0x400000, True),
                ("ubiconcat1", 0x4c00000, 0xb300000, False),
                ("GN25L95_datas", 0xff00000, 0x100000, True)]
SG350H_UBI = 0xd300000
# Stock (vendor firmware) 256 MiB table, byte for byte from the vendor env
# mtdparts variable and /part@256 in the stock kernel0 DTB. "whole" is the
# aggregate node and is never a write target. Device order is the vendor
# order, which is NOT ascending by offset.
SG350H_STOCK_PARTS = [("whole", 0x0, 0x10000000),
                      ("boot", 0x0, 0x200000),
                      ("parameter tags", 0x4800000, 0x400000),
                      ("kernel0", 0x200000, 0x2000000),
                      ("middleware", 0x5400000, 0x400000),
                      ("usercfg", 0x4c00000, 0x800000),
                      ("kernel1", 0x2200000, 0x2000000),
                      ("others", 0x4200000, 0x600000),
                      ("wlan", 0x5800000, 0x400000),
                      ("phoneapp0", 0x5c00000, 0x200000),
                      ("osgi0", 0x6000000, 0x1e00000),
                      ("plugin_data", 0x9c00000, 0x6300000),
                      ("osgi1", 0x7e00000, 0x1e00000),
                      ("phoneapp1", 0x5e00000, 0x200000),
                      ("GN25L95_datas", 0xff00000, 0x100000)]
# The 128 MiB SKU sibling table (9 nodes); recognised but not validated.
SG350H_STOCK_PARTS_128 = [("whole", 0x0, 0x8000000),
                          ("boot", 0x0, 0x200000),
                          ("parameter tags", 0x7500000, 0x300000),
                          ("kernel0", 0x200000, 0x3200000),
                          ("kernel1", 0x3400000, 0x3200000),
                          ("usercfg", 0x6600000, 0xa00000),
                          ("others", 0x7000000, 0x100000),
                          ("wlan", 0x7100000, 0x400000),
                          ("GN25L95_datas", 0x7c00000, 0x400000)]
# whole-flash child first, then the third-party 5-partition table; DT order is
# the /dev/mtdN numbering, exactly as zx279133-zte-f7005mv3.dts declares it.
# The env stays at 0x280000 but is not a node; bootweb lives in the last
# 256 KiB of the read-only "others" window (0x4C0000) and is not a node either.
F7005_PARTS = [("whole flash", 0x0, 0x10000000, False),
               ("u-boot", 0x0, 0x300000, True),
               ("others", 0x300000, 0x200000, True),
               ("parameter tags", 0x500000, 0x200000, True),
               ("kernel", 0x700000, 0x1000000, False),
               ("ubi", 0x1700000, 0xe900000, False)]


def uimage(payload=None, **overrides):
    if payload is None:
        payload = gzip.compress(b"synthetic arm64 kernel" * 128, mtime=0)
    values = dict(magic=0x27051956, hcrc=0, time=0, size=len(payload),
                  load=0x80200000, entry=0x80200000, dcrc=zlib.crc32(payload),
                  os=5, arch=22, kind=2, comp=1)
    values.update(overrides)
    head = struct.pack(">7I4B32s", *values.values(), b"bootweb synthetic kernel")
    return head[:4] + struct.pack(">I", zlib.crc32(head)) + head[8:] + payload


def fit(payload=None, *, image="kernel-1", config="conf-1", kernel=None,
        empty_data=False, drop_config=False, dtb=None, initrd=None):
    """Minimal FIT (.itb): one inline kernel image plus the configuration that
    selects it, mirroring `kernel-bin | gzip | fit gzip <dtb>` for the
    container gate (hashes/signatures intentionally absent). Passing `initrd`
    adds an inline ramdisk and selects it, which is what a RAM-boot image
    needs: the kernel has to carry its own root."""
    data = (gzip.compress(b"synthetic arm64 kernel" * 128, mtime=0)
            if payload is None else payload)
    strings = bytearray()
    offsets = {}

    def prop(name, value):
        if name not in offsets:
            offsets[name] = len(strings)
            strings.extend(name.encode() + b"\0")
        return struct.pack(">III", 3, len(value), offsets[name]) + value + bytes(-len(value) % 4)

    def node(name, properties, children=()):
        text = name.encode() + b"\0"
        return (struct.pack(">I", 1) + text + bytes(-len(text) % 4) +
                b"".join(prop(*p) for p in properties.items()) +
                b"".join(children) + struct.pack(">I", 2))

    images = node("images", {}, [node(image, {
        "data": b"" if empty_data else data,
        "type": b"kernel\0",
        "os": b"linux\0",
        "arch": b"arm64\0",
        "compression": b"gzip\0",
        "load": struct.pack(">I", 0x80200000),
        "entry": struct.pack(">I", 0x80200000)})] + ([node("initrd-1", {
            "data": initrd, "type": b"ramdisk\0", "os": b"linux\0",
            "arch": b"arm64\0"})] if initrd is not None else []) + ([node("fdt-1", {
            "data": dtb, "type": b"flat_dt\0", "arch": b"arm64\0",
            "compression": b"none\0"})] if dtb else []))
    selected = {"kernel": (kernel or image).encode() + b"\0"}
    if initrd is not None:
        selected["ramdisk"] = b"initrd-1\0"
    if dtb:
        selected["fdt"] = b"fdt-1\0"
    configs = node("configurations", {"default": (config + "\0").encode()},
                   [] if drop_config else [node(config, selected)])
    tree = node("", {"description": b"bootweb synthetic FIT\0",
                     "#address-cells": struct.pack(">I", 1)},
                [images, configs])
    tree += struct.pack(">I", 9)
    return (struct.pack(">10I", 0xd00dfeed, 56 + len(tree) + len(strings), 56,
                        56 + len(tree), 40, 17, 16, 0, len(strings), len(tree)) +
            bytes(16) + tree + strings)


def root(length=12):
    head = struct.pack("<HHI", 0x1985, 0x2003, 12)
    return head + struct.pack("<I", zlib.crc32(head, 0xffffffff) ^ 0xffffffff) + b"R" * (length - 12)


def fdt_f7005(*, board="zte,f7005mv3", bootargs=None, changes=None,
              readonly=True, mtd_alias=None, labels=None, whole=True):
    """Rebuilt F7005 DTB: the five real partitions plus an optional leading
    "whole flash" view, no mtd aliases and no /chosen bootargs; the U-Boot
    environment supplies the cmdline."""
    parts = []
    for index, (label, off, size, ro) in enumerate(F7005_PARTS):
        if label == "whole flash" and not whole:
            continue
        off, size = (changes or {}).get(label, (off, size))
        label = (labels or {}).get(label, label)
        props = {"label": label.encode() + b"\0", "reg": struct.pack(">II", off, size)}
        if ro and readonly:
            props["read-only"] = b""
        # whole flash and u-boot share 0x0, so the node names need a unique prefix
        # (the real DTS uses whole-flash@0 / u-boot@0 as well).
        parts.append(("partition%d@" % index + format(off, "x"), props))
    strings = bytearray()
    offsets = {}

    def prop(name, value):
        if name not in offsets:
            offsets[name] = len(strings)
            strings.extend(name.encode() + b"\0")
        return struct.pack(">III", 3, len(value), offsets[name]) + value + bytes(-len(value) % 4)

    def node(name, properties, children=()):
        text = name.encode() + b"\0"
        return (struct.pack(">I", 1) + text + bytes(-len(text) % 4) +
                b"".join(prop(*p) for p in properties.items()) + b"".join(children) + struct.pack(">I", 2))

    aliases = {"mtd0": b"/flash/partitions/partition@0\0"} if mtd_alias else {}
    chosen = {} if bootargs is None else {"bootargs": bootargs.encode() + b"\0"}
    table = node("partitions", {"compatible": b"fixed-partitions\0",
                                "#address-cells": struct.pack(">I", 1),
                                "#size-cells": struct.pack(">I", 1)},
                 [node(name, props) for name, props in parts])
    tree = node("", {"compatible": board.encode() + b"\0zte,zx279133\0"},
                [node("aliases", aliases), node("chosen", chosen),
                 node("flash", {}, [table])])
    tree += struct.pack(">I", 9)
    return (struct.pack(">10I", 0xd00dfeed, 56 + len(tree) + len(strings), 56,
                        56 + len(tree), 40, 17, 16, 0, len(strings), len(tree)) + bytes(16) + tree + strings)


UBI_BOOTARGS = ("root=/dev/ubiblock0_0 ubi.mtd=ubi ubi.block=0,rootfs "
                "rootfstype=squashfs ro rootwait console=ttyAMA0,115200n8")


def fdt_d840nubi(*, board="skyworth,sk-d840n", bootargs=UBI_BOOTARGS, changes=None,
                      readonly=True, alias_changes=None, extra=None):
    """Rebuilt D840N DTB (d840n-ubi): boot/bootweb/kernel/dtb/ubi in DT
    order plus the read-only u-boot-env aux node (last, overlaps boot, no
    alias). mtd1..mtd5 pin the five real partitions and /chosen carries the
    UBI bootargs verbatim (CONFIG_CMDLINE_FROM_BOOTLOADER)."""
    parts = {"boot": (0x0, 0x200000), "bootweb": (0x200000, 0x100000),
             "kernel": (0x300000, 0x1000000), "dtb": (0x1300000, 0x100000),
             "ubi": (0x1400000, 0xec00000), "u-boot-env": (0x180000, 0x20000)}
    parts.update(changes or {})
    if extra:
        parts[extra[0]] = extra[1]
    strings = bytearray()
    offsets = {}

    def prop(name, value):
        if name not in offsets:
            offsets[name] = len(strings)
            strings.extend(name.encode() + b"\0")
        return struct.pack(">III", 3, len(value), offsets[name]) + value + bytes(-len(value) % 4)

    def node(name, properties, children=()):
        text = name.encode() + b"\0"
        return (struct.pack(">I", 1) + text + bytes(-len(text) % 4) +
                b"".join(prop(*p) for p in properties.items()) + b"".join(children) + struct.pack(">I", 2))

    nodes = []
    for label, (off, size) in parts.items():
        props = {"label": label.encode() + b"\0", "reg": struct.pack(">II", off, size)}
        if label in ("boot", "u-boot-env") and readonly:
            props["read-only"] = b""
        nodes.append(node("partition@" + format(off, "x"), props))
    mtds = {"boot": 1, "bootweb": 2, "kernel": 3, "dtb": 4, "ubi": 5}
    aliases = {("mtd" + str(mtds[label])):
               ("/flash/partitions/partition@" + format(parts[label][0], "x")).encode() + b"\0"
               for label in mtds if label in parts}
    for name, value in (alias_changes or {}).items():
        if value is None:
            aliases.pop(name, None)
        else:
            aliases[name] = value
    chosen = {} if bootargs is None else {"bootargs": bootargs.encode() + b"\0"}
    table = node("partitions", {"compatible": b"fixed-partitions\0",
                                "#address-cells": struct.pack(">I", 1),
                                "#size-cells": struct.pack(">I", 1)}, nodes)
    tree = node("", {"compatible": board.encode() + b"\0zte,zx279133\0"},
                [node("aliases", aliases), node("chosen", chosen), node("flash", {}, [table])])
    tree += struct.pack(">I", 9)
    return (struct.pack(">10I", 0xd00dfeed, 56 + len(tree) + len(strings), 56,
                        56 + len(tree), 40, 17, 16, 0, len(strings), len(tree)) + bytes(16) + tree + strings)


def fdt_sg350h(*, board="star,sg350h", bootargs=None, changes=None, labels=None,
               readonly=True, mtd_alias=None, tables=1, concat=True,
               concat_size=SG350H_UBI, extra=None):
    """ZWRT SG350H DTB: the 7-partition table published once per flash
    controller (`tables` copies; the installed DTB carries two identical ones),
    plus the concat view ubi0 is attached over. No mtd aliases and no /chosen
    bootargs: the U-Boot environment supplies the cmdline."""
    strings = bytearray()
    offsets = {}

    def prop(name, value):
        if name not in offsets:
            offsets[name] = len(strings)
            strings.extend(name.encode() + b"\0")
        return struct.pack(">III", 3, len(value), offsets[name]) + value + bytes(-len(value) % 4)

    def node(name, properties, children=()):
        text = name.encode() + b"\0"
        return (struct.pack(">I", 1) + text + bytes(-len(text) % 4) +
                b"".join(prop(*p) for p in properties.items()) + b"".join(children) + struct.pack(">I", 2))

    def cells():
        return {"compatible": b"fixed-partitions\0",
                "#address-cells": struct.pack(">I", 1),
                "#size-cells": struct.pack(">I", 1)}

    children = []
    parts = list(SG350H_PARTS)
    if extra:
        # extra = (label, (offset, size)): an eighth partition, not read-only.
        parts.append((extra[0], extra[1][0], extra[1][1], False))
    for label, off, size, ro in parts:
        off, size = (changes or {}).get(label, (off, size))
        props = {"label": (labels or {}).get(label, label).encode() + b"\0",
                 "reg": struct.pack(">II", off, size)}
        if ro and readonly:
            props["read-only"] = b""
        children.append(node("partition@" + format(off, "x"), props))
    table = node("partitions", cells(), children)
    flashes = [node(name, {}, [table]) for name in ("flash", "nand")[:max(1, tables)]]
    extra_nodes = []
    if concat:
        extra_nodes.append(node("ubi-concat", {}, [node("partitions", cells(), [
            node("partition@0", {"label": b"ubi\0",
                                 "reg": struct.pack(">II", 0, concat_size)})])]))
    aliases = {"serial0": b"/soc/serial@10d0d000\0"}
    if mtd_alias:
        aliases[mtd_alias] = b"/flash/partitions/partition@0\0"
    chosen = {} if bootargs is None else {"bootargs": bootargs.encode() + b"\0"}
    tree = node("", {"compatible": board.encode() + b"\0zte,sg351-sg350-v1.1\0zte,zx279133\0"},
                [node("aliases", aliases), node("chosen", chosen)] + flashes + extra_nodes)
    tree += struct.pack(">I", 9)
    return (struct.pack(">10I", 0xd00dfeed, 56 + len(tree) + len(strings), 56,
                        56 + len(tree), 40, 17, 16, 0, len(strings), len(tree)) + bytes(16) + tree + strings)


def fdt_sg350h_stock(*, board="zte,133", changes=None, labels=None,
                     tables=1, sibling_128=True, drop_dynamic=False):
    """Vendor (stock firmware) SG350H DTB: the flash map is published as a
    `dynamic-partitions` container under the NAND controller, pointing by
    phandle at /part@256 (whole + 14 partitions) and, optionally, the 128 MiB
    /part@128 sibling. Node names are not stable across vendor drops, so the
    validator selects the 256 MiB table by its `whole` reg size."""
    strings = bytearray()
    offsets = {}

    def prop(name, value):
        if name not in offsets:
            offsets[name] = len(strings)
            strings.extend(name.encode() + b"\0")
        return struct.pack(">III", 3, len(value), offsets[name]) + value + bytes(-len(value) % 4)

    def node(name, properties, children=()):
        text = name.encode() + b"\0"
        return (struct.pack(">I", 1) + text + bytes(-len(text) % 4) +
                b"".join(prop(*p) for p in properties.items()) +
                b"".join(children) + struct.pack(">I", 2))

    def table(name, phandle, parts):
        kids = []
        for label, off, size in parts:
            off, size = (changes or {}).get(label, (off, size))
            # The vendor DTB names partition nodes after their label (e.g.
            # partition@boot), not the offset: whole and boot both start at 0,
            # and duplicate node paths would trip the duplicate-property gate.
            kids.append(node("partition@" + label.replace(" ", ""), {
                "label": (labels or {}).get(label, label).encode() + b"\0",
                "reg": struct.pack(">II", off, size)}))
        return node(name, {"phandle": struct.pack(">I", phandle),
                           "#address-cells": struct.pack(">I", 1),
                           "#size-cells": struct.pack(">I", 1)}, kids)

    containers = []
    if not drop_dynamic:
        for name in ("partitions", "partitions")[:max(1, tables)]:
            containers.append(node(name, {
                "compatible": b"dynamic-partitions\0",
                "partitions": struct.pack(">II", 0x30, 0x31),
                "partition-names": b"256MiB\000128MiB\0"}))
    nand = node("nand@01000000", {}, containers)
    nodes = [node("aliases", {"serial0": b"/soc/serial@10d0d000\0"}),
             node("soc", {}, [nand]),
             table("part@256", 0x30, SG350H_STOCK_PARTS)]
    if sibling_128:
        nodes.append(table("part@128", 0x31, SG350H_STOCK_PARTS_128))
    tree = node("", {"compatible": board.encode() + b"\0zte,zx279133\0"}, nodes)
    tree += struct.pack(">I", 9)
    return (struct.pack(">10I", 0xd00dfeed, 56 + len(tree) + len(strings), 56,
                        56 + len(tree), 40, 17, 16, 0, len(strings), len(tree)) + bytes(16) + tree + strings)


def ubi(length=0x20000):
    """One PEB-aligned UBI stream: EC header magic followed by erased pages."""
    data = bytearray(b"\xff" * length)
    data[0:4] = b"UBI#"
    return bytes(data)


def squashfs(length=300000):
    """Synthetic raw squashfs root, as carried by a stock sysupgrade.bin."""
    data = bytearray(b"\xff" * length)
    data[0:4] = b"hsqs"
    struct.pack_into("<I", data, 4, length)
    return bytes(data)


def zte_slot(fit_bytes, rootfs=b"", rootfs_ofs=None):
    """480-byte ZTE slot container: header + FIT (+ optional squashfs).
    Mirrors `zte-onu-kernel-slot` / `zte-onu-firmware`: FIT at +0x1e0, the
    rootfs at a 1 MiB boundary from there, both sizes recorded little-endian."""
    if rootfs:
        if rootfs_ofs is None:
            rootfs_ofs = (480 + len(fit_bytes) + 0xFFFFF) & ~0xFFFFF
        total = rootfs_ofs + len(rootfs)
    else:
        rootfs_ofs = 0
        total = 480 + len(fit_bytes)
    hdr = bytearray(480)
    struct.pack_into(">IIII", hdr, 0, 0x99999999, 0x44444444, 0x55555555, 0xAAAAAAAA)
    hdr[48:60] = b"ImmortalWrt "
    struct.pack_into("<I", hdr, 20, 1)
    struct.pack_into("<I", hdr, 84, total)          # whole slot image length
    struct.pack_into("<I", hdr, 88, len(fit_bytes)) # FIT data length
    struct.pack_into("<I", hdr, 92, 480)
    struct.pack_into("<I", hdr, 100, rootfs_ofs)
    struct.pack_into("<I", hdr, 104, total)
    struct.pack_into("<I", hdr, 108, len(rootfs))
    body = bytes(hdr) + fit_bytes
    if rootfs:
        body += bytes(rootfs_ofs - len(body)) + rootfs
    return body


def tar(items, *, directory=None, format=tarfile.USTAR_FORMAT):
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode="w", format=format) as archive:
        if directory:
            info = tarfile.TarInfo(directory)
            info.type = tarfile.DIRTYPE
            archive.addfile(info)
        for name, data in items:
            if isinstance(data, tarfile.TarInfo):
                archive.addfile(data)
            else:
                info = tarfile.TarInfo(name)
                info.size = len(data)
                archive.addfile(info, io.BytesIO(data))
    return output.getvalue()


def meta(board=BOARD, devices=("skyworth,sk-d840n", "zte,133")):
    return {"metadata_version": "1.1", "compat_version": "1.0",
            "supported_devices": list(devices),
            "version": {"board": board, "target": "zte/zx279133"}}


def meta_f7005():
    return meta(board=F7005_BOARD, devices=("zte,f7005mv3",))


def meta_sg350h():
    return meta(board=SG350H_BOARD, devices=("star,sg350h",))


def meta_sg350h_stock():
    """Vendor firmware identifies the platform as zte,133."""
    return meta(board=SG350H_BOARD, devices=("zte,133",))


def trailer(data, payload, kind=1):
    body = data + payload
    return body + struct.pack(">IIB3xI", 0x46577830, zlib.crc32(body) ^ 0xffffffff, kind, len(payload) + 16)


def sys_parts_f7005():
    return {"CONTROL": ("BOARD=" + F7005_BOARD + "\n").encode(), "kernel": uimage(),
            "dtb": fdt_f7005(), "rootfs.ubi": ubi()}


def sys_parts_d840nubi():
    return {"CONTROL": ("BOARD=" + BOARD + "\n").encode(), "kernel": uimage(),
            "dtb": fdt_d840nubi(), "rootfs.ubi": ubi()}


def sys_parts_sg350h(**dtb):
    """No dtb member: ZWRT ships the partition DTB inside the kernel1 FIT, so
    bootweb extracts it from the FIT exactly like a stock sysupgrade.bin. The
    kernel member carries the 480-byte ZTE container and the root member is a
    raw squashfs, which is what the concat UBI writer consumes."""
    return {"CONTROL": ("BOARD=" + SG350H_BOARD + "\n").encode(),
            "kernel": zte_slot(fit(dtb=fdt_sg350h(**dtb))), "rootfs.ubi": squashfs()}


def sys_parts_sg350h_stock(**dtb):
    """Vendor firmware: the DTB is one image inside the kernel0 FIT, so the
    package carries kernel+root only and bootweb extracts the map."""
    return {"CONTROL": ("BOARD=" + SG350H_BOARD + "\n").encode(),
            "kernel": zte_slot(fit(dtb=fdt_sg350h_stock(**dtb))), "rootfs.ubi": squashfs()}


def system(parts=None, *, metadata=None, metadata_raw=None,
           extras=(), directory=None, prefix=PREFIX, format=tarfile.USTAR_FORMAT):
    parts = sys_parts_d840nubi() if parts is None else parts
    # Metadata must match the CONTROL board of the package (bootweb checks it
    # against the runtime layout, not a compile-time board).
    if metadata is None and metadata_raw is None:
        control = parts.get("CONTROL", b"")
        if control.startswith(("BOARD=" + F7005_BOARD + "\n").encode()):
            metadata = meta_f7005()
        elif control.startswith(("BOARD=" + SG350H_BOARD + "\n").encode()):
            metadata = meta_sg350h()
        else:
            metadata = meta()
    data = tar([(prefix + "/" + name, value) for name, value in parts.items()] + list(extras),
               directory=prefix + "/" if directory is None else directory, format=format)
    payload = json.dumps(metadata).encode() if metadata_raw is None else metadata_raw
    return trailer(data, bytes(8) + payload)


def boot_parts(base, payload=None, *, changes=None):
    payload = b"C" * 0x160000 if payload is None else payload
    digest = hashlib.sha256(payload).hexdigest()
    control = ("FORMAT=sk-d840n-uboot-v1\nBOARD=" + BOARD + "\nBASE_SHA256=" + base +
               "\nPAYLOAD_SHA256=" + digest + "\nPAYLOAD_BYTES=1441792\n").encode()
    parts = {"CONTROL": control, "uboot.bin": payload,
             "sha256sums": (hashlib.sha256(control).hexdigest() + "  CONTROL\n" + digest + "  uboot.bin\n").encode()}
    parts.update(changes or {})
    return parts


def boot(base, **kwargs):
    return tar(boot_parts(base, **kwargs).items())


def nand_seed():
    return b"A" * 0x20000 + b"B" * 0x160000 + b"E" * 0x20000 + b"T" * 0x60000


def nand_seed_f7005():
    """First erase block is the fingerprint window and must hash to the test
    base (sha256 of b"B"*0x20000, see tools/build.py --test-*)."""
    return b"B" * 0x20000 + b"E" * 0x1e0000


def bootweb_uimage(payload=b"BOOTWEB-STAGE2-PAYLOAD", load=0x93000000,
                   magic=0x27051956, dcrc=None, size=None, hcrc=None,
                   os_=0x11, arch=0x16, type_=0x01, comp=0x00):
    """Legacy uImage exactly as tools/mk_sg350h_img.py produces it: the
    bw_self_upgrade() input. Defaults are all valid; the keyword arguments
    let tests corrupt individual fields."""
    import struct as _struct, zlib as _zlib
    if size is None:
        size = len(payload)
    if dcrc is None:
        dcrc = _zlib.crc32(payload) & 0xFFFFFFFF
    name = b"bootweb-sg350h".ljust(32, b"\0")
    hdr = _struct.pack(">IIIIIIIBBBB32s", magic, 0, 0, size, load, load,
                       dcrc, os_, arch, type_, comp, name)
    if hcrc is None:
        hdr = hdr[:4] + _struct.pack(">I", _zlib.crc32(hdr) & 0xFFFFFFFF) + hdr[8:]
    return hdr + payload

def overlay_peb(image_seq, vol_id, lnum, payload):
    """One mapped PEB as the kernel would leave it: EC header, VID header and
    data. Used to prove the in-place install frees overlay LEBs instead of
    walking past them, and that 清空配置 drops exactly those blocks."""
    def crc(b):
        return zlib.crc32(bytes(b)) ^ 0xFFFFFFFF
    ec = bytearray(64)
    ec[0:4] = b"UBI#"
    ec[4] = 1
    struct.pack_into(">Q", ec, 8, 1)          # erase counter
    struct.pack_into(">I", ec, 16, 0x800)     # VID offset
    struct.pack_into(">I", ec, 20, 0x1000)    # data offset
    struct.pack_into(">I", ec, 24, image_seq)
    struct.pack_into(">I", ec, 60, crc(ec[:60]))
    vid = bytearray(64)
    vid[0:4] = b"UBI!"
    vid[4] = 1
    vid[5] = 1                                # dynamic volume
    struct.pack_into(">I", vid, 8, vol_id)
    struct.pack_into(">I", vid, 12, lnum)
    struct.pack_into(">I", vid, 20, 0x1000)   # data_size
    struct.pack_into(">I", vid, 24, 1)        # used_ebs
    struct.pack_into(">I", vid, 60, crc(vid[:60]))
    peb = bytearray(b"\xff" * 0x20000)
    peb[0:64] = ec
    peb[0x800:0x840] = vid
    peb[0x1000:0x1000 + len(payload)] = payload
    return bytes(peb)
