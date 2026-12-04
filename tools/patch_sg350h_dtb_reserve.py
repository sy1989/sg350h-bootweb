#!/usr/bin/env python3
"""Reserve 2 MiB or 4 MiB of kernel0 for a zxboot-booted bootweb image.

The ZWRT DTB maps kernel0 (0x200000..0x4200000) as ubiconcat0 and concatenates
it with ubiconcat1 into the UBI MTD.  A bootweb image living at the head of
kernel0 would be overwritten by UBI wear levelling unless ubiconcat0 is moved
forward.  This script patches the DTB in place (same string/property lengths):

    partition@200000 (ubiconcat0) -> partition@400000 / partition@600000
    reg: (0x200000, 0x2000000)    -> (new_start, 0x2000000 - reserve)
    ubi-concat*/partitions/partition@0 reg size: 0xd300000 - reserve

Both the SPI-NAND and parallel-NAND partition nodes are patched, as are both
ubi-concat and ubi-concat-spi consumers.  No phandle or other property changes.

Usage:
  python3 tools/patch_sg350h_dtb_reserve.py --dtb ../sg350h-inner.dtb
"""
import argparse
import hashlib
import os
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FDT_MAGIC = 0xD00DFEED
BEGIN_NODE, END_NODE, PROP, END = 1, 2, 3, 9
UBI_SIZE = 0xD300000
KERNEL0_START = 0x200000
KERNEL0_SIZE = 0x2000000


def be32(d, off):
    return struct.unpack_from(">I", d, off)[0]


def put32(d, off, value):
    struct.pack_into(">I", d, off, value)


def parse_fdt(d):
    if be32(d, 0) != FDT_MAGIC:
        sys.exit("not a flattened device tree")
    total = be32(d, 4)
    struct_off, strings_off = be32(d, 8), be32(d, 12)
    strings_size = be32(d, 0x20)
    strtab = d[strings_off:strings_off + strings_size]

    def string(off):
        end = strtab.index(0, off)
        return strtab[off:end].decode("ascii", "replace")

    nodes = []
    stack = []
    o = struct_off
    while o < total:
        tag = be32(d, o)
        o += 4
        if tag == BEGIN_NODE:
            start = o
            end = d.index(0, o)
            name = d[start:end].decode("ascii", "replace")
            o = ((end + 4) & ~3)
            stack.append(name or "/")
            path = "/" + "/".join(stack[1:]) if len(stack) > 1 else "/"
            nodes.append({"path": path, "name": name, "name_off": start, "props": {}})
        elif tag == END_NODE:
            if stack:
                stack.pop()
        elif tag == PROP:
            length = be32(d, o)
            name_off = be32(d, o + 4)
            o += 8
            name = string(name_off)
            if nodes:
                nodes[-1]["props"][name] = (o, length)
            o += (length + 3) & ~3
        elif tag == END:
            break
        else:
            sys.exit("bad FDT tag %d at 0x%x" % (tag, o))
    return nodes


def prop_u32s(d, node, name, count):
    entry = node["props"].get(name)
    if not entry:
        sys.exit("%s has no %s property" % (node["path"], name))
    off, length = entry
    if length != 4 * count:
        sys.exit("%s.%s has length %d, expected %d" % (node["path"], name, length, 4 * count))
    return off, list(struct.unpack_from(">" + "I" * count, d, off))


def parse_reserve(text):
    value = text.strip().lower()
    if value in ("2m", "2", "0x200000", "2097152"):
        return 0x200000
    if value in ("4m", "4", "0x400000", "4194304"):
        return 0x400000
    raise argparse.ArgumentTypeError("reserve must be 2m or 4m")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dtb", default=os.path.join(os.path.dirname(ROOT), "sg350h-inner.dtb"))
    ap.add_argument("--out", default=None)
    ap.add_argument("--reserve", type=parse_reserve, default=0x200000)
    a = ap.parse_args()

    with open(a.dtb, "rb") as f:
        src = f.read()
    d = bytearray(src)
    nodes = parse_fdt(d)
    new_start = KERNEL0_START + a.reserve
    new_size = KERNEL0_SIZE - a.reserve
    new_ubi_size = UBI_SIZE - a.reserve
    new_name = "partition@%x" % new_start
    patches = []

    for node in nodes:
        if not node["path"].endswith("/partitions/partition@200000"):
            continue
        label_entry = node["props"].get("label")
        if not label_entry:
            continue
        off, length = label_entry
        label = d[off:off + length].rstrip(b"\x00").decode("ascii", "replace")
        if label != "ubiconcat0":
            continue
        if len(new_name) != len(node["name"]):
            sys.exit("node name length changed for %s" % node["path"])
        patches.append((node["name_off"], new_name.encode("ascii")))
        reg_off, reg = prop_u32s(d, node, "reg", 2)
        if tuple(reg) != (KERNEL0_START, KERNEL0_SIZE):
            sys.exit("unexpected ubiconcat0 reg on %s: %s"
                     % (node["path"], [hex(x) for x in reg]))
        patches.append((reg_off, struct.pack(">II", new_start, new_size)))

    for path in ("/ubi-concat/partitions/partition@0",
                 "/ubi-concat-spi/partitions/partition@0"):
        matches = [n for n in nodes if n["path"] == path]
        if len(matches) != 1:
            sys.exit("expected one %s, found %d" % (path, len(matches)))
        reg_off, reg = prop_u32s(d, matches[0], "reg", 2)
        if reg[0] != 0 or reg[1] != UBI_SIZE:
            sys.exit("unexpected %s reg: %s" % (path, [hex(x) for x in reg]))
        patches.append((reg_off + 4, struct.pack(">I", new_ubi_size)))

    expected = 2 * 3  # two ubiconcat0 nodes (name + two reg words), two ubi sizes
    if len(patches) != 6:
        sys.exit("expected 6 patches, produced %d -- wrong DTB?" % len(patches))
    for off, value in patches:
        d[off:off + len(value)] = value

    suffix = "%dm" % (a.reserve // 0x100000)
    out = os.path.abspath(a.out or os.path.join(ROOT, "out", "sg350h-inner-reserve-" + suffix + ".dtb"))
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(d)

    # Re-parse the output and confirm exactly what changed.
    check = parse_fdt(d)
    seen = []
    for node in check:
        if node["path"].endswith("/partitions/partition@200000") or \
           node["path"].endswith("/partitions/partition@%x" % new_start):
            label = node["props"].get("label")
            if label and d[label[0]:label[0] + label[1]].rstrip(b"\x00") == b"ubiconcat0":
                _, reg = prop_u32s(d, node, "reg", 2)
                seen.append((node["name"], reg))
    print("wrote %s (%d bytes, same size as source)" % (out, len(d)))
    print("ubiconcat0 -> %s" % seen)
    print("ubi concat size 0x%x -> 0x%x" % (UBI_SIZE, new_ubi_size))
    print("requires: ubiformat / ubi rebuild after flashing this DTB")
    print("sha256", hashlib.sha256(d).hexdigest())


if __name__ == "__main__":
    main()
