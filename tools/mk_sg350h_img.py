#!/usr/bin/env python3
"""Pack the SG350H bootweb standalone binary into a legacy uImage.

The SG350H install procedure (docs/INSTALL-SG350H.md) loads bootweb with
`nand read 0x93000000 0x4300000 <len>` and `bootm 0x93000000 serve`, so the
uImage load address must be 0x93000000. The entry point comes from the ELF
header produced by tools/build.py --sg350h --vendor-ram.

The image is written to the free tail of "others" (0x4300000..0x4700000, a
4 MiB window that the vendor never touches), so the practical size ceiling is
that window; the real image is well under 256 KiB.

Usage:
  python3 tools/mk_sg350h_img.py                # -> out/bootweb-sg350h.img
  python3 tools/mk_sg350h_img.py --timestamp 0  # reproducible
"""
import argparse
import os
import struct
import sys
import zlib

UIMAGE_MAGIC = 0x27051956
OS_UBOOT = 0x11
ARCH_ARM64 = 0x16
TYPE_STANDALONE = 0x01
COMP_NONE = 0x00
LOAD_ADDR = 0x93000000
SLOT_LIMIT = 0x400000  # BW_SG350H_BOOTWEB_SIZE

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default=os.path.join(ROOT, ".build", "bootweb-ram-sg350h.bin"))
    ap.add_argument("--elf", default=os.path.join(ROOT, ".build", "bootweb-ram-sg350h.elf"))
    ap.add_argument("--out", default=os.path.join(ROOT, "out", "bootweb-sg350h.img"))
    ap.add_argument("--load", type=lambda s: int(s, 0), default=LOAD_ADDR)
    ap.add_argument("--entry", type=lambda s: int(s, 0), default=None)
    ap.add_argument("--timestamp", type=int, default=0,
                    help="uImage header time field; 0 keeps the pack reproducible")
    ap.add_argument("--name", default="bootweb-sg350h")
    a = ap.parse_args()

    with open(a.bin, "rb") as f:
        data = f.read()
    raw = len(data)
    # Pad the uImage PAYLOAD so the whole file (64-byte header included) ends on
    # an erase-block boundary. Everything downstream works in 128 KiB blocks:
    # `nand write`, the web self-upgrade, and `nand read ... 0x40000` in the
    # bootcmd. A 192 KiB image would leave half of the second block holding
    # whatever was there before. The padding is part of the payload, so the
    # uImage size field and data CRC cover it and bw_upgrade_validate() still
    # matches exactly. 0xFF is inert for both bootm and the flasher.
    data += b"\xff" * (-(len(data) + 64) % 0x20000)
    if len(data) + 64 > SLOT_LIMIT:
        sys.exit("bootweb image exceeds the %d-byte window at 0x4300000" % SLOT_LIMIT)

    if a.entry is None:
        with open(a.elf, "rb") as f:
            elf = f.read(0x20)
        if elf[:4] != b"\x7fELF":
            sys.exit("%s is not an ELF file" % a.elf)
        a.entry = struct.unpack("<Q", elf[0x18:0x20])[0]

    name = a.name.encode()[:32].ljust(32, b"\x00")
    hdr = struct.pack(">IIIIIIIBBBB32s", UIMAGE_MAGIC, 0, a.timestamp, len(data),
                      a.load, a.entry, zlib.crc32(data) & 0xffffffff,
                      OS_UBOOT, ARCH_ARM64, TYPE_STANDALONE, COMP_NONE, name)
    hdr = hdr[:4] + struct.pack(">I", zlib.crc32(hdr) & 0xffffffff) + hdr[8:]

    out = os.path.abspath(a.out)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(hdr + data)
    blob = hdr + data
    total = len(blob)
    assert total % 0x20000 == 0, "image is not erase-block aligned"
    print("wrote %s (%d bytes = %d payload + %d pad) load=0x%08x entry=0x%08x data_crc=0x%08x whole_crc=0x%08x"
          % (out, len(blob), raw, len(data) - raw, a.load, a.entry,
             zlib.crc32(data) & 0xffffffff, zlib.crc32(blob) & 0xffffffff))
    print("nand write length: 0x%x (%d)" % (total, total))
    print("install: tftpboot 0x93000000 %s" % os.path.basename(out))
    print("         nand erase 0x4300000 0x400000")
    print("         nand write 0x93000000 0x4300000 0x%x" % total)
    print("run:     nand read 0x93000000 0x4300000 0x%x; bootm 0x93000000 serve" % total)
    import hashlib
    print("sha256", hashlib.sha256(blob).hexdigest())


if __name__ == "__main__":
    main()
