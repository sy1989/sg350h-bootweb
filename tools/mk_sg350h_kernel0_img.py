#!/usr/bin/env python3
"""Pack SG350H bootweb for the stock zxboot -> kernel0 path.

Different from mk_sg350h_img.py (legacy uImage for manual bootcmd chaining),
this script emits the format zxboot expects on kernel0:

    ZTE 480-byte header + FIT image with standalone payload

The FIT carries bootweb at load/entry 0x93000000 and publishes several
configuration names so whichever #conf@... zxboot builds from the board VID
will select the same standalone payload.  The resulting file is padded to a
2 MiB or 4 MiB erase-block-aligned window at the head of kernel0; the ZWRT DTB
must move ubiconcat0 past that window (see tools/patch_sg350h_dtb_reserve.py).

Usage:
  python3 tools/mk_sg350h_kernel0_img.py --reserve 2m
  python3 tools/mk_sg350h_kernel0_img.py --reserve 4m
"""
import argparse
import hashlib
import os
import struct
import sys
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOAD_ADDR = 0x93000000
ERASE_BLOCK = 0x20000

# 480-byte header copied from SG350H免拆刷机/sg350h_initramfs_ok.bin, whose
# magic/CRC/layout were verified against real zxboot boot.  Fields 0x54/0x58/
# 0x60/0x64/0x68/0x6c are patched below; the slot table is kept verbatim.
ZTE_HEADER = bytes.fromhex(
    "999999994444444455555555aaaaaaaa00000000000000000000000000000000"
    "0000000056312e332e3100000000000000000000000000000000000000000000"
    "0000000000000000000000000000000001000000e4563b0104553b01e0010000"
    "8d07982a00000000e4563b010000000000002000000000020000200200000000"
    "000020020000000200002004000000005a58494320313333475f535441522055"
    "4e492056312e332e310000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "000000000000000000000000010000009788bfbb323032343036323230343537"
    "313300000000000000000000ffffffff00000010ffff000056312e3000000000"
    "0000000000000000313333470000000000000000000000000000000000000000"
    "0330000000e0000243574657313730333238313030310000ffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
)
assert len(ZTE_HEADER) == 480, len(ZTE_HEADER)

# zxboot appends #conf@%08x (VID-derived) and can also fall back to
# #conf@133/#conf@131/...  Publishing all of them makes the selection moot.
CONF_NAMES = [
    "conf@133",
    "conf@00080001",
    "conf@00080030",
    "conf@00080060",
    "conf@00080062",
    "conf@00080002",
    "conf@00080003",
    "conf@131",
    "conf@132",
    "conf@133E",
]

FDT_MAGIC = 0xD00DFEED
BEGIN_NODE = 1
END_NODE = 2
PROP = 3
END = 9


class FdtBuilder:
    """Minimal flattened-device-tree writer, enough for a FIT image."""

    def __init__(self):
        self.struct = bytearray()
        self.strings = bytearray()
        self.name_off = {}

    def _align(self):
        while len(self.struct) % 4:
            self.struct.append(0)

    def _string(self, name):
        if name not in self.name_off:
            self.name_off[name] = len(self.strings)
            self.strings.extend(name.encode("ascii") + b"\x00")
        return self.name_off[name]

    def begin_node(self, name):
        self.struct.extend(struct.pack(">I", BEGIN_NODE))
        self.struct.extend(name.encode("ascii") + b"\x00")
        self._align()

    def end_node(self):
        self.struct.extend(struct.pack(">I", END_NODE))

    def prop(self, name, value):
        value = bytes(value)
        off = self._string(name)
        self.struct.extend(struct.pack(">III", PROP, len(value), off))
        self.struct.extend(value)
        self._align()

    def build(self):
        self.struct.extend(struct.pack(">I", END))
        struct_off = 0x38          # 40-byte header + 16-byte reserve-map terminator
        strings_off = struct_off + len(self.struct)
        total = strings_off + len(self.strings)
        hdr = struct.pack(
            ">10I", FDT_MAGIC, total, struct_off, strings_off, 0x28,
            17, 16, 0, len(self.strings), len(self.struct),
        )
        return hdr + b"\x00" * 16 + bytes(self.struct) + bytes(self.strings)


def parse_reserve(text):
    value = text.strip().lower()
    if value in ("2m", "2", "0x200000", "2097152"):
        return 0x200000
    if value in ("4m", "4", "0x400000", "4194304"):
        return 0x400000
    raise argparse.ArgumentTypeError("reserve must be 2m or 4m")


def read_payload(path):
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] == b"\x27\x05\x19\x56":
        if len(data) < 64:
            sys.exit("truncated uImage: %s" % path)
        magic, _hcrc, _ts, size, load, entry, _dcrc, os_id, arch, typ, comp, _name = \
            struct.unpack_from(">IIIIIIIBBBB32s", data, 0)
        if load != LOAD_ADDR or entry != LOAD_ADDR:
            sys.exit("uImage load/entry is 0x%08x/0x%08x, expected 0x%08x"
                     % (load, entry, LOAD_ADDR))
        if os_id != 0x11 or arch != 0x16 or typ != 0x01 or comp != 0x00:
            sys.exit("uImage is not os=u-boot/arch=arm64/standalone/none")
        data = data[64:64 + size]
    if not data:
        sys.exit("empty payload: %s" % path)
    return data


def make_fit(payload, timestamp, load, entry):
    f = FdtBuilder()
    f.begin_node("")
    f.prop("timestamp", struct.pack(">I", timestamp))
    f.prop("description", b"SG350H bootweb standalone for kernel0\x00")

    f.begin_node("images")
    f.prop("#address-cells", struct.pack(">I", 2))
    f.prop("#size-cells", struct.pack(">I", 1))
    f.begin_node("kernel@133")
    f.prop("description", b"bootweb standalone\x00")
    f.prop("data", payload)
    # The vendor bootm's fit_image_load() only accepts kernel/firmware/
    # kernel_noload for a `kernel = "..."` config entry.  Use firmware as the
    # container type while keeping os=u-boot so bootm dispatches to
    # do_bootm_standalone() and jumps to our entry point.
    f.prop("type", b"firmware\x00")
    f.prop("arch", b"arm64\x00")
    f.prop("os", b"u-boot\x00")
    f.prop("compression", b"none\x00")
    f.prop("load", struct.pack(">Q", load))
    f.prop("entry", struct.pack(">Q", entry))
    f.prop("reg", b"\x00" * 12)
    f.end_node()                     # kernel@133
    f.end_node()                     # images

    f.begin_node("configurations")
    f.prop("#address-cells", struct.pack(">I", 2))
    f.prop("#size-cells", struct.pack(">I", 1))
    f.prop("default", b"conf@133\x00")
    for name in CONF_NAMES:
        f.begin_node(name)
        f.prop("description", b"Boot bootweb standalone\x00")
        f.prop("kernel", b"kernel@133\x00")
        f.prop("reg", b"\x00" * 12)
        f.end_node()
    f.end_node()                     # configurations
    f.end_node()                     # root
    fit = f.build()
    # Sanity: FIT itself must be a valid flattened device tree.
    if struct.unpack_from(">I", fit, 0)[0] != FDT_MAGIC:
        sys.exit("internal error: bad FIT magic")
    if struct.unpack_from(">I", fit, 4)[0] != len(fit):
        sys.exit("internal error: FIT totalsize mismatch")
    return fit


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default=os.path.join(ROOT, ".build", "bootweb-ram-sg350h.bin"),
                    help="raw bootweb binary, or an existing legacy uImage")
    ap.add_argument("--out", default=None)
    ap.add_argument("--reserve", type=parse_reserve, default=0x200000,
                    help="kernel0 bytes reserved for bootweb: 2m or 4m")
    ap.add_argument("--load", type=lambda s: int(s, 0), default=LOAD_ADDR)
    ap.add_argument("--entry", type=lambda s: int(s, 0), default=None)
    ap.add_argument("--timestamp", type=lambda s: int(s, 0), default=0)
    a = ap.parse_args()

    if a.entry is None:
        a.entry = a.load
    payload = read_payload(a.bin)
    fit = make_fit(payload, a.timestamp, a.load, a.entry)
    fit_window = a.reserve - len(ZTE_HEADER)
    if len(fit) > fit_window:
        sys.exit("FIT is %d bytes, larger than %d-byte window" % (len(fit), fit_window))
    fit_padded = fit + b"\xff" * (fit_window - len(fit))
    if a.reserve % ERASE_BLOCK:
        sys.exit("reserve must be erase-block aligned")

    hdr = bytearray(ZTE_HEADER)
    struct.pack_into("<I", hdr, 0x54, a.reserve)             # total image size
    struct.pack_into("<I", hdr, 0x58, len(fit_padded))       # FIT data length
    struct.pack_into("<I", hdr, 0x60, zlib.crc32(fit_padded) & 0xffffffff)
    struct.pack_into("<I", hdr, 0x64, 0)                     # rootfs offset
    struct.pack_into("<I", hdr, 0x68, a.reserve)             # total size
    struct.pack_into("<I", hdr, 0x6c, 0)                     # rootfs size
    blob = bytes(hdr) + fit_padded
    assert len(blob) == a.reserve

    default_out = "bootweb-sg350h-kernel0-%dm.img" % (a.reserve // 0x100000)
    out = os.path.abspath(a.out or os.path.join(ROOT, "out", default_out))
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(blob)

    print("wrote %s (%d bytes = %d header + %d FIT + %d pad)"
          % (out, len(blob), len(ZTE_HEADER), len(fit), len(fit_padded) - len(fit)))
    print("payload=%d load=0x%08x entry=0x%08x fit_crc=0x%08x"
          % (len(payload), a.load, a.entry, zlib.crc32(fit_padded) & 0xffffffff))
    print("configs:", ", ".join(CONF_NAMES))
    print("install: nand erase 0x200000 0x%x" % a.reserve)
    print("         tftpboot 0x93000000 %s" % os.path.basename(out))
    print("         nand write 0x93000000 0x200000 0x%x" % a.reserve)
    print("bootcmd stays: zxboot  (BootImageNum must be 0)")
    print("sha256", hashlib.sha256(blob).hexdigest())


if __name__ == "__main__":
    main()
