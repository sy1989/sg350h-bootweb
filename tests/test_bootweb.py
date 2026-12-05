import ctypes as C
import gzip
import hashlib
import http.client
import importlib.util
import json
from pathlib import Path
import os
import random
import shutil
import socket
import subprocess
import struct
import sys
import tarfile
import tempfile
import threading
import time
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from host.core import Core, EnvStatus, LAYOUTS, Port, Result, Task, ValidationError
from host.simulator import SparseNand
from fixtures import (BOARD, F7005_BOARD, F7005_PREFIX, PREFIX, SG350H_BOARD,
                      SG350H_PREFIX, UBI_BOOTARGS, boot, fdt_f7005, fdt_d840nubi,
                      fdt_sg350h, fdt_sg350h_stock, fit, meta, meta_f7005,
                      meta_sg350h, meta_sg350h_stock, nand_seed, nand_seed_f7005,
                      overlay_peb,
                      root, squashfs, sys_parts_f7005, sys_parts_d840nubi,
                      sys_parts_sg350h, sys_parts_sg350h_stock, system, tar,
                      trailer, ubi, uimage, bootweb_uimage, zte_slot)


class ValidatorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.core = Core()

    def reject(self, data, message=None, **kwargs):
        with self.assertRaisesRegex(ValidationError, message or "."):
            self.core.validate(data, **kwargs)

    def test_hash_and_crc_vectors(self):
        # Real mkfs.jffs2 clean marker, not a mutually-consistent synthetic CRC.
        self.assertEqual(root(), bytes.fromhex("851903200c000000b1b01ee4"))
        for n in (0, 1, 55, 56, 63, 64, 65, 4096, 65536, 131073):
            data = bytes((i * 37) % 256 for i in range(n))
            result = C.create_string_buffer(65)
            self.core.lib.bw_sha256(data, n, result)
            self.assertEqual(result.value.decode(), hashlib.sha256(data).hexdigest())
            self.assertEqual(self.core.lib.bw_crc32(data, n), zlib.crc32(data))

    def test_layouts_sizes_order_and_fixed_targets(self):
        result = self.core.validate(system(), layout="d840n-ubi")
        self.assertEqual(result.layout, 0)
        self.assertEqual([s.name for s in result.writes], [b"rootfs.ubi", b"dtb", b"kernel"])
        self.assertEqual([s.offset for s in result.writes], [0x1400000, 0x1300000, 0x300000])
        self.assertEqual([s.capacity for s in result.writes], [0xec00000, 0x100000, 0x1000000])
        self.assertFalse(result.report()["flashable_release"])
        self.assertEqual(self.core.validate(system(format=tarfile.GNU_FORMAT)).count, 3)
        # The default layout of the binding is the rebuilt D840N V13 table.
        self.assertEqual(self.core.validate(system()).layout, 0)

    def test_sg350h_table_is_registered(self):
        # Layout 2 publishes the measured BTL fingerprint by default and plans
        # both real targets: ubi0 (mapped across the two concat halves) and the
        # kernel1 slot. The root stays raw squashfs and is streamed as UBI.
        self.assertEqual(LAYOUTS["sg350h"], 2)
        self.assertRegex(self.core.base_for("sg350h"), r"^[0-9a-f]{64}$")
        result = self.core.validate(system(sys_parts_sg350h(), prefix=SG350H_PREFIX),
                                    layout="sg350h")
        self.assertEqual(result.count, 2)
        self.assertEqual([s.name for s in result.writes[:result.count]],
                         [b"rootfs.ubi", b"kernel1"])
        self.assertEqual([s.offset for s in result.writes[:result.count]],
                         [0x200000, 0x2200000])
        self.assertEqual([s.capacity for s in result.writes[:result.count]],
                         [0xd300000, 0x2000000])
        self.assertTrue(result.root_generated)

    def test_accepts_upstream_root_member_alias(self):
        # sysupgrade-tar.sh names the root member "root"; bootweb must accept it
        # without a repack and still report the canonical span name.
        parts = sys_parts_d840nubi()
        parts["root"] = parts.pop("rootfs.ubi")
        result = self.core.validate(system(parts), layout="d840n-ubi")
        self.assertEqual([s.name for s in result.writes], [b"rootfs.ubi", b"dtb", b"kernel"])

    def test_wrong_board_base_and_metadata(self):
        p = sys_parts_d840nubi()
        p["CONTROL"] = b"BOARD=other\n"
        self.reject(system(p), "CONTROL board")
        self.reject(system(), "unknown/unadapted", base="0" * 64)
        for key, bad in (("metadata_version", "1.2"), ("compat_version", "2.0"),
                         ("supported_devices", ["other", "other"]),
                         ("version", {"board": BOARD, "target": "other"})):
            m = meta()
            m[key] = bad
            self.reject(system(metadata=m))
        raw = json.dumps(meta()).encode().replace(b'"metadata_version":', b'"metadata_version":"1.1","metadata_version":')
        self.reject(system(metadata_raw=raw), "JSON")
        raw = json.dumps(meta()).encode().replace(b'"version"', b'"ver\\u0073ion"')
        self.reject(system(metadata_raw=raw), "JSON")

    def raw(self, data, layout):
        result, error = Result(), C.create_string_buffer(192)
        rc = self.core.lib.bw_validate(data, len(data),
                                       self.core.bases["d840n-ubi"].encode(), layout,
                                       C.byref(result), error)
        return rc, error.value.decode()

    def test_fdt_geometry_alias_and_protection(self):
        self.core.validate(system(), layout="d840n-ubi")
        cases = [dict(board="other"),
                 dict(changes={"boot": (0x0, 0x100000)}),
                 dict(changes={"bootweb": (0x200000, 0x200000)}),
                 dict(changes={"kernel": (0x300000, 0x800000)}),
                 dict(changes={"dtb": (0x1300000, 0x200000)}),
                 dict(changes={"ubi": (0x1600000, 0xea00000)}),
                 dict(changes={"u-boot-env": (0x180000, 0x10000)}),
                 dict(alias_changes={"mtd2": b"/flash/partitions/partition@300000\0"}),
                 dict(alias_changes={"mtd2": None}),
                 dict(alias_changes={"mtd6": b"/flash/partitions/partition@1400000\0"}),
                 dict(extra=("factory", (0x10000000, 0x100000))), dict(readonly=False)]
        for case in cases:
            with self.subTest(case=case):
                p = sys_parts_d840nubi()
                p["dtb"] = fdt_d840nubi(**case)
                self.reject(system(p), "FDT")
        # A DTB from the other supported table is rejected by the D840N parser.
        p = sys_parts_d840nubi()
        p["dtb"] = fdt_f7005()
        self.reject(system(p), "wrong FDT board")
        # Ids 0 (D840N), 1 (F7005), 2 (SG350H/ZWRT) and 3 (SG350H/stock) exist;
        # every other id fails.
        for layout in (4, 5, 0xffffffff):
            rc, message = self.raw(system(), layout)
            self.assertNotEqual(rc, 0, layout)
            self.assertIn("unsupported partition layout id", message)
        for off, word in ((0, 0), (4, 39), (8, 0xfffffffc), (12, 0), (16, 56), (36, 0xffffffff)):
            p = sys_parts_d840nubi()
            data = bytearray(p["dtb"])
            struct.pack_into(">I", data, off, word)
            p["dtb"] = bytes(data)
            self.reject(system(p), "FDT")

    def test_bad_crc_and_truncated_kernel(self):
        for off, text in ((4, "header CRC"), (70, "data CRC")):
            p = sys_parts_d840nubi()
            data = bytearray(p["kernel"])
            data[off] ^= 1
            p["kernel"] = bytes(data)
            self.reject(system(p), text)
        for arg in (dict(load=0x88000000), dict(entry=0x88000000), dict(arch=2), dict(comp=0), dict(size=1)):
            p = sys_parts_d840nubi()
            p["kernel"] = uimage(**arg)
            self.reject(system(p), "uImage")
        # The root member is now a whole UBI container, never a JFFS2 node.
        p = sys_parts_d840nubi()
        p["rootfs.ubi"] = root(0x20007)
        self.reject(system(p), "root is neither")

    def test_fdt_bootargs_and_disabled_ancestors_cannot_override_layout(self):
        old = "console=ttyAMA0,115200n8 root=/dev/mtdblock5 rootfstype=jffs2 ro rootwait"
        for case in (dict(bootargs=None), dict(bootargs=old),
                     dict(bootargs=UBI_BOOTARGS.replace("rootfstype=squashfs", "rootfstype=ubifs")),
                     dict(bootargs=UBI_BOOTARGS.replace("ubi.mtd=ubi ", "")),
                     dict(bootargs=UBI_BOOTARGS + " mtdparts=spi-nand0"),
                     dict(bootargs=UBI_BOOTARGS + " root=/dev/ubiblock0_0")):
            p = sys_parts_d840nubi()
            p["dtb"] = fdt_d840nubi(**case)
            with self.subTest(case=case):
                self.reject(system(p), "UBI root semantics")

    def test_each_capacity_and_oversized_tar_size(self):
        for part, size in (("kernel", 0x1000001), ("dtb", 0x100001)):
            p = sys_parts_d840nubi()
            p[part] = bytes(size)
            self.reject(system(p), "capacity")
        # Advertise an oversized rootfs.ubi member without allocating 236 MiB.
        data = bytearray(tar([(PREFIX + "/rootfs.ubi", b"R")]))
        data[124:136] = f"{0xec00001:011o}\0".encode()
        data[148:156] = b"        "
        data[148:156] = f"{sum(data[:512]):06o}\0 ".encode()
        self.reject(trailer(bytes(data), bytes(8) + json.dumps(meta()).encode()), "truncated")

    def test_missing_duplicate_special_and_paths(self):
        for name in ("CONTROL", "kernel", "dtb"):
            p = sys_parts_d840nubi()
            del p[name]
            self.reject(system(p), "missing")
        # rootfs.ubi is mandatory: a missing/empty root member is not a PEB.
        p = sys_parts_d840nubi()
        del p["rootfs.ubi"]
        self.reject(system(p), "missing archive member")
        for name in ("CONTROL", "kernel", "dtb", "rootfs.ubi"):
            self.reject(system(extras=[(PREFIX + "/" + name, b"X")]), "duplicate")
        for path in ("../outside", "/etc/shadow", PREFIX + "/../CONTROL", "CONTROL", PREFIX + "/script", PREFIX + "//rootfs.ubi"):
            self.reject(system(extras=[(path, b"X")]), "member/path")
        for kind in (tarfile.SYMTYPE, tarfile.LNKTYPE, tarfile.DIRTYPE, tarfile.FIFOTYPE, tarfile.XHDTYPE):
            info = tarfile.TarInfo(PREFIX + "/rootfs.ubi")
            info.type = kind
            self.reject(system(extras=[("ignored", info)]))

    def test_fwtool_crc_chain_and_archive_end(self):
        valid = system()
        data = bytearray(valid)
        data[1024] ^= 1
        self.reject(bytes(data), "fwtool CRC")
        self.core.validate(trailer(valid, b"not a verified cryptographic signature", 0))
        for count in (1, 15, 16, 512, 1024, 4096):
            self.reject(valid[:-count])
        # Nonzero data after the first tar end, with a repaired outer CRC.
        data = bytearray(tar([(PREFIX + "/" + k, v) for k, v in sys_parts_d840nubi().items()]))
        data[-512] = 1
        self.reject(trailer(bytes(data), bytes(8) + json.dumps(meta()).encode()), "tar end")
        self.reject(tar([(PREFIX + "/" + k, v) for k, v in sys_parts_d840nubi().items()]), "fwtool")

    def test_uboot_packages_are_rejected(self):
        # Neither remaining table accepts a U-Boot payload; the old CONTROL /
        # sha256sums contract is gone, so every U-Boot package must fail closed.
        base = self.core.base_for("d840n-ubi")
        for payload in (None, b"C" * 1, b"C" * 0x160000, b"C" * 0x200000):
            with self.subTest(payload=len(payload or b"")):
                with self.assertRaisesRegex(ValidationError, "U-Boot updates are not supported"):
                    self.core.validate(boot(base, payload=payload), base=base, layout="d840n-ubi")

    def test_random_inputs_and_mutations_are_bounded(self):
        rng = random.Random(840)
        for _ in range(150):
            self.reject(rng.randbytes(rng.randrange(1536, 65536)))
        good = system()
        for _ in range(80):
            data = bytearray(good)
            i = rng.randrange(len(data) - 16)
            data[i] ^= rng.randrange(1, 256)
            self.reject(bytes(data))


class EngineHarness:
    @classmethod
    def setUpClass(cls):
        cls.core = Core(testing=True)

    def execute(self, data, nand, layout="d840n-ubi", flags=0):
        error, scratch = C.create_string_buffer(192), C.create_string_buffer(0x20000)
        ubi = C.create_string_buffer(0x1000000)
        rc = self.core.lib.bw_execute_ex(data, len(data), self.core.base_for(layout).encode(), LAYOUTS[layout],
                                          flags, C.byref(nand.port), scratch, len(scratch), ubi, len(ubi), error)
        self.assertEqual(nand.errors, [])
        return rc, error.value.decode()

    def clear_overlay(self, nand):
        """Call the 清空配置 writer directly: no package, no confirm step."""
        dropped = C.c_uint32(0)
        error, scratch = C.create_string_buffer(192), C.create_string_buffer(0x20000)
        rc = self.core.lib.bw_sg350h_clear_overlay(C.byref(nand.port), scratch,
                                                   len(scratch), C.byref(dropped), error)
        self.assertEqual(nand.errors, [])
        return rc, dropped.value, error.value.decode()


class EnvTests(EngineHarness, unittest.TestCase):
    def check(self, nand):
        error, status = C.create_string_buffer(192), EnvStatus()
        rc = self.core.lib.bw_env_check(C.byref(nand.port), C.create_string_buffer(0x20000),
                                       0x20000, C.byref(status), error)
        self.assertEqual(rc, 0, error.value.decode())
        return status

    def test_erased_env_is_repaired_and_mac_is_minted(self):
        seed = bytearray(nand_seed())
        seed[0x180000:0x1a0000] = b"\xff" * 0x20000
        nand = SparseNand(bytes(seed), capabilities=0x1ff)
        self.assertTrue(self.check(nand).needs_repair)
        error = C.create_string_buffer(192)
        token = b"0123456789abcdef" * 4
        rc = self.core.lib.bw_env_repair(C.byref(nand.port), token,
                                         C.create_string_buffer(0x20000), 0x20000, error)
        self.assertEqual(rc, 0, error.value.decode())
        status = self.check(nand)
        self.assertFalse(status.needs_repair)
        self.assertTrue(status.crc_ok and status.version_ok)
        self.assertEqual(status.ethaddr.decode(), "f4:a2:01:23:45:67")
        env = nand.read(0x180000, 0x20000)
        self.assertIn(b"envver=1\0", env)
        self.assertIn(b"mtd read bootweb 0x98000000 0 0x100000", env)
        self.assertIn(b"1024k@0x200000(bootweb)", env)
        self.assertIn(b"241664k@0x1400000(ubi)", env)
        self.assertIn(b"setenv bootargs root=/dev/ubiblock0_0", env)
        self.assertNotIn(b"rescue", env)

    def test_repair_needs_its_own_capability(self):
        nand = SparseNand(nand_seed(), capabilities=0x07)
        error = C.create_string_buffer(192)
        rc = self.core.lib.bw_env_repair(C.byref(nand.port), b"0" * 64,
                                         C.create_string_buffer(0x20000), 0x20000, error)
        self.assertNotEqual(rc, 0)
        self.assertIn("gate is locked", error.value.decode())
        self.assertEqual(nand.events, [])

    @staticmethod
    def block(variables, size=0x80000):
        body = b"".join(k + b"=" + v + b"\0" for k, v in variables)
        block = bytearray(b"\0" * size)
        block[4:4 + len(body)] = body
        block[0:4] = struct.pack("<I", zlib.crc32(bytes(block[4:])) & 0xffffffff)
        return block

    def test_sg350h_bootcmd_edit_keeps_every_other_variable(self):
        """The SG350H env is 512 KiB with the CRC over all of it. The page edits
        bootcmd in place: MAC, mtdparts and bootargs must survive byte for
        byte. Only the leading erase block is rewritten; the tail blocks keep
        their real bytes, which still take part in the whole-block CRC."""
        block = self.block([
            (b"baudrate", b"115200"),
            (b"bootcmd", b"zxboot"),
            (b"ethaddr", b"00:29:47:00:00:32"),
            (b"mtdparts", b"mtdparts=nand0:262144k@0x0(whole),2048k@0x0(boot)"),
            (b"ipaddr", b"192.168.1.1"),
        ])
        block[0x40000:0x4000a] = b"TAIL-MARK!"   # second erase block, must survive
        block[0:4] = struct.pack("<I", zlib.crc32(bytes(block[4:])) & 0xffffffff)
        nand = SparseNand(nand_seed(), capabilities=0x1ff, layout="sg350h",
                          sg350h_restore=True)
        nand.place(0x180000, bytes(block))
        status = self.core.env_check_block(port=nand.port)
        self.assertTrue(status.crc_ok)
        self.assertEqual(status.ethaddr.decode(), "00:29:47:00:00:32")
        self.assertEqual(self.core.env_get("bootcmd", port=nand.port), "zxboot")
        value = "mtd read kernel1 0x88000000 0 0x2000000; bootm 0x88000000"
        self.core.env_set("bootcmd", value, port=nand.port)
        status = self.core.env_check_block(port=nand.port)
        self.assertTrue(status.crc_ok, "the rewritten 512 KiB block must carry a valid CRC")
        self.assertEqual(self.core.env_get("bootcmd", port=nand.port), value)
        raw = nand.read(0x180000, 0x80000)
        for kept in (b"ethaddr=00:29:47:00:00:32\0",
                     b"mtdparts=mtdparts=nand0:262144k@0x0(whole),2048k@0x0(boot)\0",
                     b"ipaddr=192.168.1.1\0"):
            self.assertIn(kept, raw)
        self.assertEqual(raw[0x1000:0x1010], b"\0" * 16,
                         "pages after the variables are zero, not the block head again")
        self.assertEqual(raw[0x40000:0x4000a], b"TAIL-MARK!",
                         "the tail blocks are not erased or rewritten")
        erases = [off for kind, off in nand.events if kind == "erase"]
        writes = [off for kind, off in nand.events if kind == "write"]
        self.assertEqual(erases, [0x180000], "only the leading erase block is erased")
        self.assertTrue(writes)
        self.assertTrue(all(0x180000 <= off < 0x1A0000 for off in writes),
                        "no page outside the leading erase block is written")

    def test_sg350h_bootcmd_edit_skips_a_bad_leading_block(self):
        """When the first erase block is already bad, U-Boot reads the env from
        the next good block and compacts the image. The editor must follow the
        same map: write the new header/variables into the first good block and
        compute the 512 KiB CRC over the compacted image, not over the bad
        physical block."""
        block = self.block([
            (b"baudrate", b"115200"),
            (b"bootcmd", b"zxboot"),
            (b"ethaddr", b"00:29:47:00:00:32"),
            (b"mtdparts", b"mtdparts=nand0:262144k@0x0(whole),2048k@0x0(boot)"),
        ])
        nand = SparseNand(nand_seed(), capabilities=0x1ff, layout="sg350h",
                          sg350h_restore=True)
        nand.bad.add(0x180000)                       # first env erase block
        nand.place(0x1A0000, bytes(block[:0x20000]))
        nand.place(0x1C0000, bytes(block[0x20000:0x40000]))
        nand.place(0x1E0000, bytes(block[0x40000:0x60000]))
        status = self.core.env_check_block(port=nand.port)
        self.assertTrue(status.crc_ok, "the compacted env must validate")
        self.assertEqual(self.core.env_get("bootcmd", port=nand.port), "zxboot")
        bad_before = nand.read(0x180000, 0x20000)

        value = "mtd read kernel1 0x88000000 0 0x2000000; bootm 0x88000000"
        self.core.env_set("bootcmd", value, port=nand.port)

        status = self.core.env_check_block(port=nand.port)
        self.assertTrue(status.crc_ok, "readback must match U-Boot's compacted view")
        self.assertEqual(self.core.env_get("bootcmd", port=nand.port), value)

        erases = [off for kind, off in nand.events if kind == "erase"]
        writes = [off for kind, off in nand.events if kind == "write"]
        self.assertEqual(erases, [0x1A0000], "the first good block is rewritten")
        self.assertTrue(writes)
        self.assertTrue(all(0x1A0000 <= off < 0x1C0000 for off in writes),
                        "no page is written to the bad block or the tail")

        logical = (nand.read(0x1A0000, 0x20000) + nand.read(0x1C0000, 0x20000) +
                   nand.read(0x1E0000, 0x20000) + b"\0" * 0x20000)
        self.assertEqual(struct.unpack("<I", logical[:4])[0],
                         zlib.crc32(logical[4:]) & 0xffffffff)
        self.assertIn(b"bootcmd=" + value.encode() + b"\0", logical)
        self.assertIn(b"ethaddr=00:29:47:00:00:32\0", logical)
        self.assertEqual(nand.read(0x180000, 0x20000), bad_before,
                         "the bad block itself is never touched")

    def test_env_edit_refuses_a_broken_block_and_bad_text(self):
        block = self.block([(b"bootcmd", b"zxboot"), (b"ethaddr", b"00:29:47:00:00:32")])
        block[0] ^= 1                                    # CRC no longer matches
        nand = SparseNand(nand_seed(), capabilities=0x1ff, layout="sg350h",
                          sg350h_restore=True)
        nand.place(0x180000, bytes(block))
        with self.assertRaises(ValidationError) as raised:
            self.core.env_set("bootcmd", "bootm", port=nand.port)
        self.assertIn("CRC is invalid", str(raised.exception))
        self.assertEqual(nand.events, [], "a broken block is refused before any erase")

        good = self.block([(b"bootcmd", b"zxboot")])
        nand.place(0x180000, bytes(good))
        with self.assertRaises(ValidationError) as raised:
            self.core.env_set("bootcmd", "bootm\nreboot", port=nand.port)
        self.assertIn("printable ASCII", str(raised.exception))
        with self.assertRaises(ValidationError) as raised:
            self.core.env_set("bootcmd", "x" * 1025, port=nand.port)
        self.assertIn("longer than 1024", str(raised.exception))

    def test_env_text_replace_rewrites_the_whole_listing(self):
        """The text editor is a whole-block replacement, not an edit: what the
        textarea says is the new env. Variables left out disappear, the CRC is
        recomputed over the full 512 KiB, and the tail blocks keep their bytes."""
        block = self.block([
            (b"bootcmd", b"zxboot"),
            (b"ethaddr", b"00:29:47:00:00:32"),
            (b"mtdparts", b"mtdparts=nand0:262144k@0x0(whole)"),
            (b"ipaddr", b"192.168.1.1"),
        ])
        block[0x40000:0x4000a] = b"TAIL-MARK!"
        block[0:4] = struct.pack("<I", zlib.crc32(bytes(block[4:])) & 0xffffffff)
        nand = SparseNand(nand_seed(), capabilities=0x1ff, layout="sg350h",
                          sg350h_restore=True)
        nand.place(0x180000, bytes(block))
        self.assertTrue(self.core.env_check_block(port=nand.port).crc_ok)

        text = ("bootcmd=nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000; zxboot\n"
                "ethaddr=00:29:47:00:00:32\n"
                "baudrate=115200\n")
        self.core.env_replace(text, port=nand.port)

        status = self.core.env_check_block(port=nand.port)
        self.assertTrue(status.crc_ok, "the rebuilt block must carry a valid CRC")
        self.assertEqual(self.core.env_get("bootcmd", port=nand.port),
                         "nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000; zxboot")
        self.assertEqual(self.core.env_get("baudrate", port=nand.port), "115200")
        raw = nand.read(0x180000, 0x80000)
        self.assertIn(b"baudrate=115200\0", raw)
        self.assertNotIn(b"mtdparts=", raw, "variables absent from the text are gone")
        self.assertNotIn(b"ipaddr=", raw)
        self.assertEqual(raw[0x40000:0x4000a], b"TAIL-MARK!",
                         "the tail blocks are neither erased nor rewritten")
        erases = [off for kind, off in nand.events if kind == "erase"]
        self.assertEqual(erases, [0x180000], "only the leading erase block is erased")

    def test_env_text_replace_validates_before_erasing(self):
        """Every line is checked before the first erase: a bad line must leave
        the block exactly as it was, not half rewritten."""
        block = self.block([(b"bootcmd", b"zxboot")])
        nand = SparseNand(nand_seed(), capabilities=0x1ff, layout="sg350h",
                          sg350h_restore=True)
        nand.place(0x180000, bytes(block))
        before = nand.read(0x180000, 0x80000)

        for text, message in (
                ("bootcmd=zxboot\nnot-a-pair\n", "key=value"),
                ("boot cmd=zxboot\n", "invalid characters"),
                ("bootcmd=line\nbreak\n", "key=value"),
                ("bootcmd=" + "x" * 1025 + "\n", "longer than 1024"),
                ("\n\n", "no variables")):
            with self.assertRaises(ValidationError) as raised:
                self.core.env_replace(text, port=nand.port)
            self.assertIn(message, str(raised.exception))
        self.assertEqual(nand.events, [], "nothing is erased for a rejected text")
        self.assertEqual(nand.read(0x180000, 0x80000), before)

    def test_ubi_format_writes_ec_headers_and_one_layout_volume(self):
        """Rebuilding the ZWRT UBI lays an EC header on every good PEB and the
        layout volume only at the head of the concat range; the volume table is
        empty, so first boot creates rootfs_data afresh."""
        nand = SparseNand(nand_seed(), capabilities=0x1ff, layout="sg350h",
                          sg350h_restore=True)
        seq = 0x11223344
        result = self.core.ubi_format_range(0x200000, 0x80000, seq=seq, port=nand.port)
        self.assertEqual(result["done"], 4)
        self.assertEqual(result["skipped"], 0)
        for i in range(4):
            peb = nand.read(0x200000 + i * 0x20000, 0x1000)
            self.assertEqual(peb[:4], b"UBI#")
            self.assertEqual(peb[4], 1)
            self.assertEqual(int.from_bytes(peb[16:20], "big"), 0x800)
            self.assertEqual(int.from_bytes(peb[20:24], "big"), 0x1000)
            self.assertEqual(int.from_bytes(peb[24:28], "big"), seq)
            self.assertEqual(int.from_bytes(peb[60:64], "big"),
                             zlib.crc32(peb[:60]) ^ 0xffffffff)
        for lnum in (0, 1):
            vid = nand.read(0x200000 + lnum * 0x20000 + 0x800, 64)
            self.assertEqual(vid[:4], b"UBI!")
            self.assertEqual(vid[5], 1)                  # dynamic
            self.assertEqual(int.from_bytes(vid[8:12], "big"), 0x7FFFEFFF)
            self.assertEqual(int.from_bytes(vid[12:16], "big"), lnum)
            self.assertEqual(int.from_bytes(vid[60:64], "big"),
                             zlib.crc32(vid[:60]) ^ 0xffffffff)
        vtbl = nand.read(0x201000, 0x1000)
        self.assertEqual(vtbl[:168], b"\0" * 168, "the rebuilt UBI has no volumes")
        self.assertEqual(int.from_bytes(vtbl[168:172], "big"),
                         zlib.crc32(b"\0" * 168) ^ 0xffffffff)
        # A range without the layout volume gets EC headers only.
        self.core.ubi_format_range(0x4c00000, 0x40000, seq=seq, layout=False, port=nand.port)
        self.assertEqual(nand.read(0x4c00000, 4), b"UBI#")
        self.assertEqual(nand.read(0x4c00000 + 0x800, 4), b"\xff\xff\xff\xff")
        self.assertEqual(nand.read(0x4c20000, 4), b"UBI#")

    def test_ubi_format_leaves_bad_pebs_alone(self):
        nand = SparseNand(nand_seed(), capabilities=0x1ff, layout="sg350h",
                          sg350h_restore=True)
        nand.bad.add(0x220000)
        result = self.core.ubi_format_range(0x200000, 0x80000, port=nand.port)
        self.assertEqual(result["skipped"], 1)
        self.assertEqual(nand.read(0x220000, 4), b"\xff\xff\xff\xff")
        self.assertNotIn(("erase", 0x220000), nand.events)

    def test_f7005_env_at_0x280000_without_envver_is_clean(self):
        # The vendor F7005 env is a plain CRC block at 0x280000 with no envver.
        nand = SparseNand(nand_seed(), capabilities=0x1ff)
        body = (b"baudrate=115200\0"
                b"bootcmd=nand read 0x93000000 0x4c0000 0x40000\0"
                b"ethaddr=54:2b:76:8b:0b:ea\0")
        env = bytearray(b"\xff" * 0x20000)
        env[4:4 + len(body)] = body
        env[0:4] = struct.pack("<I", zlib.crc32(bytes(env[4:])) & 0xffffffff)
        nand.blocks[0x280000] = env
        status, error = EnvStatus(), C.create_string_buffer(192)
        rc = self.core.lib.bw_env_check_at(C.byref(nand.port), 0x280000,
                                           C.create_string_buffer(0x20000), 0x20000,
                                           C.byref(status), 0, error)
        self.assertEqual(rc, 0, error.value.decode())
        self.assertTrue(status.crc_ok)
        self.assertTrue(status.version_ok)
        self.assertFalse(status.needs_repair)
        self.assertEqual(status.ethaddr.decode(), "54:2b:76:8b:0b:ea")


class EngineTests(EngineHarness, unittest.TestCase):
    def test_test_and_production_profiles_cannot_mix(self):
        # A package validated against the synthetic test base must not pass the
        # production library, even on the default D840N layout.
        with self.assertRaises(ValidationError):
            Core().validate(system(), base=self.core.bases["d840n-ubi"])
        self.assertNotEqual(self.core.bases["d840n-ubi"],
                            Core().bases["d840n-ubi"])

    def test_system_write_order_readback_and_protected_bytes(self):
        seed, p = nand_seed(), sys_parts_d840nubi()
        nand = SparseNand(seed)
        rc, error = self.execute(system(p), nand)
        self.assertEqual(rc, 0, error)
        writes = [off for op, off in nand.events if op == "write"]
        groups = []
        for off in writes:
            part = "root" if off >= 0x1400000 else "dtb" if off >= 0x1300000 else "kernel"
            if not groups or part != groups[-1]:
                groups.append(part)
        self.assertEqual(groups, ["root", "dtb", "kernel"])
        for label, off in (("rootfs.ubi", 0x1400000), ("dtb", 0x1300000), ("kernel", 0x300000)):
            self.assertEqual(nand.read(off, len(p[label])), p[label])
        # boot (layer2+env) and the standalone bootweb partition stay untouched.
        self.assertEqual(nand.read(0, 0x200000), seed)
        self.assertEqual(nand.read(0x200000, 0x100000), b"\xff" * 0x100000)

    def test_root_writes_need_phase_capability(self):
        # RAM/ECC/backup and the native-layout gate open, root stays closed.
        nand = SparseNand(nand_seed(), capabilities=0x27)
        rc, error = self.execute(system(), nand)
        self.assertNotEqual(rc, 0)
        self.assertIn("root partition writes are disabled", error)
        self.assertEqual(nand.events, [])
        # The kernel/dtb-only form no longer exists: rootfs.ubi is mandatory.
        p = sys_parts_d840nubi()
        del p["rootfs.ubi"]
        nand = SparseNand(nand_seed(), capabilities=0x27)
        rc, error = self.execute(system(p), nand)
        self.assertNotEqual(rc, 0)
        self.assertIn("missing archive member", error)
        self.assertEqual(nand.events, [])

    def test_uboot_packages_are_rejected_without_touching_nand(self):
        seed = nand_seed()
        nand = SparseNand(seed)
        rc, error = self.execute(boot(self.core.base_for("d840n-ubi")), nand)
        self.assertNotEqual(rc, 0)
        self.assertIn("U-Boot updates are not supported", error)
        self.assertEqual(nand.events, [])

    def test_all_rejection_paths_erase_nothing(self):
        for caps in (0, 0x07, 0x27):
            nand = SparseNand(nand_seed(), capabilities=caps)
            rc, _ = self.execute(system(), nand)
            self.assertNotEqual(rc, 0, caps)
            self.assertEqual(nand.events, [])
        for defect in ("unknown-base", "kernel-all-bad", "dtb-all-bad", "ecc-read"):
            nand = SparseNand(nand_seed())
            if defect == "unknown-base":
                nand.blocks[0x20000][0] ^= 1
            if defect == "kernel-all-bad":
                nand.bad.update(range(0x300000, 0x1300000, 0x20000))
            if defect == "dtb-all-bad":
                nand.bad.update(range(0x1300000, 0x1400000, 0x20000))
            if defect == "ecc-read":
                nand.fail_read.add(0x0)
            rc, _ = self.execute(system(), nand)
            self.assertNotEqual(rc, 0, defect)
            self.assertEqual(nand.events, [], defect)

    def test_badblock_skip_stays_inside_partition(self):
        nand = SparseNand(nand_seed())
        nand.bad.add(0x1400000)
        p = sys_parts_d840nubi()
        rc, error = self.execute(system(p), nand)
        self.assertEqual(rc, 0, error)
        self.assertNotIn(("erase", 0x1400000), nand.events)
        self.assertEqual(nand.read(0x1420000, len(p["rootfs.ubi"])), p["rootfs.ubi"])

    def test_io_and_readback_failures_never_success(self):
        for defect in ("erase", "write", "readback", "protected"):
            nand = SparseNand(nand_seed())
            if defect == "erase":
                nand.fail_erase.add(0x1420000)
            elif defect == "write":
                nand.fail_write.add(0x1400000)
            elif defect == "readback":
                nand.corrupt_readback = 0x1400000
            else:
                nand.mutate_protected = True
            rc, error = self.execute(system(), nand)
            self.assertNotEqual(rc, 0, (defect, error))
            if defect != "protected":
                self.assertFalse(any(op == "write" and off < 0x1400000 for op, off in nand.events))

    def test_kernel_dtb_fault_injection_never_reports_success(self):
        # Incompressible payload so the kernel spans several 2 KiB pages and the
        # injected power loss lands mid-image rather than before the first page.
        parts = sys_parts_d840nubi()
        parts["kernel"] = uimage(gzip.compress(b"".join(
            hashlib.sha256(bytes([i & 0xff])).digest() for i in range(400)), mtime=0))
        data, seed = system(parts), nand_seed()
        cases = {
            "erase-fail": lambda n: n.fail_erase.add(0x400000),
            "power-loss-page": lambda n: n.fail_write.add(0x300000 + 3 * 0x800),
            "readback-mismatch": lambda n: setattr(n, "corrupt_readback", 0x300000),
            "protected-mutation": lambda n: setattr(n, "mutate_protected", True),
            "dtb-all-bad": lambda n: n.bad.update(range(0x1300000, 0x1400000, 0x20000)),
        }
        for name, setup in cases.items():
            with self.subTest(case=name):
                nand = SparseNand(seed)
                setup(nand)
                rc, error = self.execute(data, nand)
                self.assertNotEqual(rc, 0, (name, error))
                self.assertTrue(error, name)
                # boot (layer2+env) and bootweb stay byte-identical after every
                # failed run; no success is reported.
                if name != "protected-mutation":
                    self.assertEqual(nand.read(0, 0x200000), seed)
                self.assertEqual(nand.read(0x200000, 0x100000), b"\xff" * 0x100000)
                self.assertFalse(any(off < 0x300000 for _, off in nand.events))
                if name == "power-loss-page":
                    self.assertIn(("write", 0x300000 + 2 * 0x800), nand.events)
                    self.assertNotIn(("write", 0x300000 + 3 * 0x800), nand.events)

    def test_failed_update_still_audits_protected_regions(self):
        nand = SparseNand(nand_seed())
        nand.mutate_protected = True
        nand.fail_write.add(0x300000)
        rc, error = self.execute(system(), nand)
        self.assertNotEqual(rc, 0)
        self.assertIn("protected region hash changed", error)


class F7005Tests(EngineHarness, unittest.TestCase):
    """Layout 1: F7005MV3 5-partition table, UBI root, no env repair below 0x700000."""
    def package(self, replace=None, **kwargs):
        parts = sys_parts_f7005()
        parts.update(replace or {})
        return system(parts, prefix=F7005_PREFIX, **kwargs)

    def reject(self, data, message, **kwargs):
        with self.assertRaises(ValidationError) as raised:
            self.core.validate(data, layout="f7005", **kwargs)
        if message:
            self.assertIn(message, str(raised.exception))
        return raised.exception

    def test_spans_follow_the_new_table(self):
        result = self.core.validate(self.package(), layout="f7005")
        self.assertEqual(result.layout, 1)
        self.assertEqual([result.writes[i].name.decode() for i in range(result.count)],
                         ["rootfs.ubi", "kernel"])
        self.assertEqual([result.writes[i].offset for i in range(result.count)],
                         [0x1700000, 0x700000])
        self.assertEqual([result.writes[i].capacity for i in range(result.count)],
                         [0xe900000, 0x1000000])

    def test_metadata_must_match_the_runtime_layout(self):
        # fixtures.system() infers F7005 metadata from the CONTROL board, so the
        # plain package above already proves the positive case. Negative cases:
        self.reject(self.package(metadata=meta()), "wrong metadata board/target")
        self.reject(self.package(metadata=meta(board="zte_other", devices=("zte,f7005mv3",))),
                    "wrong metadata board/target")
        self.reject(self.package(metadata=meta(board=F7005_BOARD,
                                               devices=("skyworth,sk-d840n",))),
                    "missing supported device identifiers")
        # Identical duplicates are harmless and have been produced by
        # OpenWrt's append-metadata; they must not block a stock sysupgrade.
        self.core.validate(self.package(metadata=meta(board=F7005_BOARD,
                                                      devices=("zte,f7005mv3", "zte,f7005mv3"))),
                           layout="f7005")
        # And the D840N layout must not accept an F7005-metadata package either.
        with self.assertRaises(ValidationError) as raised:
            self.core.validate(system(metadata=meta_f7005()), layout="d840n-ubi")
        self.assertIn("wrong metadata board/target", str(raised.exception))

    def test_accepts_upstream_root_member_alias(self):
        parts = sys_parts_f7005()
        parts["root"] = parts.pop("rootfs.ubi")
        result = self.core.validate(system(parts, prefix=F7005_PREFIX), layout="f7005")
        self.assertEqual(result.count, 2)
        self.assertEqual(result.writes[0].name.decode(), "rootfs.ubi")

    def test_accepts_table_without_whole_flash(self):
        parts = sys_parts_f7005()
        parts["dtb"] = fdt_f7005(whole=False)
        result = self.core.validate(system(parts, prefix=F7005_PREFIX), layout="f7005")
        self.assertEqual(result.count, 2)
        self.assertEqual(result.writes[1].name.decode(), "kernel")

    def test_accepts_fit_kernel_container(self):
        parts = sys_parts_f7005()
        parts["kernel"] = fit()
        result = self.core.validate(system(parts, prefix=F7005_PREFIX), layout="f7005")
        self.assertEqual(result.count, 2)
        self.assertEqual(result.writes[1].name.decode(), "kernel")
        self.assertEqual(result.writes[1].length, len(parts["kernel"]))
        self.assertEqual(result.writes[1].offset, 0x700000)

    def test_rejects_malformed_fit_kernel(self):
        for bad in (fit(empty_data=True), fit(kernel="kernel-2"), fit(drop_config=True)):
            self.reject(self.package({"kernel": bad}), "FIT")
        truncated = bytearray(fit())
        truncated[4:8] = struct.pack(">I", len(truncated) + 0x100)
        self.reject(self.package({"kernel": bytes(truncated)}), "FIT")

    def test_rejects_wrong_board_or_wrong_table(self):
        self.reject(self.package({"dtb": fdt_d840nubi()}), "wrong FDT board")
        self.reject(self.package({"dtb": fdt_f7005(board="skyworth,sk-d840n")}), "wrong FDT board")
        self.reject(self.package({"dtb": fdt_f7005(changes={"ubi": (0x1600000, 0xe900000)})}),
                    "FDT layout mismatch")
        self.reject(self.package({"dtb": fdt_f7005(mtd_alias="mtd0")}), "unexpected mtd alias")
        self.reject(self.package({"dtb": fdt_f7005(bootargs="root=/dev/ubiblock0_0")}),
                    "must not carry bootargs")
        self.reject(self.package({"dtb": fdt_f7005(labels={"others": "misc"})}),
                    "FDT partition order/label changed")

    def test_builds_ubi_from_stock_squashfs_root(self):
        # A stock sysupgrade.bin root is raw squashfs; execution must build the
        # same layout ubinize would create and write it through the normal path.
        p = sys_parts_f7005()
        raw = squashfs(300000)
        p["rootfs.ubi"] = raw
        data = system(p, prefix=F7005_PREFIX)
        result = self.core.validate(data, layout="f7005")
        self.assertEqual(result.root_generated, 1)
        nand = SparseNand(nand_seed_f7005(), layout="f7005")
        rc, error = self.execute(data, nand, "f7005")
        self.assertEqual(rc, 0, error)
        image = nand.read(0x1700000, 0x50000)
        self.assertEqual(image[0:4], b"UBI#")
        self.assertEqual(image[0x20000:0x20004], b"UBI#")
        self.assertEqual(image[0x800:0x804], b"UBI!")
        self.assertEqual(image[0x20800:0x20804], b"UBI!")
        vtbl = image[0x1000:0x1000 + 2 * 172]
        self.assertEqual(struct.unpack_from(">I", vtbl, 0)[0], 3)
        self.assertEqual(vtbl[16:22], b"rootfs")
        self.assertEqual(struct.unpack_from(">I", vtbl, 172)[0], 1864 - 2 - 3 - 42)
        self.assertEqual(vtbl[172 + 16:172 + 27], b"rootfs_data")
        # First rootfs LEB is PEB 2, whose user data starts at 0x41000.
        self.assertEqual(nand.read(0x1741000, 8), raw[:8])

    def test_generated_ubi_skips_bad_blocks(self):
        p = sys_parts_f7005()
        p["rootfs.ubi"] = squashfs(300000)
        data = system(p, prefix=F7005_PREFIX)
        nand = SparseNand(nand_seed_f7005(), layout="f7005")
        nand.bad.add(0x1700000)
        rc, error = self.execute(data, nand, "f7005")
        self.assertEqual(rc, 0, error)
        self.assertNotIn(("erase", 0x1700000), nand.events)
        self.assertEqual(nand.read(0x1720000, 4), b"UBI#")
        self.assertEqual(nand.read(0x1761000, 8), squashfs(300000)[:8])

    def test_stock_sysupgrade_without_dtb_uses_fit_dtb(self):
        # OpenWrt sysupgrade-tar.sh packs CONTROL/kernel/root only; for a FIT
        # the DTB is inside the kernel container and must still be validated.
        # F7005 has no on-flash dtb slot.
        p = sys_parts_f7005()
        del p["dtb"]
        p["kernel"] = fit(dtb=fdt_f7005())
        p["rootfs.ubi"] = squashfs(300000)
        data = system(p, prefix=F7005_PREFIX)
        result = self.core.validate(data, layout="f7005")
        self.assertEqual(result.count, 2)
        self.assertEqual(result.root_generated, 1)
        nand = SparseNand(nand_seed_f7005(), layout="f7005")
        rc, error = self.execute(data, nand, "f7005")
        self.assertEqual(rc, 0, error)
        self.assertNotIn(("erase", 0x4C0000), nand.events)

    def test_rejects_non_ubi_or_unaligned_root(self):
        self.reject(self.package({"rootfs.ubi": ubi(0x18000)}), "PEB-aligned")
        bad = bytearray(ubi())
        bad[0:4] = b"XXXX"
        self.reject(self.package({"rootfs.ubi": bytes(bad)}), "root is neither")
        self.reject(self.package({"rootfs.ubi": ubi(0x10000)}), "PEB-aligned")
        parts = sys_parts_f7005()
        del parts["rootfs.ubi"]
        self.reject(system(parts, prefix=F7005_PREFIX), "missing archive member")

    def test_rejects_oversized_kernel(self):
        self.reject(self.package({"kernel": uimage() + b"\0" * 0x1000000}), "capacity")

    def test_rejects_uboot_updates_on_layout_one(self):
        self.reject(boot(self.core.base_for("f7005")), "U-Boot updates are not supported")
        self.reject(system(), "unexpected archive member")

    def test_execute_never_touches_protected_area(self):
        seed, parts = nand_seed_f7005(), sys_parts_f7005()
        nand = SparseNand(seed, layout="f7005")
        rc, error = self.execute(self.package(parts), nand, "f7005")
        self.assertEqual(rc, 0, error)
        self.assertEqual(nand.read(0x700000, len(parts["kernel"])), parts["kernel"])
        self.assertEqual(nand.read(0x1700000, len(parts["rootfs.ubi"])), parts["rootfs.ubi"])
        self.assertFalse(any(0x4C0000 <= off < 0x500000 for _, off in nand.events))
        self.assertEqual(nand.read(0, 0x200000), seed)
        self.assertFalse(any(off < 0x700000 for _, off in nand.events))

    def test_read_only_attach_refuses_kernel_and_root_spans(self):
        nand = SparseNand(nand_seed_f7005(), capabilities=0x07, layout="f7005")
        rc, error = self.execute(self.package(), nand, "f7005")
        self.assertNotEqual(rc, 0)
        self.assertIn("native layout gate is locked", error)
        self.assertEqual(nand.events, [])


class SG350HTests(EngineHarness, unittest.TestCase):
    """Layout 2: the ZWRT 7-partition table of star,sg350h. A package that
    passes the CONTROL/metadata/FIT/DTB gates produces a two-target plan: the
    concat ubi0 (written PEB by PEB across ubiconcat0/ubiconcat1) and the
    kernel1 slot."""

    WRITER = ""

    def package(self, replace=None, **kwargs):
        parts = sys_parts_sg350h()
        parts.update(replace or {})
        return system(parts, prefix=SG350H_PREFIX, **kwargs)

    def kernel(self, **kwargs):
        return {"kernel": zte_slot(fit(dtb=fdt_sg350h(**kwargs)))}

    def reject(self, data, message, **kwargs):
        with self.assertRaises(ValidationError) as raised:
            self.core.validate(data, layout="sg350h", **kwargs)
        if message:
            self.assertIn(message, str(raised.exception))
        return raised.exception

    def test_vendor_header_field_84_is_the_slot_length_not_the_fit_length(self):
        """Regression for the real ImmortalWrt sysupgrade.bin (ZWRT Beta
        1.4.0): LE32 @84 is the length of the WHOLE kernel member (7,284,816),
        LE32 @88 is the FIT length (7,284,328, equal to the FIT totalsize),
        LE32 @92 is the FIT offset (480). Reading @84 as the FIT length made
        `480 + <whole image> > <whole image>` and rejected every release
        package with "kernel slot FIT offset/size is out of range"."""
        import struct
        fit_bytes = fit(dtb=fdt_sg350h())
        slot = bytearray(zte_slot(fit_bytes))
        self.assertEqual(struct.unpack_from("<I", slot, 84)[0], len(slot))
        self.assertEqual(struct.unpack_from("<I", slot, 88)[0], len(fit_bytes))
        self.assertEqual(struct.unpack_from("<I", slot, 92)[0], 480)
        self.core.validate(self.package({"kernel": bytes(slot)}), layout="sg350h")
        # The FIT span is still bounded: a header claiming more FIT bytes than
        # the member carries must not reach the erase path.
        bad = bytearray(slot)
        struct.pack_into("<I", bad, 88, len(slot))
        self.reject(self.package({"kernel": bytes(bad)}),
                    "kernel slot FIT offset/size is out of range")

    def test_single_slot_vendor_image_uses_field_88_for_the_fit(self):
        """The same header is also accepted when uploaded as one standalone
        slot image (480 B header + FIT + squashfs root), not only in a tar."""
        image = zte_slot(fit(dtb=fdt_sg350h()), rootfs=squashfs())
        result = self.core.validate(image, layout="sg350h")
        self.assertEqual(result.count, 2)
        self.assertEqual([s.name for s in result.writes[:result.count]],
                         [b"rootfs.ubi", b"kernel1"])

    def test_recognises_the_table_and_plans_both_targets(self):
        result = self.core.validate(self.package(), layout="sg350h")
        self.assertEqual(result.count, 2)
        self.assertEqual([s.name for s in result.writes[:result.count]],
                         [b"rootfs.ubi", b"kernel1"])
        self.assertTrue(result.root_generated)
        # The installed DTB publishes the same table twice (one per controller).
        self.core.validate(self.package(self.kernel(tables=2)), layout="sg350h")
        # A raw squashfs root is accepted as the ubi0 source.
        self.core.validate(self.package({"rootfs.ubi": squashfs(300000)}),
                           layout="sg350h")

    def test_all_zero_blocks_retire_before_the_table_is_reused(self):
        """The kernel retires erase/program-failure blocks the OOB mark does
        not cover: a dead PEB reads back all-zero, ubi scan moves it to
        bad_peb_list and writes the mark only when it runs. Trusting the OOB
        mark alone let the incremental path reuse a volume table built when
        the block was still alive; the kernel then found fewer usable PEBs
        than the table reserved (init_volumes: -ENOSPC) and the unit
        bootlooped with a bit-perfect kernel1. The scan must read every
        OOB-clean block's first page and retire all-zero ones before the
        table check, so the rebuild claims only PEBs the attach provides."""
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        rc, error = self.execute(self.package(), nand, "sg350h")   # builds the table
        self.assertEqual(rc, 0, error)
        nand.place(0x800000, b"\x00" * 0x20000)                    # dead block, OOB clean
        rc, error = self.execute(self.package(), nand, "sg350h")   # NOT forced
        self.assertEqual(rc, 0, error)
        # good=1687 -> rootfs_data claims 1687-2-3-40=1642, not 1643.
        vtbl = nand.read(0x200000 + 0x1000, 2 * 172)
        self.assertEqual(struct.unpack_from(">I", vtbl, 172)[0], 1642)
        self.assertEqual(nand.read(0x800000, 8), b"\x00" * 8,
                         "the dead block must be skipped, not rewritten")
        self.assertEqual(nand.read(0x240000 + 0x1000, 4), b"hsqs")

    def test_shrunk_rootfs_pads_its_real_last_leb_to_a_full_leb(self):
        """Regression for the (8).bin brick: an incremental flash onto a table
        whose rootfs reserved_pebs is larger than the package leaves the real
        last data LEB in the MIDDLE of the reserved range. The kernel's
        validate_vid_hdr requires every static LEB before used_ebs-1 to carry
        a full LEB of data ("bad data_size" -EINVAL), so the writer must pad
        that LEB to a full LEB with 0xFF. The shape bootweb wrote before this
        fix is exactly what ubiattach rejected on the real device at PEB 68."""
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        big = self.package({"rootfs.ubi": squashfs(400000)})   # 4 LEBs
        rc, error = self.execute(big, nand, "sg350h")
        self.assertEqual(rc, 0, error)
        vtbl = nand.read(0x200000 + 0x1000, 172)
        self.assertEqual(struct.unpack_from(">I", vtbl)[0], 4)
        small = self.package()                                # 3 LEBs, tail 46048
        root = squashfs()                                     # what small carries
        rc, error = self.execute(small, nand, "sg350h")       # NOT forced
        self.assertEqual(rc, 0, error)
        # The table (and used_ebs=4) is reused, so LEB 2 -- the package's real
        # last data LEB -- sits before used_ebs-1 and must be a full LEB.
        vid = nand.read(0x240000 + 2 * 0x20000 + 0x800, 64)
        self.assertEqual(vid[0:4], b"UBI!")
        self.assertEqual(struct.unpack_from(">I", vid, 12)[0], 2)
        self.assertEqual(struct.unpack_from(">I", vid, 20)[0], 126976,
                         "a static middle LEB must carry a full LEB of data")
        self.assertEqual(struct.unpack_from(">I", vid, 24)[0], 4)
        data = nand.read(0x240000 + 2 * 0x20000 + 0x1000, 126976)
        self.assertEqual(data[:46048], root[2 * 126976:],
                         "the real data must be on flash, not just the VID")
        self.assertEqual(data[46048:], b"\xff" * (126976 - 46048),
                         "the pad tail must be erased space")

    def test_a_dtb_without_read_only_flags_is_accepted(self):
        """Some ImmortalWrt builds publish the 7-partition table without the
        `read-only` property on boot/others/tags/GN25L95_datas. The property
        only affects how the flashed system mounts them -- what runs on the
        device afterwards is the owner's business, and this writer never
        touches those partitions anyway. Accept the package (regression for
        the real sysupgrade.bin rejected with "FDT omits protected read-only
        partition")."""
        image = zte_slot(fit(dtb=fdt_sg350h(readonly=False)), rootfs=squashfs())
        result = self.core.validate(image, layout="sg350h")
        self.assertEqual(result.count, 2)
        self.assertEqual([s.name for s in result.writes[:result.count]],
                         [b"rootfs.ubi", b"kernel1"])
        self.assertTrue(result.root_generated)
        # The tar form of the same build is accepted too.
        self.core.validate(self.package(self.kernel(readonly=False)),
                           layout="sg350h")

    def test_rejects_wrong_board_or_wrong_table(self):
        self.reject(self.package(self.kernel(board="skyworth,sk-d840n")), "wrong FDT board")
        for case in (dict(changes={"boot": (0x0, 0x400000)}),
                     dict(changes={"ubiconcat0": (0x200000, 0x1000000)}),
                     dict(changes={"kernel1": (0x2200000, 0x1000000)}),
                     dict(changes={"others": (0x4100000, 0x600000)}),
                     dict(changes={"parameter tags": (0x4800000, 0x200000)}),
                     dict(changes={"ubiconcat1": (0x4c00000, 0xb200000)}),
                     dict(changes={"GN25L95_datas": (0xff00000, 0x200000)}),
                     dict(labels={"ubiconcat0": "ubi0"}),
                     dict(extra=("factory", (0x1000000, 0x100000))),
                     dict(concat_size=0xd200000)):
            with self.subTest(case=case):
                self.reject(self.package(self.kernel(**case)), "FDT")
        self.reject(self.package(self.kernel(mtd_alias="mtd1")), "mtd alias")
        self.reject(self.package(self.kernel(bootargs="root=/dev/ubiblock0_0")),
                    "must not carry bootargs")

    def test_metadata_and_control_must_match_the_table(self):
        self.reject(self.package(metadata=meta()), "wrong metadata board/target")
        self.reject(self.package(metadata=meta(board=SG350H_BOARD,
                                               devices=("zte,f7005mv3",))),
                    "missing supported device identifiers")
        parts = sys_parts_sg350h()
        parts["CONTROL"] = b"BOARD=other\n"
        self.reject(system(parts, prefix=SG350H_PREFIX, metadata=meta_sg350h()),
                    "CONTROL board")

    def test_capacities_follow_the_measured_table(self):
        # kernel1 is one 32 MiB slot; the embedded DTB must stay under 1 MiB.
        self.reject(self.package({"kernel": zte_slot(
            fit(payload=b"x" * 0x2000001, dtb=fdt_sg350h()))}), "capacity")

    def test_uboot_packages_are_rejected_on_layout_two(self):
        self.reject(boot(self.core.base_for("sg350h")), "U-Boot updates are not supported")

    def test_execute_requires_the_verified_nand_evidence(self):
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0)
        rc, error = self.execute(self.package(), nand, "sg350h")
        self.assertNotEqual(rc, 0)
        self.assertIn("evidence gates are locked", error)
        self.assertEqual(nand.events, [])

    def test_execute_builds_ubi0_across_both_concat_halves(self):
        # End-to-end on the sparse NAND: layout lands in ubiconcat0, the rootfs
        # PEBs and the EC-only tail continue into ubiconcat1, and kernel1 is
        # written last with the ZTE slot header intact.
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        rc, error = self.execute(self.package(), nand, "sg350h")
        self.assertEqual(rc, 0, error)
        self.assertEqual(nand.read(0x200000, 4), b"UBI#")
        self.assertEqual(nand.read(0x4c00000, 4), b"UBI#")
        vtbl = nand.read(0x200000 + 0x1000, 2 * 172)
        self.assertIn(b"rootfs\x00", vtbl[:172])
        self.assertIn(b"rootfs_data\x00", vtbl[172:])
        # Two layout PEBs first (128 KiB each), so the rootfs starts at the
        # third PEB, 0x240000.
        self.assertEqual(nand.read(0x240000 + 0x1000, 4), b"hsqs")

    def test_second_install_wipes_only_the_used_pebs(self):
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        rc, error = self.execute(self.package(), nand, "sg350h")
        self.assertEqual(rc, 0, error)
        # A free PEB is left alone by the in-place path: it carries no volume
        # mapping, so there is nothing to wipe there.
        marker = b"OVERLAY!" + b"\xff" * (0x20000 - 8)
        nand.place(0x800000, marker)
        # A mapped overlay LEB (vol_id 1, lnum 0) must be freed, though: that
        # is the PEB ubirmvol would hand back to the free pool.
        seq = struct.unpack(">I", nand.read(0x200000 + 24, 4))[0]
        nand.place(0x2a0000, overlay_peb(seq, 1, 0, b"OVERLAY-LEB!"))
        before = len(nand.events)
        rc, error = self.execute(self.package(), nand, "sg350h")
        self.assertEqual(rc, 0, error)
        erases = sum(1 for e in nand.events[before:] if e[0] == "erase")
        # Three rootfs PEBs (300 KB squashfs), the one overlay LEB and the
        # blocks of kernel1; a full rebuild would erase all 1688.
        self.assertLess(erases, 60, f"{erases} erases means a full rebuild")
        self.assertEqual(nand.read(0x800000, 8), b"OVERLAY!")
        self.assertNotEqual(nand.read(0x2a0000, 12), b"OVERLAY-LEB!")
        self.assertEqual(nand.read(0x2a0000, 4), b"UBI#")
        # The new squashfs really landed in the old rootfs volume.
        self.assertEqual(nand.read(0x240000 + 0x1000, 4), b"hsqs")

    def test_larger_squashfs_falls_back_to_a_full_rebuild(self):
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        rc, error = self.execute(self.package(), nand, "sg350h")
        self.assertEqual(rc, 0, error)
        # 3 LEBs were reserved for rootfs; 600 KB needs 5, so the volume has
        # to grow and the only safe way is a new table.
        before = len(nand.events)
        rc, error = self.execute(self.package({"rootfs.ubi": squashfs(600000)}),
                                 nand, "sg350h")
        self.assertEqual(rc, 0, error)
        erases = sum(1 for e in nand.events[before:] if e[0] == "erase")
        self.assertGreater(erases, 1500, f"{erases} erases means a partial rewrite")

    def test_forced_rebuild_ignores_a_healthy_table(self):
        """强制擦除重建: same package, same healthy table, but the writer must
        not reuse it -- every good PEB is erased, including the free ones the
        in-place path deliberately leaves alone."""
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        rc, error = self.execute(self.package(), nand, "sg350h")
        self.assertEqual(rc, 0, error)
        nand.place(0x800000, b"FREE-PEB" + b"\xff" * (0x20000 - 8))
        before = len(nand.events)
        rc, error = self.execute(self.package(), nand, "sg350h", flags=1)
        self.assertEqual(rc, 0, error)
        erases = sum(1 for e in nand.events[before:] if e[0] == "erase")
        self.assertGreater(erases, 1500, f"{erases} erases means the table was reused")
        self.assertEqual(nand.read(0x240000 + 0x1000, 4), b"hsqs")
        self.assertNotEqual(nand.read(0x800000, 8), b"FREE-PEB",
                            "a free PEB carries a fresh EC header after a rebuild")

    def test_incompatible_volume_table_triggers_an_automatic_full_rebuild(self):
        """ZWRT's own sysupgrade creates rootfs with `ubimkvol` (DYNAMIC),
        while this writer emits STATIC VID headers. Reusing that table without
        强制擦除重建 used to leave a mixed UBI image the kernel refuses to
        attach (`check_av`: bad attaching information, error 3) -- the box
        then reboot-looped back into the 10 s recovery window. The incremental
        path must detect the mismatch and rebuild the whole device by itself.
        """
        import struct, zlib
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        rc, error = self.execute(self.package(), nand, "sg350h")
        self.assertEqual(rc, 0, error)
        # Turn both volume-table copies into the shape the running system
        # writes: a dynamic rootfs. Everything else stays byte-identical.
        for at in (0x200000, 0x220000):
            peb = bytearray(nand.read(at, 0x20000))
            rec = 0x1000
            self.assertEqual(peb[rec + 12], 2, "generated rootfs must be static")
            peb[rec + 12] = 1
            struct.pack_into(">I", peb, rec + 168,
                             zlib.crc32(bytes(peb[rec:rec + 168])) ^ 0xffffffff)
            nand.place(at, bytes(peb))
        before = len(nand.events)
        rc, error = self.execute(self.package(), nand, "sg350h")  # no force flag
        self.assertEqual(rc, 0, error)
        erases = sum(1 for e in nand.events[before:] if e[0] == "erase")
        self.assertGreater(erases, 1500, f"{erases} erases means the mixed table was reused")
        self.assertEqual(nand.read(0x200000 + 0x1000 + 12, 1), b"\x02",
                         "the rebuilt table and its VID headers are both static")
        self.assertEqual(nand.read(0x240000 + 0x1000, 4), b"hsqs")

    def test_no_ubi_single_slot_image_never_touches_ubi0(self):
        """A rootfs-less single-slot image (initramfs / 过渡固件) carries its
        root inside the kernel slot. Only kernel1 may be erased; ubi0 is not
        part of the boot path for this package class."""
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        rc, error = self.execute(self.package(), nand, "sg350h")
        self.assertEqual(rc, 0, error)
        ubi_before = nand.read(0x200000, 0x20000)
        image = zte_slot(fit(dtb=fdt_sg350h()))   # rootsz = 0: no UBI needed
        before = len(nand.events)
        rc, error = self.execute(image, nand, "sg350h")
        self.assertEqual(rc, 0, error)
        ubi_erases = [e for e in nand.events[before:]
                      if e[0] == "erase" and 0x200000 <= e[1] < 0x2200000]
        self.assertEqual(ubi_erases, [], "a no-UBI package must not write ubi0")
        self.assertEqual(nand.read(0x200000, 0x20000), ubi_before)
        self.assertEqual(nand.read(0x2200000, 4), bytes.fromhex("99999999"))

    def test_clear_overlay_frees_only_the_overlay_blocks(self):
        """清空配置: the mapped rootfs_data LEB is handed back, while rootfs,
        the volume table, a free PEB and kernel1 are not touched at all."""
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        rc, error = self.execute(self.package(), nand, "sg350h")
        self.assertEqual(rc, 0, error)
        seq = struct.unpack(">I", nand.read(0x200000 + 24, 4))[0]
        nand.place(0x2a0000, overlay_peb(seq, 1, 0, b"OVERLAY-LEB!"))
        nand.place(0x800000, b"FREE-PEB" + b"\xff" * (0x20000 - 8))
        layout = nand.read(0x200000, 0x20000)
        kernel = nand.read(0x2200000, 0x200000)
        before = len(nand.events)
        rc, dropped, error = self.clear_overlay(nand)
        self.assertEqual(rc, 0, error)
        self.assertEqual(dropped, 1)
        erases = sum(1 for e in nand.events[before:] if e[0] == "erase")
        self.assertLess(erases, 10, f"{erases} erases means something else was rebuilt")
        self.assertEqual(nand.read(0x2a0000, 4), b"UBI#")
        self.assertEqual(nand.read(0x2a0000 + 0x800, 4), b"\xff\xff\xff\xff",
                         "the VID header is gone, so the LEB is free")
        self.assertEqual(nand.read(0x200000, 0x20000), layout,
                         "the layout volume must be reused byte for byte")
        self.assertEqual(nand.read(0x800000, 8), b"FREE-PEB")
        self.assertEqual(nand.read(0x2200000, 0x200000), kernel)
        self.assertEqual(nand.read(0x240000 + 0x1000, 4), b"hsqs")

    def test_clear_overlay_needs_a_volume_table(self):
        """On a device without ubi0 there is nothing to clear: fail loudly
        instead of erasing a range that may hold something else."""
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        rc, dropped, error = self.clear_overlay(nand)
        self.assertNotEqual(rc, 0)
        self.assertEqual(dropped, 0)
        self.assertIn("no volume table", error)
        self.assertFalse([e for e in nand.events if e[0] == "erase"])

    def test_initramfs_image_writes_only_the_slot(self):
        # A ZTE slot with no squashfs member is the RAM system: kernel1 is
        # written and ubi0 is left exactly as it was.
        image = zte_slot(fit(dtb=fdt_sg350h()))
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        rc, error = self.execute(image, nand, "sg350h")
        self.assertEqual(rc, 0, error)
        self.assertEqual(nand.read(0x2200000, 4), b"\x99\x99\x99\x99")
        # ubi0 is never touched: both concat halves stay erased.
        self.assertEqual(nand.read(0x200000, 4), b"\xff\xff\xff\xff")
        erases = [e[1] for e in nand.events if e[0] == "erase"]
        self.assertTrue(erases)
        self.assertTrue(all(0x2200000 <= off < 0x2400000 for off in erases))

    def test_initramfs_image_on_the_vendor_table_writes_kernel0(self):
        # BootImageNum=0 makes zxboot start kernel0 first, so on the vendor
        # table the RAM image must go there instead of kernel1.
        image = zte_slot(fit(dtb=fdt_sg350h_stock()))
        nand = SparseNand(b"B" * 0x200000, layout="sg350h", capabilities=0x1ff,
                          sg350h_restore=True)
        rc, error = self.execute(image, nand, "sg350h-stock")
        self.assertEqual(rc, 0, error)
        self.assertEqual(nand.read(0x200000, 4), b"\x99\x99\x99\x99")
        # kernel1 keeps whatever it had; only the first slot was rewritten.
        self.assertEqual(nand.read(0x2200000, 4), b"\xff\xff\xff\xff")


class SG350HStockTests(EngineHarness, unittest.TestCase):
    """Layout 3: the vendor 14-partition table of stock firmware. The DTB is a
    dynamic-partitions container pointing at /part@256; bootweb selects that
    table by the `whole` reg size and ignores the 128 MiB sibling. Like layout
    2 this is validation-only, so nothing can reach an erase."""

    WRITER = "14-partition restore writer is not implemented"

    def package(self, replace=None, metadata=None, **kwargs):
        parts = sys_parts_sg350h_stock()
        parts.update(replace or {})
        # Same CONTROL board as layout 2, but the vendor package identifies the
        # platform as zte,133.
        return system(parts, prefix=SG350H_PREFIX,
                      metadata=meta_sg350h_stock() if metadata is None
                      else metadata, **kwargs)

    def kernel(self, **kwargs):
        return {"kernel": zte_slot(fit(dtb=fdt_sg350h_stock(**kwargs)))}

    def reject(self, data, message, **kwargs):
        with self.assertRaises(ValidationError) as raised:
            self.core.validate(data, layout="sg350h-stock", **kwargs)
        if message:
            self.assertIn(message, str(raised.exception))
        return raised.exception

    def test_recognises_the_table_then_refuses_to_write(self):
        # Reaching the refusal proves CONTROL, metadata, the FIT container and
        # the dynamic-partitions tree all passed their gates.
        self.reject(self.package(), self.WRITER)
        # Both controller views publish the same dynamic-partitions container.
        self.reject(self.package(self.kernel(tables=2)), self.WRITER)
        # The 128 MiB sibling is allowed to be absent (256 MiB SKUs may not
        # ship it) and a raw squashfs root still parses as a root member.
        self.reject(self.package(self.kernel(sibling_128=False)), self.WRITER)
        self.reject(self.package({"rootfs.ubi": squashfs(300000)}), self.WRITER)

    def test_rejects_wrong_board_or_wrong_table(self):
        self.reject(self.package(self.kernel(board="zte,f7005mv3")), "wrong FDT board")
        for case in (dict(changes={"boot": (0x0, 0x400000)}),
                     dict(changes={"kernel0": (0x200000, 0x1000000)}),
                     dict(changes={"kernel1": (0x2200000, 0x1000000)}),
                     dict(changes={"usercfg": (0x4c00000, 0x400000)}),
                     dict(changes={"osgi0": (0x6000000, 0x1000000)}),
                     dict(changes={"plugin_data": (0x9c00000, 0x6200000)}),
                     dict(changes={"GN25L95_datas": (0xff00000, 0x200000)}),
                     dict(labels={"plugin_data": "plugin"}),
                     dict(drop_dynamic=True)):
            with self.subTest(case=case):
                self.reject(self.package(self.kernel(**case)), "FDT")

    def test_the_two_sg350h_parsers_do_not_cross(self):
        # A vendor DTB has no fixed-partitions node; a ZWRT DTB has no "whole"
        # labelled child. Each layout only accepts its own tree.
        with self.assertRaises(ValidationError) as raised:
            self.core.validate(self.package(metadata=meta_sg350h()),
                               layout="sg350h")
        self.assertIn("FDT", str(raised.exception))
        self.reject(self.package(self.kernel(sibling_128=False)), self.WRITER)
        with self.assertRaises(ValidationError) as raised:
            self.core.validate(system(
                {"CONTROL": ("BOARD=" + SG350H_BOARD + "\n").encode(),
                 "kernel": zte_slot(fit(dtb=fdt_sg350h())), "rootfs.ubi": squashfs()},
                prefix=SG350H_PREFIX, metadata=meta_sg350h_stock()),
                layout="sg350h-stock")
        self.assertIn("FDT", str(raised.exception))

    def test_other_tables_reject_this_dtb(self):
        # d840n-ubi and f7005 tables are retired; only the SG350H layout and
        # its stock twin remain, so there is no other table to cross-check.
        raise unittest.SkipTest("d840n-ubi/f7005 tables are retired")

    def test_metadata_and_control_must_match_the_table(self):
        # The stock table requires zte,133 in supported_devices; the ZWRT
        # device id alone does not satisfy it.
        self.reject(self.package(metadata=meta_sg350h()), "missing supported device identifiers")
        self.reject(self.package(metadata=meta()), "wrong metadata board/target")
        parts = sys_parts_sg350h_stock()
        parts["CONTROL"] = b"BOARD=other\n"
        self.reject(system(parts, prefix=SG350H_PREFIX,
                           metadata=meta_sg350h_stock()), "CONTROL board")

    def test_capacities_follow_the_measured_table(self):
        # kernel0 is one 32 MiB slot; the embedded DTB must stay under 1 MiB.
        self.reject(self.package({"kernel": fit(payload=b"x" * 0x2000001,
                                                dtb=fdt_sg350h_stock())}), "capacity")

    def test_uboot_packages_are_rejected_on_layout_three(self):
        self.reject(boot(self.core.base_for("sg350h-stock")),
                    "U-Boot updates are not supported")

    def test_execute_refuses_the_tar_package_before_touching_nand(self):
        nand = SparseNand(b"B" * 0x200000, layout="sg350h-stock")
        rc, error = self.execute(self.package(), nand, "sg350h-stock")
        self.assertNotEqual(rc, 0)
        self.assertIn("14-partition restore writer is not implemented", error)
        self.assertEqual(nand.events, [])


class Factory217UbiTests(EngineHarness, unittest.TestCase):
    """Layout 0 (the only D840N table): rebuilt 6-partition table, rootfs.ubi
    container root, the whole boot partition (layer2+env) and bootweb read-only
    below the kernel."""

    def package(self, replace=None):
        parts = sys_parts_d840nubi()
        parts.update(replace or {})
        return system(parts)

    def reject(self, data, message, **kwargs):
        with self.assertRaises(ValidationError) as raised:
            self.core.validate(data, layout="d840n-ubi", **kwargs)
        if message:
            self.assertIn(message, str(raised.exception))
        return raised.exception

    def test_spans_follow_the_new_table(self):
        result = self.core.validate(self.package(), layout="d840n-ubi")
        self.assertEqual(result.layout, 0)
        self.assertEqual([result.writes[i].name.decode() for i in range(result.count)],
                         ["rootfs.ubi", "dtb", "kernel"])
        self.assertEqual([result.writes[i].offset for i in range(result.count)],
                         [0x1400000, 0x1300000, 0x300000])
        self.assertEqual([result.writes[i].capacity for i in range(result.count)],
                         [0xec00000, 0x100000, 0x1000000])

    def test_rejects_wrong_board_or_wrong_table(self):
        self.reject(self.package({"dtb": fdt_f7005()}), "wrong FDT board")
        self.reject(self.package({"dtb": fdt_d840nubi(board="zte,f7005mv3")}), "wrong FDT board")
        self.reject(self.package({"dtb": fdt_d840nubi(changes={"dtb": (0x1300000, 0x200000)})}),
                    "FDT layout mismatch")
        self.reject(self.package({"dtb": fdt_d840nubi(
            bootargs="console=ttyAMA0,115200n8 root=/dev/mtdblock5 rootfstype=jffs2 ro rootwait")}),
            "UBI root semantics")
        self.reject(self.package({"dtb": fdt_d840nubi(
            bootargs=UBI_BOOTARGS.replace("ubi.mtd=ubi ", ""))}), "UBI root semantics")
        self.reject(self.package({"dtb": fdt_d840nubi(bootargs=UBI_BOOTARGS + " mtdparts=spi-nand0")}),
                    "UBI root semantics")
        self.reject(self.package({"dtb": fdt_d840nubi(
            extra=("factory", (0x10000000, 0x100000)))}), "exactly 6 partitions")
        self.reject(self.package({"dtb": fdt_d840nubi(
            alias_changes={"mtd4": b"/flash/partitions/partition@200000\0"})}), "mtd aliases changed")
        self.reject(self.package({"dtb": fdt_d840nubi(alias_changes={"mtd4": None})}),
                    "mtd aliases changed")
        self.reject(self.package({"dtb": fdt_d840nubi(readonly=False)}), "read-only")

    def test_rejects_non_ubi_or_unaligned_root(self):
        self.reject(self.package({"rootfs.ubi": ubi(0x18000)}), "PEB-aligned")
        bad = bytearray(ubi())
        bad[0:4] = b"XXXX"
        self.reject(self.package({"rootfs.ubi": bytes(bad)}), "root is neither")
        parts = sys_parts_d840nubi()
        del parts["rootfs.ubi"]
        self.reject(system(parts), "missing archive member")

    def test_rejects_oversized_kernel_or_dtb(self):
        # Layout 0's dtb is a full 1 MiB partition (unlike layout 1's 64 KiB slot).
        self.reject(self.package({"dtb": fdt_d840nubi() + b"\0" * 0x110000}), "capacity")
        payload = b"".join(hashlib.sha256(i.to_bytes(4, "big")).digest()
                           for i in range(0x1000000 // 32))
        self.reject(self.package({"kernel": uimage(gzip.compress(payload, mtime=0))}), "capacity")

    def test_rejects_uboot_updates_on_layout_zero(self):
        self.reject(boot(self.core.base_for("d840n-ubi")), "U-Boot updates are not supported")
        # The F7005 package carries the zte_f7005mv3 sysupgrade prefix, so a
        # D840N validation treats it as a U-Boot package and rejects its members.
        self.reject(system(sys_parts_f7005(), prefix=F7005_PREFIX), "unexpected archive member")

    def test_execute_never_touches_protected_area(self):
        seed, parts = nand_seed(), sys_parts_d840nubi()
        nand = SparseNand(seed)
        rc, error = self.execute(self.package(parts), nand, "d840n-ubi")
        self.assertEqual(rc, 0, error)
        self.assertEqual(nand.read(0x300000, len(parts["kernel"])), parts["kernel"])
        self.assertEqual(nand.read(0x1300000, len(parts["dtb"])), parts["dtb"])
        self.assertEqual(nand.read(0x1400000, len(parts["rootfs.ubi"])), parts["rootfs.ubi"])
        # boot (layer2+env) and the standalone bootweb partition stay byte-exact.
        self.assertEqual(nand.read(0, 0x200000), seed)
        self.assertEqual(nand.read(0x200000, 0x100000), b"\xff" * 0x100000)
        self.assertFalse(any(off < 0x300000 for _, off in nand.events))

    def test_failed_run_still_audits_protected_area(self):
        nand = SparseNand(nand_seed())
        nand.mutate_protected = True
        nand.fail_erase.add(0x300000)
        rc, error = self.execute(self.package(), nand, "d840n-ubi")
        self.assertNotEqual(rc, 0)
        self.assertIn("protected region hash changed", error)

    def test_read_only_attach_refuses_kernel_and_root_spans(self):
        nand = SparseNand(nand_seed(), capabilities=0x07)
        rc, error = self.execute(self.package(), nand, "d840n-ubi")
        self.assertNotEqual(rc, 0)
        self.assertIn("native layout gate is locked", error)
        self.assertEqual(nand.events, [])


class TaskTests(EngineHarness, unittest.TestCase):
    def prepare(self, data):
        self.task, self.buffer = Task(), C.create_string_buffer(len(data))
        self.token = b"a" * 64
        api = self.core.lib
        self.assertEqual(api.bw_task_init(C.byref(self.task), self.buffer, len(self.buffer),
                                          self.core.bases["d840n-ubi"].encode(), 0, self.token), 0)
        self.assertEqual(api.bw_task_begin(C.byref(self.task), len(data), 1), 0)
        return api

    def test_full_upload_then_confirm_and_idempotence(self):
        data = system()
        api = self.prepare(data)
        self.assertNotEqual(api.bw_task_confirm(C.byref(self.task), 1, b"0" * 64, self.token), 0)
        split = len(data) // 2
        self.assertEqual(api.bw_task_feed(C.byref(self.task), data[:split], split), 0)
        self.assertEqual(api.bw_task_feed(C.byref(self.task), data[split:], len(data) - split), 0)
        self.assertEqual(api.bw_task_finish(C.byref(self.task)), 0)
        self.assertEqual(self.task.state, 3)
        digest = self.task.result.package_sha256
        self.assertNotEqual(api.bw_task_confirm(C.byref(self.task), 2, digest, self.token), 0)
        self.assertNotEqual(api.bw_task_confirm(C.byref(self.task), 1, digest, b"b" * 64), 0)
        self.assertEqual(api.bw_task_confirm(C.byref(self.task), 1, digest, self.token), 0)
        self.assertEqual(api.bw_task_confirm(C.byref(self.task), 1, digest, self.token), 0)
        nand, scratch = SparseNand(nand_seed()), C.create_string_buffer(0x20000)
        self.assertEqual(api.bw_task_run(C.byref(self.task), C.byref(nand.port), scratch, len(scratch)), 0)
        count = len(nand.events)
        self.assertEqual(self.task.state, 6)
        self.assertEqual(api.bw_task_confirm(C.byref(self.task), 1, digest, self.token), 0)
        self.assertNotEqual(api.bw_task_run(C.byref(self.task), C.byref(nand.port), scratch, len(scratch)), 0)
        self.assertEqual(len(nand.events), count)
        self.assertNotEqual(api.bw_task_cancel(C.byref(self.task), self.token), 0)

    def test_disconnect_partial_upload_has_no_ready_state(self):
        data = system()
        api = self.prepare(data)
        api.bw_task_feed(C.byref(self.task), data[:1024], 1024)
        self.assertNotEqual(api.bw_task_finish(C.byref(self.task)), 0)
        self.assertEqual(self.task.state, 7)
        self.assertIn(b"truncated", self.task.error)
        self.assertEqual(api.bw_task_cancel(C.byref(self.task), self.token), 0)
        self.assertEqual(self.task.state, 0)

    def test_confirm_freezes_exact_bytes(self):
        data = system()
        api = self.prepare(data)
        api.bw_task_feed(C.byref(self.task), data, len(data))
        api.bw_task_finish(C.byref(self.task))
        api.bw_task_confirm(C.byref(self.task), 1, self.task.result.package_sha256, self.token)
        # A mutation need not remain valid: the approval is bound to ALL bytes.
        self.buffer[100] = b"X"
        nand, scratch = SparseNand(nand_seed()), C.create_string_buffer(0x20000)
        self.assertNotEqual(api.bw_task_run(C.byref(self.task), C.byref(nand.port), scratch, len(scratch)), 0)
        self.assertEqual(nand.events, [])
        self.assertIn(b"frozen", self.task.error)


class HttpTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.core = Core()

    def header(self, method="GET", path="/api/state", extra=""):
        return (f"{method} {path} HTTP/1.1\r\nHost: 192.168.9.1\r\n{extra}\r\n").encode()

    def test_bounded_http_contract(self):
        self.assertEqual(self.core.parse_http(self.header()).path, b"/api/state")
        good = "Content-Length: 1536\r\nX-Bootweb-Token: " + "a" * 64 + "\r\n"
        self.assertEqual(self.core.parse_http(self.header("POST", "/api/upload", good)).length, 1536)
        cases = [self.header("DELETE"), self.header(path="/api/cmd"), self.header(path="/api/state?x=1"),
                 self.header(extra="Content-Length: 1\r\n"),
                 self.header("POST", "/api/upload"), self.header("POST", "/api/upload", good + "Content-Length: 1536\r\n"),
                 self.header("POST", "/api/upload", good + "Transfer-Encoding: chunked\r\n"),
                 self.header("POST", "/api/upload", good + "Expect: 100-continue\r\n"),
                 self.header(extra="Host: evil.invalid\r\n"), self.header(extra="Origin: x\r\nOrigin: y\r\n"),
                 self.header(extra=" folded: 1\r\n"), self.header(extra="X-Test: a\nb\r\n"),
                 self.header() + b"GET / HTTP/1.1\r\n\r\n", b"X" * 4097]
        for data in cases:
            with self.subTest(data=data[:100]):
                with self.assertRaises(ValidationError):
                    self.core.parse_http(data)

    def test_real_loopback_server_upload_fail_and_locked_confirm(self):
        spec = importlib.util.spec_from_file_location("bootweb_demo", ROOT / "tools/serve_demo.py")
        demo = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(demo)
        core = Core()
        with demo.Demo(port=0, layout="d840n-ubi", core=core) as server:
            thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
            thread.start()
            port = server.server_address[1]
            def request(method, path, body=None, headers=None):
                con = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                con.request(method, path, body=body, headers=headers or {})
                response = con.getresponse()
                result = response.read()
                con.close()
                return response.status, result
            try:
                code, page = request("GET", "/")
                self.assertEqual(code, 200)
                sys.path.insert(0, str(ROOT / "tools"))
                import page as page_build
                self.assertLessEqual(len(page), page_build.LIMIT)
                code, data = request("GET", "/api/state")
                state = json.loads(data)
                self.assertFalse(state["can_confirm"])
                headers = {"X-Bootweb-Token": state["token"], "Content-Type": "application/octet-stream"}
                code, data = request("POST", "/api/upload", system(), headers)
                state = json.loads(data)
                self.assertEqual((code, state["state"]), (200, "ready"))
                code, _ = request("POST", "/api/confirm", state["id"] + "\n" + state["result"]["sha256"] + "\n", headers)
                self.assertEqual(code, 409)
                code, _ = request("POST", "/api/upload", system(), headers)
                self.assertEqual(code, 409)
                self.assertEqual(request("POST", "/api/cancel", b"", headers)[0], 200)
                bad = bytearray(system())
                bad[100] ^= 1
                code, data = request("POST", "/api/upload", bytes(bad), headers)
                self.assertEqual((code, json.loads(data)["state"]), (409, "failed"))
                self.assertEqual(request("POST", "/api/cancel", b"", headers)[0], 200)
                self.assertEqual(request("GET", "/api/state", headers={"Host": "evil.invalid"})[0], 409)
            finally:
                server.shutdown()
                thread.join(2)

    def test_disconnect_after_confirmation_continues_once_and_status_stays_available(self):
        spec = importlib.util.spec_from_file_location("bootweb_demo_sim", ROOT / "tools/serve_demo.py")
        demo = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(demo)
        with demo.Demo(port=0, boot=nand_seed(), core=Core(testing=True),
                       layout="d840n-ubi") as server:
            thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
            thread.start()
            port = server.server_address[1]
            stopped, resume = threading.Event(), threading.Event()
            first = [True]
            original = server.nand.progress

            def progress(phase, done, total):
                original(phase, done, total)
                if phase == "erase" and done == 0 and first[0]:
                    first[0] = False
                    stopped.set()
                    resume.wait(3)

            server.nand.progress = progress

            def request(method, path, body=None):
                con = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                headers = {"X-Bootweb-Token": server.token} if method == "POST" else {}
                con.request(method, path, body, headers)
                response = con.getresponse()
                data = json.loads(response.read())
                con.close()
                return response.status, data

            def detached(path, body, declared=None):
                with socket.create_connection(("127.0.0.1", port), timeout=3) as connection:
                    head = (f"POST {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nX-Bootweb-Token: {server.token}\r\n"
                            f"Content-Length: {len(body) if declared is None else declared}\r\n\r\n").encode()
                    connection.sendall(head + body)
                    connection.shutdown(socket.SHUT_WR)
                    # Leave without reading; writing must not depend on this socket.

            try:
                data = system()
                detached("/api/upload", data[:1024], declared=len(data))
                deadline = time.monotonic() + 2
                while time.monotonic() < deadline:
                    if request("GET", "/api/state")[1]["state"] == "failed":
                        break
                    time.sleep(0.01)
                self.assertEqual(request("GET", "/api/state")[1]["state"], "failed")
                self.assertEqual(server.nand.events, [])
                self.assertEqual(request("POST", "/api/cancel", b"")[0], 200)
                code, state = request("POST", "/api/upload", data)
                self.assertEqual((code, state["state"]), (200, "ready"))
                confirm = (state["id"] + "\n" + state["result"]["sha256"] + "\n").encode()
                detached("/api/confirm", confirm)
                self.assertTrue(stopped.wait(2), "writer did not continue after browser disconnect")
                self.assertEqual(request("GET", "/api/state")[1]["state"], "writing")
                self.assertEqual(request("POST", "/api/confirm", confirm)[0], 202)
                self.assertEqual(request("POST", "/api/cancel", b"")[0], 409)
                self.assertEqual(request("POST", "/api/upload", data)[0], 409)
                resume.set()
                server.worker.join(3)
                self.assertFalse(server.worker.is_alive())
                self.assertEqual(request("GET", "/api/state")[1]["state"], "success")
                events = len(server.nand.events)
                self.assertEqual(request("POST", "/api/confirm", confirm)[0], 202)
                self.assertEqual(len(server.nand.events), events)
                self.assertEqual(server.nand.errors, [])
            finally:
                resume.set()
                if server.worker:
                    server.worker.join(3)
                server.shutdown()
                thread.join(2)


class EntryTests(unittest.TestCase):
    def test_reset_hold_requires_measured_gpio_and_continuous_three_seconds(self):
        core = Core()
        PRESS = C.CFUNCTYPE(C.c_int, C.c_void_p)
        NOW = C.CFUNCTYPE(C.c_uint64, C.c_void_p)
        POLL = C.CFUNCTYPE(None, C.c_void_p)
        LED = C.CFUNCTYPE(None, C.c_void_p, C.c_int)
        class Entry(C.Structure):
            _fields_ = [("context", C.c_void_p), ("verified", C.c_int),
                        ("pressed", PRESS), ("now", NOW), ("poll", POLL),
                        ("led", LED)]
        core.lib.bw_reset_entry.argtypes = [C.POINTER(Entry)]
        core.lib.bw_reset_entry.restype = C.c_int
        for verified, release, expected in ((False, 5000, -1), (True, 0, 0),
                                             (True, 2999, 0), (True, 3001, 1), (True, -1, -1)):
            clock, reads = [0], [0]
            def press(ctx):
                reads[0] += 1
                return -1 if release == -1 else int(clock[0] < release)
            def poll(ctx):
                clock[0] += 1
            callbacks = PRESS(press), NOW(lambda ctx: clock[0]), POLL(poll)
            led = LED(lambda ctx, on: None)
            io = Entry(None, int(verified), *callbacks, led)
            self.assertEqual(core.lib.bw_reset_entry(C.byref(io)), expected)
            if not verified:
                self.assertEqual(reads[0], 0)


class SourceTests(unittest.TestCase):
    def test_page_and_native_hard_stop(self):
        sys.path.insert(0, str(ROOT / "tools"))
        import page as page_build
        page = page_build.render()
        self.assertLessEqual(len(page), page_build.LIMIT)
        for bad in (b"cdn.", b"<script src=", b"@import", b"eval(", b"innerHTML", b"/api/cmd", b"/api/exec"):
            self.assertNotIn(bad, page)
        self.assertIn("return -1;", (ROOT / "adapter/vendor_unverified.c").read_text())
        library = (ROOT / "tools/build.py").read_text()
        self.assertIn('"bootweb-test"', library)

    def test_ubi_rebuild_lives_on_the_system_page(self):
        """重建 UBI is a whole-system operation, so it sits with the other two.

        It wipes both concat areas (rootfs + overlay), which is closer to 刷正式
        系统 than to restoring one partition, so the card belongs on the system
        page -- after 清空配置, the lighter no-firmware operation. On ZWRT -- the
        layout a finished install runs -- that page also sorts above 分区刷写 and
        is the one the page opens on; the vendor table keeps its old order.
        """
        html = (ROOT / "web/index.html").read_text(encoding="utf-8")
        parts_at, sys_at = html.index('id="restoreSel"'), html.index('id="viewSys"')
        ubi_at, whole_at = html.index('id="ubiCard"'), html.index('id="viewWhole"')
        self.assertLess(parts_at, sys_at)
        self.assertLess(sys_at, ubi_at)      # inside the system section ...
        self.assertLess(ubi_at, whole_at)    # ... which ends before the whole-flash one
        script = (ROOT / "web/app.js").read_text(encoding="utf-8")
        # ZWRT leads with the system page; the order flip is CSS order, so the
        # nav's DOM order (and its keyboard order) stays put.
        self.assertIn("$('vSys').style.order", script)
        self.assertIn("if(isSG()&&sysFirst())showView('sys')", script)
        self.assertIn("const sysFirst=()=>tableNow()==='zwrt'", script)

    def test_vendor_ram_attach_stays_write_locked(self):
        source = (ROOT / "adapter/vendor_ram.c").read_text()
        for needle in ("BW_VENDOR_RAM_ENABLE", "bw_no_erase", "bw_no_write_page",
                       "bw_no_verify_boot", "bw_no_reboot", "return -1;"):
            self.assertIn(needle, source)
        self.assertIn("capabilities = 0", source.replace("p->nand.", ""))
        library = (ROOT / "tools/build.py").read_text()
        self.assertIn("vendor_unverified.c", library)
        # The device build is the default: no flag selects it, --unadapted is
        # the explicit way to get the validation-only output instead.
        self.assertNotIn("--vendor-ram", library)
        self.assertIn("--unadapted", library)
        self.assertIn("adapter/vendor_ram.c", library)
        self.assertNotIn("--vendor-write", library)
        self.assertIn('"-DBW_VENDOR_WRITE_ENABLE=1"', library)

    def test_vendor_ram_read_hook_is_measured_and_restored(self):
        source = (ROOT / "adapter/vendor_ram.c").read_text()
        # Addresses come from the measured ABI, not a guessed profile.
        for needle in ("0x880B1938", "0x880AD520", "0x880AC580",
                       "0x8801CE94", "0x880192C0", "0x88000000ull"):
            self.assertIn(needle, source)
        # The RX hook is installed for exactly one recv() and restored even
        # when recv fails; a foreign hook is never clobbered.
        self.assertIn("saved = *hook;", source)
        self.assertIn("if (saved) return -1;", source)
        self.assertIn("*hook = saved;", source)
        self.assertIn("bw_copy_bytes(copy, address,", source)
        # Install order: probe() publishes the read path only after the stage2
        # hash matched, and the network stack is attached afterwards by
        # bw_vendor_net(), so a normal boot can inspect env without lwIP.
        self.assertLess(source.index("bw_sha256(bw_upload, BW_PROBE_SIZE, base)"),
                        source.index("p->nand.read = bw_nand_read;"))
        self.assertLess(source.index("int bw_vendor_probe("),
                        source.index("int bw_vendor_net("))
        self.assertLess(source.index("p->nand.read = bw_nand_read;"),
                        source.index("bw_lwip_bind(p, &bw_eth_ops)"))
        self.assertIn("p->nand.erase = bw_no_erase;", source)
        self.assertIn("p->nand.write_page = bw_no_write_page;", source)
        self.assertIn("p->nand.verify_boot = bw_no_verify_boot;", source)
        # Measured write callbacks exist only in the explicit write build and
        # are installed after the full read path has been verified at runtime.
        self.assertIn("p->nand.erase = bw_nand_erase;", source)
        self.assertIn("p->nand.write_page = bw_nand_write_page;", source)
        self.assertLess(source.index("bw_sha256(bw_upload, BW_PROBE_SIZE, base)"),
                        source.index("p->nand.erase = bw_nand_erase;"))
        self.assertIn("p->nand.capabilities = BW_REQUIRED | BW_CAP_ROOT_WRITE | BW_CAP_NATIVE_LAYOUT;", source)
        self.assertIn("p->nand.capabilities |= BW_CAP_ENV_REPAIR;", source)
        code = "\n".join(line for line in source.splitlines()
                         if not line.lstrip().startswith(("*", "/*", "//")))
        self.assertNotIn("run_command", code)  # the only mention is the warning comment
        # F7005 keeps 120 MiB (package + UBI); SG350H gets 144 MiB so a whole
        # dump with 128-byte spare fits exactly two requests; D840N keeps 24.
        # #if, not #ifdef -- the macros are defined to 0 when absent.
        self.assertIn("#if BW_PLATFORM_F7005", source)
        self.assertIn("#elif BW_PLATFORM_SG350H", source)
        self.assertIn("BW_UPLOAD_BYTES (120u * 1024u * 1024u)", source)
        self.assertIn("BW_UPLOAD_BYTES (144u * 1024u * 1024u)", source)
        self.assertIn("BW_UPLOAD_BYTES (24u * 1024u * 1024u)", source)
        self.assertIn("D4 per-boot random token", source)
        self.assertIn("p->upload_capacity = sizeof(bw_upload);", source)
        # The attach reads the layout's whole fingerprint window and compares
        # it with that layout's expected base (D840N stage2 / F7005 0x0..0x20000).
        self.assertIn("bw_nand_read(0, BW_PROBE_START, bw_upload, BW_PROBE_SIZE)", source)
        self.assertIn("bw_sha256(bw_upload, BW_PROBE_SIZE, base)", source)
        self.assertIn("#define BW_PROBE_START 0x0u", source)
        # The device build must compile the measured installed base, never the
        # pristine boot.bin hash, or bw_serve rejects the installed fingerprint.
        library = (ROOT / "tools/build.py").read_text()
        self.assertIn("INSTALLED_STAGE2", library)
        self.assertIn("-DBW_INSTALLED_BASE=", library)
        header = (ROOT / "include/bootweb.h").read_text()
        self.assertIn("#ifdef BW_INSTALLED_BASE", header)

    def test_vendor_ram_reset_and_write_entries_are_measured(self):
        source = (ROOT / "adapter/vendor_ram.c").read_text()
        for needle in ("#define BW_UB_MTD_ERASE   0x88018CC0ull",
                       "#define BW_UB_MTD_WRITE   0x88018DFCull",
                       "#define BW_UB_DO_RESET    0x88018444ull",
                       "bw_ub_delta != (uintptr_t)BW_UB_WRITE_DELTA",
                       "mtd->flags & BW_MTD_WRITEABLE",
                       "offset & (BW_PAGE_SIZE - 1u)",
                       "block & (BW_ERASE_SIZE - 1u)",
                       "bw_write_in_window(offset, BW_PAGE_SIZE)"):
            self.assertIn(needle, source)
        # The F7005 image has no recoverable do_reset symbol, so the write build
        # must reset through PSCI; the read-only attach keeps the hard stop.
        for needle in ("p->reboot = bw_f7005_reboot;", "bw_psci_system_reset",
                       "movk x0, #0x8400, lsl #16"):
            self.assertIn(needle, source)
        self.assertIn("p->reboot = bw_no_reboot;", source)

    def test_f7005_led_drives_lan_pins_through_gpio_mux(self):
        source = (ROOT / "adapter/entry.c").read_text()
        # LAN1..LAN4 = gpio4 offsets 2..5 = pinctrl pins 62..65, whose 1-bit
        # mux fields are 0x10e20010 bits[8..11]; GPIO = 1 (measured on board).
        for needle in ("#define BW_LED_BANK      0x10d10100u",
                       "#define BW_LED_MUX_REG   0x10e20010u",
                       "#define BW_LED_MUX_MASK  0x00000f00u",
                       "#define BW_LED_BITS      0x003cu"):
            self.assertIn(needle, source)
        # GPIO registers on this block are 16-bit; 32-bit writes do not stick.
        self.assertIn("volatile uint16_t *set", source)
        # The Reset mux is a different register (0x10e20000), so no special
        # "keep the LED mux through the gate" helper is needed.
        self.assertNotIn("bw_led_restore_mux", source)


if __name__ == "__main__":
    unittest.main(verbosity=2)


class SG350HUpgradeTests(unittest.TestCase):
    """bw_self_upgrade(): uImage validation, single-slot write + readback,
    strict good-block checks and target alignment/range gates inside the 4 MiB
    bootweb window. There is no staging copy anymore."""

    @classmethod
    def setUpClass(cls):
        cls.core = Core(testing=True)
        cls.lib = cls.core.lib
        cls.lib.bw_self_upgrade.argtypes = [
            C.c_char_p, C.c_size_t, C.c_uint32, C.c_uint32, C.POINTER(Port),
            C.c_char_p, C.c_size_t, C.c_char_p]
        cls.lib.bw_self_upgrade.restype = C.c_int

    def nand(self, **kw):
        return SparseNand(b"\xff" * 0x200000, capabilities=0x1ff,
                          progress=lambda phase, done, total: None,
                          layout="sg350h", **kw)

    def upgrade(self, nand, image, layout=LAYOUTS["sg350h"], target=0x4300000):
        error = C.create_string_buffer(192)
        scratch = C.create_string_buffer(0x20000)
        rc = self.lib.bw_self_upgrade(image, len(image), layout, target,
                                      C.byref(nand.port), scratch,
                                      len(scratch), error)
        return rc, error.value.decode()

    def slot(self, nand, base, blocks=1):
        return nand.read(base, blocks * 0x20000)

    def test_valid_image_writes_once_and_readback_verifies(self):
        nand = self.nand()
        payload = b"\x13" * 0x23000  # crosses one erase block boundary
        image = bootweb_uimage(payload=payload)
        rc, err = self.upgrade(nand, image)
        self.assertEqual(rc, 0, err)
        # Header included: the slot must be bootable with `bootm`, so the
        # 64-byte legacy header is the first thing written.
        blocks = (len(image) + 0x1FFFF) // 0x20000
        footprint = image.ljust(blocks * 0x20000, b"\xff")
        # Only the target is written; there is no staging copy anywhere else.
        self.assertEqual(self.slot(nand, 0x4300000, blocks), footprint)
        self.assertEqual(self.slot(nand, 0x4500000, 1), b"\xff" * 0x20000)
        erases = [off for kind, off in nand.events if kind == "erase"]
        self.assertEqual(erases, [0x4300000, 0x4320000])

    def test_custom_target_inside_window(self):
        nand = self.nand()
        payload = b"\x22" * 0x30000
        image = bootweb_uimage(payload=payload)
        rc, err = self.upgrade(nand, image, target=0x4500000)
        self.assertEqual(rc, 0, err)
        blocks = (len(image) + 0x1FFFF) // 0x20000
        footprint = image.ljust(blocks * 0x20000, b"\xff")
        self.assertEqual(self.slot(nand, 0x4500000, blocks), footprint)
        # The boot slot is untouched when a custom target is used.
        self.assertEqual(self.slot(nand, 0x4300000, 1), b"\xff" * 0x20000)
        erases = [off for kind, off in nand.events if kind == "erase"]
        self.assertEqual(erases, [0x4500000, 0x4520000])

    def test_target_auto_aligns_and_stays_inside_4m_window(self):
        """An address inside a block means that block's END, i.e. the NEXT
        block start (same rule as the page); only the window edges are hard
        limits."""
        image = bootweb_uimage(payload=b"\x31" * 0x1000)
        nand = self.nand()
        rc, err = self.upgrade(nand, image, target=0x4300001)
        self.assertEqual(rc, 0, err)
        self.assertEqual(self.slot(nand, 0x4320000, 1),
                         image.ljust(0x20000, b"\xff"))
        self.assertEqual(self.slot(nand, 0x4300000, 1), b"\xff" * 0x20000)
        for label, target in [("below window", 0x4200000),
                              ("above window", 0x4700000)]:
            other = self.nand()
            rc, err = self.upgrade(other, image, target=target)
            self.assertEqual(rc, -1, label)
            self.assertIn("window", err, label)
            self.assertEqual(other.events, [], label)
        # Last legal 128 KiB block: one block of image still fits.
        rc, err = self.upgrade(nand, bootweb_uimage(payload=b"\x31" * 0x1000),
                               target=0x46e0000)
        self.assertEqual(rc, 0, err)
        # Image crossing the 0x4700000 end is refused before any erase.
        nand2 = self.nand()
        rc, err = self.upgrade(nand2, bootweb_uimage(payload=b"\x31" * 0x21000),
                               target=0x46e0000)
        self.assertEqual(rc, -1)
        self.assertIn("exceeds", err)
        self.assertEqual(nand2.events, [])

    def test_header_and_data_integrity_checks(self):
        nand = self.nand()
        good = bootweb_uimage()
        for label, image in [
            ("magic", bootweb_uimage(magic=0xDEADBEEF)),
            ("hcrc", bootweb_uimage(hcrc=0)),
            ("size", bootweb_uimage(size=123)),
            ("load", bootweb_uimage(load=0x98000000)),
            ("dcrc", bootweb_uimage(dcrc=0)),
            ("type", bootweb_uimage(type_=0x02)),
            ("truncated", good[:40]),
        ]:
            rc, err = self.upgrade(nand, image)
            self.assertEqual(rc, -1, label)
            self.assertEqual(nand.events, [], label)
        self.assertEqual(nand.events, [])
        # A payload beyond the 1 MiB limit is refused before any erase.
        rc, _ = self.upgrade(nand, bootweb_uimage(payload=b"\x00" * (0x100001)))
        self.assertEqual(rc, -1)
        self.assertEqual(nand.events, [])

    def test_bad_block_in_window_is_skipped_compactly(self):
        """A bad block at the target does not refuse the upgrade: the image
        starts at the next good block and bootcmd's nand_read_skip_bad walks
        the same order, so the slot still boots."""
        nand = self.nand()
        nand.bad.add(0x4300000)  # target block 0
        payload = b"\x13" * 0x23000
        image = bootweb_uimage(payload=payload)
        rc, err = self.upgrade(nand, image)
        self.assertEqual(rc, 0, err)
        blocks = (len(image) + 0x1FFFF) // 0x20000
        self.assertEqual(self.slot(nand, 0x4320000, blocks),
                         image.ljust(blocks * 0x20000, b"\xff"))
        # The bad block itself is never erased or written.
        self.assertEqual(self.slot(nand, 0x4300000, 1), b"\xff" * 0x20000)
        erases = [off for kind, off in nand.events if kind == "erase"]
        self.assertEqual(erases, [0x4320000, 0x4340000])

    def test_not_enough_good_blocks_suggests_another_address(self):
        nand = self.nand()
        nand.bad.update(range(0x4300000, 0x46e0000, 0x20000))
        rc, err = self.upgrade(nand, bootweb_uimage(payload=b"\x22" * 0x30000))
        self.assertEqual(rc, -1)
        self.assertIn("good blocks", err)
        self.assertIn("address", err)
        self.assertEqual(nand.events, [])

    def test_erase_failure_reports_tftp_recovery(self):
        nand = self.nand()
        nand.fail_erase.add(0x4300000)
        rc, err = self.upgrade(nand, bootweb_uimage())
        self.assertEqual(rc, -1)
        self.assertIn("TTL + tftp", err)
        self.assertNotIn(("erase", 0x4300000), nand.events)
        self.assertNotIn(("erase", 0x4302000), nand.events)

    def test_readback_mismatch_reports_tftp_recovery(self):
        nand = self.nand()
        nand.corrupt_readback = 0x4300000
        rc, err = self.upgrade(nand, bootweb_uimage())
        self.assertEqual(rc, -1)
        self.assertIn("readback SHA256 mismatch", err)
        self.assertIn("TTL + tftp", err)
        nand.corrupt_readback = None

    def test_requires_sg350h_layout_and_write_path(self):
        nand = self.nand()
        rc, err = self.upgrade(nand, bootweb_uimage(), layout=LAYOUTS["f7005"])
        self.assertEqual(rc, -1)
        self.assertIn("SG350H layout", err)
        readonly = SparseNand(b"\xff" * 0x200000, capabilities=0x1ff & ~0x1,
                              layout="sg350h")  # no RAM/network cap
        rc, err = self.upgrade(readonly, bootweb_uimage())
        self.assertEqual(rc, -1)
        self.assertIn("gates are locked", err)
        self.assertEqual(nand.events, [])


class SG350HRestoreTests(EngineHarness, unittest.TestCase):
    """Raw single-partition restore: size-table mode dispatch (auto -> padbad /
    skipbad, OOB-sized rejected), manual mode size cross-check, raw-address
    partition constraints, and the padbad/skipbad write paths against the
    sparse NAND model."""

    def validate(self, data, partition, *, layout="sg350h-stock", mode=0,
                 offset=0, chunked=None, pad_tail=False, oob_bytes=0):
        return self.core.restore_validate(data, partition=partition, layout=layout, mode=mode,
                                          offset=offset, chunked=chunked,
                                          pad_tail=pad_tail, oob_bytes=oob_bytes)

    def reject(self, data, partition, message, *, layout="sg350h-stock", mode=0,
               offset=0, chunked=None, pad_tail=False, oob_bytes=0):
        with self.assertRaises(ValidationError) as raised:
            self.validate(data, partition, layout=layout, mode=mode, offset=offset,
                          chunked=chunked, pad_tail=pad_tail, oob_bytes=oob_bytes)
        self.assertIn(message, str(raised.exception))

    def execute_restore(self, data, result, nand, layout="sg350h-stock"):
        error = C.create_string_buffer(192)
        scratch = C.create_string_buffer(0x20000)
        rc = self.core.lib.bw_restore_execute(data, len(data), LAYOUTS[layout],
                                              C.byref(result), C.byref(nand.port),
                                              scratch, len(scratch), error)
        self.assertEqual(nand.errors, [])
        return rc, error.value.decode()

    def nand(self, layout="sg350h"):
        return SparseNand(b"D" * 0x200000, layout=layout, sg350h_restore=True)

    def test_partition_tables_and_raw_flags(self):
        zwrt = self.core.partitions("sg350h")
        stock = self.core.partitions("sg350h-stock")
        self.assertEqual(self.core.partitions("d840n-ubi"), [])
        self.assertEqual([p["name"] for p in zwrt],
                         ["boot", "env", "ubiconcat0", "kernel1", "others", "tags",
                          "ubiconcat1", "vid"])
        self.assertEqual([p["name"] for p in stock],
                         ["boot", "env", "kernel0", "kernel1", "others", "tags", "usercfg",
                          "middleware", "wlan", "phoneapp0", "phoneapp1", "osgi0", "osgi1",
                          "plugin", "vid"])
        usercfg = next(p for p in stock if p["name"] == "usercfg")
        self.assertEqual((usercfg["offset"], usercfg["size"]), (0x4c00000, 0x800000))
        self.assertFalse(usercfg["raw"])
        for name in ("boot", "tags", "others", "vid"):
            self.assertTrue(next(p for p in stock if p["name"] == name)["raw"])
        for name in ("kernel0", "kernel1"):
            self.assertFalse(next(p for p in stock if p["name"] == name)["raw"])
        env = next(p for p in stock if p["name"] == "env")
        self.assertEqual((env["offset"], env["size"]), (0x180000, 0x80000))
        self.assertFalse(env["raw"])

    def test_auto_detects_padbad_and_skipbad_by_size(self):
        image = bytes(range(256)) * (0x800000 // 256)
        result = self.validate(image, "usercfg")
        self.assertEqual(result.restore_mode, 1)  # BW_RESTORE_PADBAD
        self.assertEqual(result.writes[0].offset, 0x4c00000)
        self.assertEqual(result.writes[0].capacity, 0x800000)
        self.assertEqual(result.writes[0].length, len(image))
        self.assertEqual(result.package_sha256.decode(), hashlib.sha256(image).hexdigest())
        compact = image[:0x400000]
        result = self.validate(compact, "usercfg")
        self.assertEqual(result.restore_mode, 2)  # BW_RESTORE_SKIPBAD
        self.assertEqual(result.writes[0].length, len(compact))

    def test_rejects_oob_sized_misaligned_and_manual_mismatch(self):
        image = bytes(range(256)) * (0x800000 // 256)
        self.reject(image + b"\xff", "usercfg", "larger than the partition")
        # Not merely "too small": a backup ends on an erase-block boundary, and
        # the message has to say so (padding the tail would erase the rest of
        # that block). The kernel FIT from the field log (0x6ea800) is the same
        # shape: page-aligned, block-misaligned.
        self.reject(image[:0x200001], "usercfg", "not erase-block aligned")
        self.reject(image[:0x6ea800], "usercfg", "not erase-block aligned")
        # ... and the same file is accepted once the caller opts into 0xFF
        # padding: NAND pads the tail block for free, and a custom firmware
        # (0x6ea800 is page-aligned but 0x15800 short of a block) is the
        # normal case, not a truncated dump.
        padded = self.validate(image[:0x6ea800], "usercfg", pad_tail=True)
        self.assertEqual(padded.restore_mode, 2)          # skipbad
        self.assertEqual(padded.restore_pad, 0x15800)
        # One block short of the partition: same pad, but padbad (absolute).
        almost = self.validate(image[:0x800000 - 0x1000], "usercfg", pad_tail=True)
        self.assertEqual(almost.restore_mode, 1)          # padbad
        self.assertEqual(almost.restore_pad, 0x1000)
        self.reject(image[:0x800000 - 0x1000], "usercfg", "not erase-block aligned")
        self.reject(image + b"\xff" * 0x1000, "usercfg", "larger than the partition", pad_tail=True)
        self.reject(image[:0x400000], "usercfg", "exactly partition-sized", mode=1)
        # A skipbad request for a partition-sized image is pointless but sound:
        # it only survives when every block is good (checked at execute time).
        result = self.validate(image, "usercfg", mode=2)
        self.assertEqual(result.restore_mode, 2)

    def test_unaligned_firmware_pads_its_last_block(self):
        """A custom firmware does not have to end on a 128 KiB boundary: the
        tail block is erased, the file bytes are programmed and the remainder
        stays 0xFF -- exactly what the readback hash expects."""
        es = 0x20000
        body = b"\x71" * es + b"\x72" * 0x1234
        result = self.validate(body, "env", pad_tail=True)
        self.assertEqual(result.restore_mode, 2)                 # skipbad
        self.assertEqual(result.restore_pad, es - 0x1234)
        nand = self.nand()
        rc, err = self.execute_restore(body, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(nand.read(0x180000, es), b"\x71" * es)
        tail = nand.read(0x180000 + es, es)
        self.assertEqual(tail[:0x1234], b"\x72" * 0x1234)
        self.assertEqual(tail[0x1234:], b"\xff" * (es - 0x1234),
                         "the pad bytes must be erased, not programmed data")
        self.assertEqual(result.restore_pad, es - 0x1234)

    def test_unaligned_slice_is_padded_only_at_the_tail(self):
        """A whole-partition padbad dump that is short by a partial block: the
        slice carries its offset, and padding may fill only that one block."""
        es = 0x20000
        image = b"\x60" * (es + 0x800)
        result = self.validate(image, "env", mode=1, offset=0, chunked=True, pad_tail=True)
        self.assertEqual(result.restore_mode, 1)
        self.assertEqual(result.restore_pad, es - 0x800)
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(nand.read(0x180000 + es, 0x800), b"\x60" * 0x800)
        self.assertEqual(nand.read(0x180000 + es + 0x800, es - 0x800),
                         b"\xff" * (es - 0x800))
        # Padding never reaches past the partition end.
        self.reject(image, "env", "slice runs past the end of the partition", mode=1,
                    offset=0x60000, chunked=True, pad_tail=True)
        self.reject(image, "env", "erase-block sized", mode=1, offset=0, chunked=True)

    def test_fixed_offset_partitions_reject_skipbad(self):
        image = bytes(range(256)) * (0x400000 // 256)
        # vid (calibration at a fixed offset) and boot (BTL/U-Boot code) are
        # read at fixed offsets: compaction would move the content. The kernel
        # slots are read with nand_read_skip_bad, so skipbad is valid there.
        self.reject(image[:0x100000], "vid", "read at fixed offsets", mode=2)
        self.reject(b"\xff" * 0x20000, "boot", "read at fixed offsets")
        self.assertEqual(self.validate(image, "kernel0", mode=2).restore_mode, 2)

    def test_skipbad_restore_reassembles_a_kernel_slot_with_a_bad_block(self):
        es = 0x20000
        blocks = [bytes([0x11 + i]) * es for i in range(4)]
        image = b"".join(blocks)
        result = self.validate(image, "kernel1")
        self.assertEqual(result.restore_mode, 2)  # smaller than 32 MiB -> skipbad
        nand = self.nand()
        nand.bad.add(0x2200000 + es)
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(result.restore_skipped, 1)
        self.assertEqual(nand.read(0x2200000, es), blocks[0])
        self.assertEqual(nand.read(0x2200000 + es, es), b"\xff" * es)      # hole
        self.assertEqual(nand.read(0x2200000 + 2 * es, es), blocks[1])     # compacted
        self.assertEqual(nand.read(0x2200000 + 3 * es, es), blocks[2])
        self.assertEqual(nand.read(0x2200000 + 4 * es, es), blocks[3])

    def oob_image(self, blocks, oob=0x40, bad=()):
        """Build a `nanddump --oob` style image: page data then spare, per page."""
        out = bytearray()
        for bi, blk in enumerate(blocks):
            for page in range(0x20000 // 0x800):
                out += blk[page * 0x800:(page + 1) * 0x800]
                spare = bytearray(b"\xff" * oob)
                if bi in bad and page == 0:
                    spare[0] = 0x00          # factory bad-block marker
                out += spare
        return bytes(out)

    def test_task_reinit_keeps_the_chip_spare(self):
        """A cross-target package upload calls bw_task_init() again; the spare
        size is a device property and must survive that re-init, or the next
        OOB restore would silently fall back to probing 64/128."""
        task = Task()
        buffer = C.create_string_buffer(0x20000)
        args = (C.byref(task), C.cast(buffer, C.c_void_p), 0x20000,
                self.core.base_for("sg350h").encode(), LAYOUTS["sg350h"], b"a" * 64)
        self.assertEqual(self.core.lib.bw_task_init(*args), 0)
        task.chip_oob = 128
        self.assertEqual(self.core.lib.bw_task_init(*args), 0)
        self.assertEqual(task.chip_oob, 128)

    def test_oob_stride_must_match_the_chip(self):
        """The spare size belongs to the NAND part: a 128-byte dump restored on
        a 64-byte chip (or the reverse) would mismatch every page."""
        es = 0x20000
        image64 = self.oob_image([b"\x11" * es] * 4, oob=0x40)
        image128 = self.oob_image([b"\x22" * es] * 4, oob=0x80)
        self.assertEqual(self.validate(image64, "env", oob_bytes=64).restore_oob, 0x40)
        self.assertEqual(self.validate(image128, "env", oob_bytes=128).restore_oob, 0x80)
        self.reject(image128, "env", "not a whole-partition OOB dump", oob_bytes=64)
        self.reject(image64, "env", "not a whole-partition OOB dump", oob_bytes=128)
        # Without runtime geometry the probe still accepts either (host tools).
        self.assertEqual(self.validate(image64, "env").restore_oob, 0x40)

    def test_skipbad_stops_at_the_partition_end(self):
        """env is four blocks. A three-block compacted image assumes one bad
        block; with two bad blocks only two slots remain, so the third block
        has nowhere to go. The write must stop at the partition end (never
        enter the next partition) and report the dropped tail."""
        es = 0x20000
        blocks = [bytes([0x40 + i]) * es for i in range(3)]
        image = b"".join(blocks)
        result = self.validate(image, "env")
        self.assertEqual(result.restore_mode, 2)     # skipbad
        nand = self.nand()
        nand.bad.add(0x180000)
        nand.bad.add(0x180000 + es)
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(result.restore_bad, 2)
        self.assertEqual(result.restore_truncated, es)
        self.assertEqual(result.restore_truncated_ff, 0)   # block 2 is real data
        self.assertEqual(nand.read(0x180000 + 2 * es, es), blocks[0])
        self.assertEqual(nand.read(0x180000 + 3 * es, es), blocks[1])
        for kind, off in nand.events:
            self.assertTrue(0x180000 <= off < 0x200000,
                            "%s outside env at 0x%x" % (kind, off))

    def test_skipbad_tail_of_all_ff_is_reported_as_padding(self):
        es = 0x20000
        image = b"\x51" * es + b"\x52" * es + b"\xff" * es
        result = self.validate(image, "env")
        nand = self.nand()
        nand.bad.add(0x180000)
        nand.bad.add(0x180000 + es)
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(result.restore_truncated, es)
        self.assertEqual(result.restore_truncated_ff, 1)
        self.assertEqual(nand.read(0x180000 + 2 * es, es), b"\x51" * es)

    def test_oob_dump_restores_data_and_reads_the_bad_markers_only(self):
        es = 0x20000
        blocks = [bytes([0xa0 + i]) * es for i in range(4)]
        image = self.oob_image(blocks, bad={1})
        result = self.validate(image, "env")
        self.assertEqual(result.restore_mode, 3)   # BW_RESTORE_OOB
        self.assertEqual(result.restore_oob, 0x40)
        nand = self.nand()
        nand.bad.add(0x180000 + es)
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(result.restore_skipped, 1)
        self.assertEqual(nand.read(0x180000, es), blocks[0])
        self.assertEqual(nand.read(0x180000 + 2 * es, es), blocks[2])
        self.assertEqual(nand.read(0x180000 + 3 * es, es), blocks[3])

    def test_oob_128_byte_spare_is_accepted(self):
        es = 0x20000
        image = self.oob_image([b"\x5a" * es] * 4, oob=0x80)
        result = self.validate(image, "env")
        self.assertEqual(result.restore_oob, 0x80)
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(nand.read(0x180000, es), b"\x5a" * es)

    def test_oob_marker_skips_a_block_the_chip_calls_good(self):
        es = 0x20000
        blocks = [bytes([0xb0 + i]) * es for i in range(4)]
        image = self.oob_image(blocks, bad={2})
        result = self.validate(image, "env")
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(result.restore_skipped, 1)
        self.assertEqual(nand.read(0x180000 + 2 * es, es), b"\xff" * es)  # erased, not written

    def test_oob_marker_in_the_second_spare_byte_counts_too(self):
        """This board's controller gives the factory marker two spare bytes
        (measured on the installed part: 0..1 marker, 2..33 the 32 ECC bytes of
        step=512/strength=4, 34..63 free), so a mark in either one is a bad
        block and must not be written."""
        es = 0x20000
        blocks = [bytes([0xb0 + i]) * es for i in range(4)]
        img_block = (es // 0x800) * (0x800 + 0x40)
        image = bytearray(self.oob_image(blocks))
        image[2 * img_block + 0x800 + 1] = 0x00      # spare[1] of block 2, page 0
        image = bytes(image)
        result = self.validate(image, "env")
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(result.restore_skipped, 1)
        self.assertEqual(nand.read(0x180000 + 2 * es, es), b"\xff" * es)

    def test_oob_roster_marking_most_blocks_is_refused(self):
        """A roster read with the wrong stride or polarity marks nearly every
        block of the slice. Writing "almost nothing" and then hashing two empty
        readbacks would look like success, so it is refused instead."""
        es = 0x20000
        blocks = [bytes([0x80 + i]) * es for i in range(16)]     # phoneapp0 = 2 MiB
        image = self.oob_image(blocks, bad=(0, 1, 2))
        result = self.validate(image, "phoneapp0")
        self.assertEqual(result.restore_mode, 3)                 # oob
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand)
        self.assertNotEqual(rc, 0)
        self.assertIn("implausible", err)
        self.assertFalse(nand.events, "nothing may be erased before the decision")

    def test_oob_roster_marking_every_block_is_refused(self):
        es = 0x20000
        blocks = [bytes([0x90 + i]) * es for i in range(4)]      # env
        image = self.oob_image(blocks, bad=(0, 1, 2, 3))
        result = self.validate(image, "env")
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand)
        self.assertNotEqual(rc, 0)
        self.assertIn("no block in this slice is writable", err)
        self.assertFalse(nand.events)

    def test_oob_dump_from_padbad_carries_no_marker(self):
        """The field dump was taken with `nanddump --oob --bb=padbad`, which
        fills a bad block with 0xFF -- data AND spare -- so the image has no
        roster at all. The chip's own scan is then the only witness: it must
        still keep the executor off that block (this is exactly the kernel1
        dump, bad block 446 at +0x15c0000, 0xFF in the file)."""
        es = 0x20000
        blocks = [bytes([0xc0 + i]) * es for i in range(4)]
        blocks[1] = b"\xff" * es
        image = self.oob_image(blocks)
        result = self.validate(image, "env")
        nand = self.nand()
        nand.bad.add(0x180000 + es)
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(result.restore_skipped, 1)
        self.assertEqual(result.restore_bad, 1)
        self.assertEqual(nand.read(0x180000, es), blocks[0])
        self.assertEqual(nand.read(0x180000 + 2 * es, es), blocks[2])
        self.assertNotIn(("erase", 0x180000 + es), nand.events)
        self.assertNotIn(("write", 0x180000 + es), nand.events)

    def test_oob_lengths_must_cover_every_page(self):
        es = 0x20000
        image = self.oob_image([b"\xff" * es] * 4)
        self.reject(image[:-64], "env", "not a whole-partition OOB dump")
        self.reject(b"\xff" * (es * 4), "env", "OOB restore needs an image with", mode=3)
        self.reject(image, "env", "exactly partition-sized", mode=1)

    def test_unknown_partition_and_foreign_layouts(self):
        self.reject(b"\xff" * 0x20000, "nope", "unknown partition name")
        self.reject(b"\xff" * 0x20000, "usercfg", "requires an SG350H layout", layout="d840n-ubi")
        self.reject(b"\xff" * 0x20000, "ubiconcat0", "requires an SG350H layout", layout="f7005")

    def test_padbad_restore_writes_absolute_offsets(self):
        image = (bytes(range(256)) * 512) * (0x800000 // (256 * 512))
        result = self.validate(image, "usercfg")
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(nand.read(0x4c00000, len(image)), image)
        # The tail of the write stays inside the partition.
        self.assertEqual(nand.read(0x5400000, 0x1000), b"\xff" * 0x1000)

    def test_skipbad_restore_compacts_over_bad_blocks(self):
        image = (bytes(range(256)) * 512) * (0x400000 // (256 * 512))
        result = self.validate(image, "usercfg")
        nand = self.nand()
        nand.bad.add(0x4e00000)  # second block of usercfg went bad after backup
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        es = 0x20000
        self.assertEqual(nand.read(0x4c00000, es), image[0:es])
        self.assertEqual(nand.read(0x4e00000, es), b"\xff" * es)   # skipped, untouched
        self.assertEqual(nand.read(0x4e20000, es), image[es:2 * es])
        self.assertEqual(nand.read(0x4e40000, es), image[2 * es:3 * es])

    def test_padbad_bad_block_with_data_fails_before_any_erase(self):
        image = (bytes(range(256)) * 512) * (0x800000 // (256 * 512))
        result = self.validate(image, "usercfg")
        nand = self.nand()
        nand.bad.add(0x4e00000)
        rc, err = self.execute_restore(image, result, nand)
        self.assertNotEqual(rc, 0)
        self.assertIn("bad block holds image data", err)
        self.assertEqual(nand.events, [])

    def test_padbad_bad_block_holding_erased_data_is_skipped(self):
        pattern = bytes(range(256)) * 512
        image = pattern * (0x800000 // (256 * 512))
        image = bytearray(image)
        image[0x20000:0x40000] = b"\xff" * 0x20000  # second block only erased data
        image = bytes(image)
        result = self.validate(image, "usercfg")
        nand = self.nand()
        nand.bad.add(0x4c20000)  # that same second block is bad on the device
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(result.restore_skipped, 1)
        self.assertEqual(nand.read(0x4c00000, 0x20000), image[0:0x20000])
        self.assertEqual(nand.read(0x4c20000, 0x20000), b"\xff" * 0x20000)
        self.assertEqual(nand.read(0x4c40000, 0x20000), image[0x40000:0x60000])

    def test_raw_partition_padbad_skips_factory_bad_block(self):
        # kernel1 with a factory bad block: padbad keeps absolute offsets, so
        # the hole costs only its own block and the slot stays restorable.
        es = 0x20000
        image = bytearray(b"\xff" * 0x2000000)
        image[0:4] = b"\x27\x05\x19\x56"
        image[0:es] = b"\x11" * es
        image[3 * es:4 * es] = b"\x33" * es
        image = bytes(image)
        result = self.validate(image, "kernel1", mode=1)
        nand = self.nand()
        nand.bad.add(0x2200000 + es)
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(result.restore_skipped, 1)
        self.assertEqual(nand.read(0x2200000, es), b"\x11" * es)
        self.assertEqual(nand.read(0x2200000 + es, es), b"\xff" * es)   # untouched hole
        self.assertEqual(nand.read(0x2200000 + 3 * es, es), b"\x33" * es)  # not shifted

    def test_raw_partition_bad_block_with_data_fails_before_any_erase(self):
        image = b"\x27\x05\x19\x56" + bytes(0x2000000 - 4)  # kernel0 is 32 MiB
        result = self.validate(image, "kernel0", mode=1)
        nand = self.nand()
        nand.bad.add(0x200000 + 0x20000)
        rc, err = self.execute_restore(image, result, nand)
        self.assertNotEqual(rc, 0)
        self.assertIn("bad block holds image data", err)
        self.assertEqual(nand.events, [])

    def test_protected_spans_are_refused_before_touching_nand(self):
        # Only the vendor boot loader (0x0..0x180000) is closed now, so a full
        # "boot" restore still overlaps it and must be refused with zero flash
        # events. "others" no longer overlaps anything and is covered below.
        image = b"\x00" * 0x200000
        result = self.validate(image, "boot", layout="sg350h-stock", mode=1)
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand, "sg350h-stock")
        self.assertNotEqual(rc, 0)
        self.assertIn("protected/overflowing target rejected", err)
        self.assertEqual(nand.events, [])

    def test_chunked_padbad_writes_only_its_slice(self):
        """One slice of a whole-flash dump: erase and write that block run only."""
        es = 0x20000
        image = bytes([0x71]) * es + bytes([0x72]) * es
        result = self.validate(image, "env", mode=1, offset=es)
        self.assertEqual(result.restore_offset, es)
        self.assertEqual(result.writes[0].length, len(image))
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(nand.read(0x180000, 4), b"DDDD")        # before the slice
        self.assertEqual(nand.read(0x1a0000, 4), b"qqqq")
        self.assertEqual(nand.read(0x1c0000, 4), b"rrrr")
        self.assertEqual(nand.read(0x1e0000, 4), b"DDDD")        # after the slice
        erases = [off for kind, off in nand.events if kind == "erase"]
        writes = [off for kind, off in nand.events if kind == "write"]
        self.assertEqual(erases, [0x1a0000, 0x1c0000])
        self.assertEqual(len(writes), 2 * 64)
        self.assertTrue(all(0x1a0000 <= off < 0x1e0000 for off in writes))

    def test_chunked_oob_slice_keeps_the_page_stride(self):
        es = 0x20000
        blocks = [bytes([0x41]) * es, bytes([0x42]) * es]
        image = self.oob_image(blocks, bad={1})
        result = self.validate(image, "env", mode=3, offset=es, chunked=True)
        self.assertEqual((result.restore_mode, result.restore_oob, result.restore_offset),
                         (3, 0x40, es))
        nand = self.nand()
        nand.bad.add(0x1c0000)                                   # chunk block 1
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(result.restore_skipped, 1)
        self.assertEqual(nand.read(0x1a0000, 4), b"AAAA")        # chunk block 0 written
        self.assertEqual(nand.read(0x1c0000, 4), b"DDDD")        # marked bad in the dump
        self.assertEqual(nand.read(0x1e0000, 4), b"DDDD")        # outside the slice

    def test_chunk_offsets_are_block_aligned_and_bounded(self):
        es = 0x20000
        self.reject(b"\x11" * es, "env", "erase-block aligned", mode=1, offset=0x1000)
        self.reject(b"\x11" * es, "env", "inside the partition", mode=1, offset=0x80000)
        self.reject(b"\x11" * (es + 0x800), "env", "erase-block sized", mode=1, offset=0,
                    chunked=True)
        self.reject(b"\x11" * (4 * es), "env", "past the end of the partition",
                    mode=1, offset=es)
        self.reject(b"\x11" * (2 * es + 0x800), "env", "whole erase blocks",
                    mode=3, offset=0, chunked=True)

    def test_compact_restore_cannot_be_split(self):
        self.reject(b"\x11" * 0x20000, "kernel1", "cannot be split", mode=2, offset=0x20000)
        # The same image is a perfectly good whole-partition compact restore.
        self.assertEqual(self.validate(b"\x11" * 0x20000, "kernel1", mode=2).restore_mode, 2)

    def test_writable_spans_follow_the_protected_regions(self):
        zwrt = {p["name"]: p for p in self.core.partitions("sg350h")}
        self.assertFalse(zwrt["boot"]["writable"])
        self.assertEqual(zwrt["boot"]["protected"], [{"offset": 0, "size": 0x180000}])
        self.assertTrue(zwrt["env"]["writable"])
        self.assertTrue(zwrt["kernel1"]["writable"])
        self.assertTrue(zwrt["tags"]["writable"])
        # 2026-12-03: everything above 0x180000 is writable, including the
        # window this service is installed in (it runs from RAM).
        self.assertTrue(zwrt["others"]["writable"])
        self.assertEqual(zwrt["others"]["protected"], [])
        stock = {p["name"]: p for p in self.core.partitions("sg350h-stock")}
        self.assertTrue(stock["others"]["writable"])
        self.assertTrue(stock["vid"]["writable"])
        self.assertTrue(stock["osgi0"]["writable"])
        self.assertEqual(stock["boot"]["protected"], [{"offset": 0, "size": 0x180000}])

    def test_the_running_image_window_is_writable(self):
        """Operator decision 2026-12-03: only 0x0..0x180000 stays closed, so a
        slice at others+0x100000 (0x4300000, where this service lives on flash)
        goes through. It is safe because the code executes from RAM; what the
        operator loses is the page after the next boot, not the unit."""
        es = 0x20000
        image = b"\x33" * es
        result = self.validate(image, "others", mode=1, offset=0x100000)
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand)
        self.assertEqual(rc, 0, err)
        self.assertEqual(nand.read(0x4300000, 4), b"3333")

    def test_a_slice_inside_the_uboot_code_is_refused(self):
        """The one remaining hole: erasing the boot loader loses the only
        on-flash writer, so even a single aligned block is rejected."""
        es = 0x20000
        image = b"\x33" * es
        result = self.validate(image, "boot", mode=1, offset=0x20000)
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand)
        self.assertNotEqual(rc, 0)
        self.assertIn("protected", err)
        self.assertEqual(nand.events, [])

    def test_env_restore_roundtrip(self):
        image = (b"BOOTCMD\x00" + b"\x00" * 0x38) * (0x80000 // 0x40)
        result = self.validate(image, "env", layout="sg350h", mode=1)
        nand = self.nand()
        rc, err = self.execute_restore(image, result, nand, "sg350h")
        self.assertEqual(rc, 0, err)
        self.assertEqual(nand.read(0x180000, len(image)), image)

    def test_readback_corruption_fails_and_audits(self):
        image = (bytes(range(256)) * 512) * (0x800000 // (256 * 512))
        result = self.validate(image, "usercfg")
        nand = self.nand()
        nand.corrupt_readback = 0x4d00000
        rc, err = self.execute_restore(image, result, nand)
        self.assertNotEqual(rc, 0)
        self.assertIn("readback SHA256 mismatch", err)


@unittest.skipUnless(shutil.which("node"), "node is required for the page slicer harness")
class WholeFlashSliceTests(unittest.TestCase):
    """The page cuts a whole-flash dump itself (the device only has a 24 MiB
    buffer). A wrong offset here is a shifted image, so web/core.js -- the
    module the page loads -- is run under node against the real partition table
    and checked for alignment, coverage and protected holes."""

    def plan(self, upload_capacity=144 * 1024 * 1024, oob_bytes=64, layout="sg350h"):
        # Whole-flash restore is only exposed for the stock table (the page
        # hides the whole view on ZWRT), so whole-dump tests must use the stock
        # partition list -- not the 8-run ZWRT list.
        state = {"flash_bytes": 0x10000000, "page_bytes": 0x800, "erase_bytes": 0x20000,
                 "oob_bytes": oob_bytes,
                 "upload_capacity": upload_capacity,
                 "partitions": Core().partitions(layout)}
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "state.json"
            source.write_text(json.dumps(state), encoding="utf-8")
            done = subprocess.run([shutil.which("node"), str(ROOT / "tests" / "page_slice.js"),
                                   str(source)], capture_output=True, text=True, check=True)
        return state, json.loads(done.stdout)

    def test_bootcmd_read_length_follows_the_chosen_image(self):
        """A uImage past 512 KiB needs a longer `nand read` or bootm starts on
        a truncated payload. The packer rounds up to a 128 KiB block, so the
        page must do the same -- but with no file chosen it must keep the
        length already on the device instead of cutting a big image down."""
        _, out = self.plan()
        b = out["bootcmd"]
        self.assertEqual(b["len"], [0x80000, 0x80000, 0xa0000, 0xa0000, 0xa0000])
        tail = "; zxboot"
        self.assertEqual(b["prepend"],
                         "nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000" + tail)
        self.assertEqual(b["growLen"],
                         "nand read 0x93000000 0x4300000 0xa0000; bootm 0x93000000" + tail)
        self.assertEqual(b["moveAddr"],
                         "nand read 0x93000000 0x4500000 0x80000; bootm 0x93000000" + tail)
        self.assertEqual(b["repairBigLen"],
                         "nand read 0x93000000 0x4500000 0xa0000; bootm 0x93000000" + tail)

    def test_bootcmd_half_chain_is_not_counted_and_is_repaired(self):
        """A bare `nand read` loads bytes but never boots them. hasChain must
        call that missing (so the fix fires), and chainText must add bootm
        in place instead of only rewriting the address."""
        _, out = self.plan()
        b = out["bootcmd"]
        self.assertTrue(b["hasExact"])
        self.assertFalse(b["hasWrongAddr"])
        self.assertFalse(b["hasHalf"])
        self.assertFalse(b["hasStaleLen"])
        self.assertFalse(b["hasUnaligned"])
        self.assertTrue(b["keepsBigLen"])
        self.assertEqual(b["halfChain"],
                         "nand read 0x93000000 0x4300000 0x80000; bootm 0x93000000; zxboot")

    def test_bootweb_window_is_empty_only_when_erased_or_zero(self):
        """The "others" warning and the bootcmd offer hang off this answer: a
        wrong one either scares the operator off a good image or lets a blank
        one wipe bootweb in silence. Spare bytes must not count either way --
        an OOB spare holds bad-block markers, not content."""
        _, out = self.plan()
        self.assertEqual(out["blanks"], {"ff": True, "zero": True,
                                         "live": False, "tailMarker": True})

    def test_the_window_is_located_inside_the_file_before_it_is_read(self):
        """The offset differs with the shape of the file: +1 MiB in a
        partition-sized "others" dump, exactly 0x4300000 in a whole dump (its
        offsets are absolute), and page+spare per page when OOB is present.
        A file that stops before the window yields nothing -- that write
        cannot touch bootweb, so there is nothing to warn about."""
        _, out = self.plan()
        w = out["windows"]
        self.assertEqual(w["others"], {"start": 0x100000, "len": 0x400000})
        self.assertEqual(w["whole"], {"start": 0x4300000, "len": 0x400000})
        self.assertIsNone(w["short"])
        self.assertEqual(w["oobOthers"]["start"], 0x100000 // 0x800 * (0x800 + 64))
        self.assertEqual(w["oobOthers"]["len"], 0x400000 // 0x800 * (0x800 + 64))

    def test_pad_plan_covers_every_writable_block_once(self):
        state, out = self.plan(layout="sg350h-stock")
        self.assertEqual(out["kinds"]["pad"], {"oob": 0, "stride": 0x800})
        self.assertEqual(out["kinds"]["partition"], None)      # not a whole dump
        pad = out["pad"]
        self.assertEqual(pad["total"], 0x10000000 - 0x180000)
        parts = {p["name"]: p for p in state["partitions"]}
        spans = []
        for q in pad["requests"]:
            part = parts[q["name"]]
            start = part["offset"] + q["offset"]
            self.assertEqual(q["offset"] % 0x20000, 0)
            self.assertEqual(q["len"] % 0x20000, 0)
            self.assertLessEqual(q["len"], state["upload_capacity"])
            # A whole dump: the file offset IS the flash offset.
            self.assertEqual(q["imgStart"], start)
            self.assertEqual(q["imgLen"], q["len"])
            self.assertFalse(start < 0x180000, "U-Boot code must never be planned")
            spans.append((start, start + q["len"]))
        spans.sort()
        for (a, b), (c, d) in zip(spans, spans[1:]):
            self.assertLessEqual(b, c, "two slices overlap")
        self.assertEqual(spans[0][0], 0x180000)
        self.assertEqual(spans[-1][1], 0x10000000)
        names = {q["name"] for q in pad["requests"]}
        self.assertIn("kernel1", names)
        self.assertNotIn("env", names)          # already inside boot's writable tail

    def test_oob_plan_keeps_the_page_stride(self):
        state, out = self.plan(layout="sg350h-stock")
        self.assertEqual(out["kinds"]["oob64"], {"oob": 0x40, "stride": 0x840})
        self.assertEqual(out["oob"]["total"], out["pad"]["total"] // 0x800 * 0x840)
        parts = {p["name"]: p for p in state["partitions"]}
        for q in out["oob"]["requests"]:
            self.assertEqual(q["imgLen"], q["len"] // 0x800 * 0x840)
            self.assertEqual(q["imgStart"],
                             (parts[q["name"]]["offset"] + q["offset"]) // 0x800 * 0x840)

    def test_oob_stride_belongs_to_the_chip(self):
        """The spare size is a property of the NAND part, so a dump taken with
        the other carrier's stride is not a whole dump here."""
        _, out64 = self.plan(oob_bytes=64)
        self.assertEqual(out64["kinds"]["oob64"], {"oob": 0x40, "stride": 0x840})
        self.assertIsNone(out64["kinds"]["oob128"])
        self.assertEqual(out64["files"]["oob"]["mode"], "oob")
        self.assertFalse(out64["files"]["oobOther"]["ok"],
                         "a 128-byte-spare file must not be planned on a 64-byte chip")
        _, out128 = self.plan(oob_bytes=128)
        self.assertIsNone(out128["kinds"]["oob64"])
        self.assertEqual(out128["kinds"]["oob128"], {"oob": 0x80, "stride": 0x880})
        self.assertTrue(out128["files"]["oob"]["ok"])
        self.assertFalse(out128["files"]["oobOther"]["ok"],
                         "a 64-byte-spare file must not be planned on a 128-byte chip")

    def test_file_size_table_matches_the_firmware(self):
        _, out = self.plan()
        files = out["files"]
        self.assertEqual(files["padbad"]["mode"], "padbad")
        self.assertTrue(files["padbad"]["ok"])
        self.assertEqual(files["skipbad"]["mode"], "skipbad")
        self.assertTrue(files["skipbad"]["ok"])
        self.assertEqual(files["oob"]["mode"], "oob")
        self.assertTrue(files["oob"]["ok"])
        self.assertFalse(files["rawSkipbad"]["ok"],
                         "a fixed-offset partition cannot take a compacted restore")
        self.assertTrue(files["short"]["ok"],
                        "an unaligned file is offered, not refused: pad the tail")
        self.assertEqual(files["short"]["pad"], 1)
        # One byte short of the partition: padbad keeps absolute offsets, so the
        # single missing byte becomes 0xFF instead of shifting every block.
        self.assertEqual(files["short"]["mode"], "padbad")
        self.assertEqual(files["firmware"]["pad"], 0x15800,
                         "the field kernel FIT (0x6ea800) pads to a whole block")

    def test_single_partition_file_uses_file_relative_offsets(self):
        _, out = self.plan(upload_capacity=16 * 1024 * 1024)
        single = out["single"]
        self.assertEqual(single["total"], 0x2000000)          # kernel1, 32 MiB
        self.assertEqual([q["offset"] for q in single["requests"]], [0, 0x1000000])
        # The FILE starts at the partition's first byte, so a 32 MiB dump is two
        # slices beginning at 0 -- not at the partition's flash address.
        self.assertEqual([q["imgStart"] for q in single["requests"]], [0, 0x1000000])

    def test_unaligned_firmware_plan_marks_only_the_last_request(self):
        _, out = self.plan()
        fw = out["firmware"]
        self.assertEqual(sum(q["imgLen"] for q in fw["requests"]), 0x6ea800,
                         "the plan must not read past the file")
        self.assertEqual(fw["total"], 0x6ea800)             # file bytes requested
        self.assertEqual(fw["data"], 0x700000)              # flash span incl. pad
        self.assertEqual(fw["last"]["mode"], "padbad_pad")
        self.assertEqual(fw["last"]["pad"], 0x15800)
        self.assertEqual(fw["last"]["imgLen"], 0x6ea800)
        self.assertEqual(fw["last"]["len"], 0x700000, "the tail block is padded, not skipped")
        self.assertEqual(fw["count"], 1, "7.25 MiB fits one upload-buffer request")
        self.assertTrue(all(q["mode"] == "padbad" for q in fw["requests"][:-1]),
                        "only the tail request carries padding")

    def test_whole_dump_with_spare_never_exceeds_the_buffer(self):
        """A whole dump WITH 128-byte spare is 270.41 MiB on the wire. The
        device route is per-partition, so one request per writable run -- 8
        here -- is the floor; the buffer cannot merge runs across partitions.
        What the wire-sized maxBlocks guarantees is that NO request exceeds
        the buffer: sizing by flash bytes alone would send 144 MiB of flash
        as 153 MiB with 128-byte spare and fail on the device."""
        cap = 144 * 1024 * 1024
        _, out = self.plan(upload_capacity=cap, oob_bytes=128, layout="sg350h-stock")
        plan = out["oob"]                      # the 128-byte chip in this state
        self.assertGreater(sum(q["imgLen"] for q in plan["requests"]), 270 * 1024 * 1024)
        self.assertLessEqual(plan["maxImg"], cap)
        for q in plan["requests"]:
            self.assertLessEqual(q["imgLen"], cap)
        # Whole-flash is the STOCK table only (the page hides it on ZWRT).
        # The largest stock run is plugin (99 MiB flash = 105 MiB with spare),
        # which fits one request at 144 MiB.
        biggest = [q for q in plan["requests"] if q["name"] == "plugin"]
        self.assertEqual(len(biggest), 1)
        self.assertLessEqual(biggest[0]["imgLen"], cap)

    def test_absolute_range_plan_merges_the_writable_tail_into_two_slices(self):
        """The /api/upload/whole route names a flash address, so a whole dump
        is no longer split at partition boundaries. With 128-byte spare the
        wire data is 264 MiB; at the 144 MiB buffer it is exactly TWO requests,
        each within the buffer, covering one contiguous run from 0x200000
        (boot/env left alone) to the end of flash."""
        cap = 144 * 1024 * 1024
        state, out = self.plan(upload_capacity=cap, oob_bytes=128, layout="sg350h-stock")
        plan = out["rawOob"]
        self.assertEqual(plan["count"], 2)
        self.assertGreater(sum(q["imgLen"] for q in plan["requests"]), 260 * 1024 * 1024)
        self.assertLessEqual(plan["maxImg"], cap)
        q0, q1 = plan["requests"]
        for q in (q0, q1):
            self.assertLessEqual(q["imgLen"], cap)
            self.assertEqual(q["addr"] % state["erase_bytes"], 0)
            self.assertEqual(q["addr"] + q["len"] <= state["flash_bytes"], True)
            self.assertEqual(q["imgStart"], q["addr"] // state["page_bytes"] * (state["page_bytes"] + 128))
            self.assertEqual(q["mode"], "oob")
        self.assertEqual(q0["addr"], 0x200000)
        self.assertEqual(q1["addr"], q0["addr"] + q0["len"])
        self.assertEqual(q1["addr"] + q1["len"], state["flash_bytes"])

    def test_absolute_range_plan_without_spare_is_also_two_slices(self):
        cap = 144 * 1024 * 1024
        state, out = self.plan(upload_capacity=cap, oob_bytes=0, layout="sg350h-stock")
        plan = out["rawPad"]
        self.assertEqual(plan["count"], 2)
        self.assertLessEqual(plan["maxImg"], cap)
        self.assertEqual(plan["requests"][0]["addr"], 0x200000)
        self.assertEqual(plan["requests"][-1]["addr"] + plan["requests"][-1]["len"],
                         state["flash_bytes"])
        # At a smaller buffer the same arithmetic produces more slices; the
        # count always follows the device's advertised capacity, never 16 MiB.
        _, narrow = self.plan(upload_capacity=64 * 1024 * 1024, oob_bytes=0,
                              layout="sg350h-stock")
        self.assertEqual(narrow["rawPad"]["count"], 4)

    def test_chunk_size_follows_the_advertised_buffer(self):
        _, out = self.plan(upload_capacity=4 * 1024 * 1024)
        self.assertEqual(out["pad"]["maxLen"], 4 * 1024 * 1024)
        self.assertGreater(out["pad"]["count"], out["pad"]["total"] // (8 * 1024 * 1024))

    def test_largest_stock_partition_fits_one_request(self):
        """plugin_data is 99 MiB. At 144 MiB (the device buffer) the page must
        send it in ONE slice; the removed fixed 16 MiB cap would have split it
        into seven. At 24 MiB it must still split, so the arithmetic follows
        the advertised capacity in both directions."""
        _, wide = self.plan()
        self.assertEqual(wide["plugin"]["total"], 0x6300000)
        self.assertEqual(wide["plugin"]["count"], 1)
        self.assertEqual(wide["plugin"]["maxLen"], 0x6300000)
        _, narrow = self.plan(upload_capacity=24 * 1024 * 1024)
        self.assertGreater(narrow["plugin"]["count"], 1)
        self.assertLessEqual(narrow["plugin"]["maxLen"], 24 * 1024 * 1024)


class Sg350hImagePackTests(unittest.TestCase):
    """tools/mk_sg350h_img.py: the packed image must end on an erase-block
    boundary. `nand write`, the web self-upgrade and the bootcmd's
    `nand read ... 0x40000` all work in 128 KiB blocks, so a 192 KiB image
    would leave the second half of block 1 holding stale bytes."""

    def pack(self, size):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            (tmp / "b.bin").write_bytes(b"\x11" * size)
            elf = bytearray(0x40)
            elf[:4] = b"\x7fELF"
            elf[0x18:0x20] = (0x93000000).to_bytes(8, "little")
            (tmp / "b.elf").write_bytes(bytes(elf))
            out = tmp / "img.bin"
            done = subprocess.run(
                [sys.executable, str(ROOT / "tools/mk_sg350h_img.py"),
                 "--bin", str(tmp / "b.bin"), "--elf", str(tmp / "b.elf"),
                 "--out", str(out)], capture_output=True, text=True)
            self.assertEqual(done.returncode, 0, done.stderr)
            return out.read_bytes()

    def test_image_end_size_field_and_crc_cover_the_padding(self):
        for size in (0x1000, 0x2F1E8, 0x40000 - 64):
            image = self.pack(size)
            self.assertEqual(len(image) % 0x20000, 0,
                             "image of %d bytes is not 128 KiB aligned" % size)
            self.assertEqual(int.from_bytes(image[12:16], "big"), len(image) - 64,
                             "uImage size field must include the padding")
            self.assertEqual(int.from_bytes(image[24:28], "big"),
                             zlib.crc32(image[64:]), "data CRC must cover the padding")
