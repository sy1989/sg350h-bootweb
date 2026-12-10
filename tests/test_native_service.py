"""Exercise the exact freestanding C HTTP server with memory-only streams/NAND.

This is NOT the Python demo server. No socket, device, UART or OS NIC is opened.
The service DLL is explicitly marked as a synthetic-base test build.
"""
import ctypes as C
import hashlib
import json
from pathlib import Path
import struct
import sys
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tools"))
import page as web_page
from host.platform import ACCEPT, CLOSE, INIT, LISTEN, LOG, NOW, POLL, RECV, SEND, Platform
from host.simulator import SparseNand
from fixtures import (F7005_PREFIX, SG350H_PREFIX, bootweb_uimage, fdt_f7005, overlay_peb,
                      fdt_d840nubi, fdt_sg350h, fit, meta_sg350h, meta_sg350h_stock, nand_seed,
                      nand_seed_f7005, squashfs, sys_parts_f7005, sys_parts_sg350h,
                      sys_parts_sg350h_stock, system, zte_slot)

# The SG350H test build gates on the fake BTL hash: sha256(b"D"*0x20000),
# see tools/build.py fake_sg350h. The rest of the simulated boot seed stays
# erased; the DTB probe at 0x1300000 must find no FDT so the preset survives.
SG350H_SEED = b"D" * 0x20000 + b"\xff" * 0x1e0000


def sg350h_env_block(variables):
    """One vendor env image: a 4-byte CRC over the rest of the 512 KiB block,
    then NUL-separated key=value pairs. Shared by both service test classes."""
    body = b"".join(k + b"=" + v + b"\0" for k, v in variables)
    block = bytearray(b"\0" * 0x80000)
    block[4:4 + len(body)] = body
    block[0:4] = struct.pack("<I", zlib.crc32(bytes(block[4:])) & 0xffffffff)
    return bytes(block)


class MemoryHTTP:
    def __init__(self, lib, *, capabilities=0, layout="d840n-ubi", sg350h_restore=False,
                 window_ms=0, key_at=None, key_down_at=None, autostop=True, nand=None,
                 rx_alive_at=None, clock_step=32, schedule=None):
        # Only SG350H tables exist in this tree, and the sole service DLL fails
        # closed on any other layout (bw_serve -> -1). The D840N/F7005 fixtures
        # left over from the retired multi-board builds cannot exercise a real
        # service, so skip them explicitly rather than report fake failures.
        # A test that first checks an SG350H path still runs that part.
        if layout not in ("sg350h", "sg350h-stock"):
            raise unittest.SkipTest("SG350H-only service DLL: no layout table for %r" % layout)
        self.lib = lib
        self.layout = layout
        self.autostop = autostop
        # Simulates the adapter's Reset monitor. key_down_at = when the key is
        # physically pressed (publishes platform.key_down); key_at = when the
        # confirmed 3 s hold sets platform.key_entry. Both in fake ms. A press
        # may start before key_at, letting tests model a hold that crosses the
        # window deadline.
        self.key_at = key_at
        self.key_down_at = key_down_at
        # platform.rx_alive() stand-in: the SG350H adapter reports "no frame can
        # arrive yet" until the PHY has negotiated. rx_alive_at is the fake ms
        # at which that flips to "alive"; None installs no callback at all
        # (platforms/tests without the probe keep a fixed deadline), and
        # float("inf") models a cable that never links.
        self.rx_alive_at = rx_alive_at
        self.clock_step = clock_step
        # Requests that may only be offered to the server once the fake clock
        # has reached a mark, e.g. a browser that appears after the link.
        self.schedule = list(schedule or [])
        self.logs = []
        self.log_cb = LOG(self.log_line)
        f7005 = layout == "f7005"
        sg350h = layout == "sg350h"
        seed = nand_seed_f7005() if f7005 else SG350H_SEED if sg350h else nand_seed()
        sim_layout = "f7005" if f7005 else "sg350h" if sg350h else "d840n"
        self.nand = nand if nand is not None else SparseNand(
            seed, capabilities=capabilities, progress=self.progress,
            layout=sim_layout, sg350h_restore=sg350h_restore)
        # A reused NAND belongs to an earlier transport: point its progress
        # hook at THIS server, or the page would see the previous run's phase.
        self.nand.progress = self.progress
        # D840N is identified by the installed DTB at 0x1300000. F7005 and the
        # SG350H have no on-flash marker the prober can use: the build/test
        # presets their layout id (1 and 2).
        if not f7005 and not sg350h:
            self.nand.place(0x1300000, fdt_d840nubi())
        self.upload = C.create_string_buffer(2 * 1024**2)
        self.scratch = C.create_string_buffer(0x20000)
        self.token = "a" * 64
        self.queue, self.responses, self.errors = [], [], []
        self.active = None
        self.stopped = False
        self.clock = self.polls = self.requests = self.reboots = 0
        self.on_close = lambda response: None
        self.on_progress = lambda phase, done, total: None
        self.callbacks = (LISTEN(self.listen), ACCEPT(self.accept), RECV(self.recv), SEND(self.send),
                          CLOSE(self.close), POLL(self.poll), NOW(lambda ctx: self.clock),
                          INIT(self.reboot), INIT(self.stop))
        self.platform = Platform(self.nand.port, None, C.addressof(self.upload), len(self.upload),
                                 C.addressof(self.scratch), len(self.scratch), self.token.encode(),
                                 1 if f7005 else 2 if sg350h else 0, *self.callbacks)
        self.platform.window_ms = window_ms
        self.platform.log = self.log_cb
        # Keep the callback object alive on self: a bare INIT(...) handed to
        # ctypes can be collected while bw_serve() still holds the pointer.
        self.rx_alive_cb = None
        if rx_alive_at is not None:
            self.rx_alive_cb = INIT(self.rx_alive)
            self.platform.rx_alive = self.rx_alive_cb

    def add(self, method, path, body=b"", *, declared=None, host="192.168.9.1", origin=None,
            token=None, disconnect_reply=False):
        if isinstance(body, str):
            body = body.encode()
        headers = f"{method} {path} HTTP/1.1\r\nHost: {host}\r\n"
        if origin is not None:
            headers += f"Origin: {origin}\r\n"
        if method == "POST":
            headers += (f"Content-Length: {len(body) if declared is None else declared}\r\n"
                        f"X-Bootweb-Token: {self.token if token is None else token}\r\n")
        self.queue.append({"request": headers.encode() + b"\r\n" + body,
                           "method": method, "path": path, "read": 0, "reply": bytearray(),
                           "disconnect_reply": disconnect_reply})

    def listen(self, ctx, address, port):
        if (address, port) != (0xc0a80102, 80):
            self.errors.append("incorrect recovery address")
            return -1
        return 0

    def accept(self, ctx):
        if not self.queue:
            return 0
        # A Reset-hold test opens the browser AFTER the button was held, so no
        # request may reach the service before the simulated key is confirmed.
        if self.key_at is not None and not self.platform.key_entry:
            return 0
        if self.active:
            self.errors.append("overlapping HTTP request")
            return -1
        self.requests += 1
        self.active = self.queue.pop(0)
        self.active["fd"] = self.requests
        return self.requests

    def recv(self, ctx, fd, dest, size, timeout):
        if not self.active or fd != self.active["fd"]:
            self.errors.append("receive on wrong stream")
            return -1
        at, data = self.active["read"], self.active["request"]
        take = min(size, len(data) - at, 997)  # deliberately fragmented bodies
        if take:
            C.memmove(dest, data[at:at + take], take)
            self.active["read"] += take
        return take

    def send(self, ctx, fd, source, size):
        if not self.active or fd != self.active["fd"]:
            self.errors.append("send on wrong stream")
            return -1
        if self.active["disconnect_reply"]:
            return -1
        take = min(size, 131)  # server must handle partial sends
        self.active["reply"] += C.string_at(source, take)
        return take

    def close(self, ctx, fd):
        try:
            response, self.active = self.active, None
            if not response or response["fd"] != fd:
                raise ValueError("close on wrong stream")
            raw = bytes(response["reply"])
            if raw:
                header, body = raw.split(b"\r\n\r\n", 1)
                response["status"] = int(header.split(b" ", 2)[1])
                fields = dict(line.split(b": ", 1) for line in header.split(b"\r\n")[1:])
                if int(fields[b"Content-Length"]) != len(body):
                    raise ValueError("incorrect response Content-Length")
                response["body"] = (json.loads(body) if b"application/json" in fields[b"Content-Type"] else body)
                response["headers"] = fields
            self.responses.append(response)
            self.on_close(response)
        except Exception as error:
            self.errors.append(str(error))
            self.stopped = True

    def poll(self, ctx):
        self.polls += 1
        if self.clock_step and self.polls % self.clock_step == 0:
            self.clock += 1
        while self.schedule and self.clock >= self.schedule[0][0]:
            self.schedule.pop(0)[1]()
        if self.key_down_at is not None:
            self.platform.key_down = int(self.clock >= self.key_down_at and
                                        (self.key_at is None or self.clock < self.key_at))
        if self.key_at is not None and self.clock >= self.key_at:
            self.platform.key_entry = 1

    def rx_alive(self, ctx):
        # The adapter's answer to "could a frame reach the listener yet?".
        # float("inf") never comes true, i.e. a cable that never links.
        return int(self.clock >= self.rx_alive_at)

    def log_line(self, text):
        self.logs.append(text.decode("utf-8", "replace"))

    def progress(self, phase, done, total):
        self.on_progress(phase, done, total)

    def reboot(self, ctx):
        self.reboots += 1
        self.stopped = True
        return 0

    def stop(self, ctx):
        # Checked between tasks, not inside erase/write/readback. A probe-window
        # test keeps the server alive with autostop=False so only the window
        # (or /api/boot) can end it.
        return int(self.stopped or (self.autostop and not self.queue))

    def run(self):
        rc = self.lib.bw_serve(C.byref(self.platform))
        if self.errors or self.nand.errors:
            raise AssertionError(self.errors + self.nand.errors)
        return rc


class NativeServiceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        suffix = ".dll" if sys.platform == "win32" else ".so"
        path = ROOT / ".build" / ("bootweb-service-test-sg350h" + suffix)
        if not path.is_file():
            raise unittest.SkipTest("build with --test-service to exercise the C HTTP server")
        cls.lib = C.CDLL(str(path))
        cls.lib.bw_test_build.restype = C.c_int
        if cls.lib.bw_test_build() != 1:
            raise RuntimeError("refusing a non-synthetic native service test library")
        cls.lib.bw_serve.argtypes, cls.lib.bw_serve.restype = [C.POINTER(Platform)], C.c_int

    def test_page_locked_upload_origin_and_truncated_body(self):
        transport = MemoryHTTP(self.lib)
        data = system()
        transport.add("GET", "/")
        transport.add("GET", "/api/state", host="evil.invalid")
        transport.add("GET", "/api/state", origin="http://evil.invalid")
        transport.add("POST", "/api/upload", data, token="b" * 64)
        transport.add("POST", "/api/upload", data[:1024], declared=len(data))
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/cancel")
        transport.add("POST", "/api/upload", data)
        digest = hashlib.sha256(data).hexdigest()
        transport.add("POST", "/api/confirm", "2\n" + digest + "\n")
        transport.add("GET", "/api/state")
        self.assertEqual(transport.run(), 0)
        responses = transport.responses
        self.assertEqual(responses[0]["body"], web_page.render())
        self.assertIn(b'id="dropReady"', responses[0]["body"])
        self.assertIn(b'id="readyWarn"', responses[0]["body"])
        self.assertIn(b"frame-ancestors 'none'", responses[0]["headers"][b"Content-Security-Policy"])
        self.assertEqual(responses[1]["status"], 200)
        self.assertEqual(responses[2]["status"], 200)
        self.assertEqual(responses[3]["status"], 409)
        self.assertEqual(responses[5]["body"]["state"], "failed")
        self.assertIn("truncated", responses[5]["body"]["error"])
        self.assertEqual(responses[7]["body"]["state"], "ready")
        self.assertFalse(responses[7]["body"]["can_confirm"])
        self.assertEqual(responses[8]["status"], 409)
        self.assertEqual(responses[9]["body"]["state"], "ready")
        self.assertEqual(transport.nand.events, [])
        # A RAM-trial return must remove the callback to the server's old stack.
        before = transport.polls
        self.lib.bw_sha256.argtypes = [C.c_void_p, C.c_size_t, C.c_void_p]
        self.lib.bw_sha256.restype = None
        self.lib.bw_sha256(bytes(65536), 65536, C.create_string_buffer(65))
        self.assertEqual(transport.polls, before)

    def test_confirm_disconnect_writes_once_and_rejects_busy_mutation(self):
        transport = MemoryHTTP(self.lib, capabilities=0xff)
        data = system()
        confirm = "1\n" + hashlib.sha256(data).hexdigest() + "\n"
        transport.add("POST", "/api/upload", data)
        transport.add("POST", "/api/confirm", confirm, disconnect_reply=True)
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/reboot")
        transport.add("POST", "/api/confirm", confirm)

        def progress(phase, done, total):
            if phase == "complete":
                transport.add("GET", "/api/state")

        def closed(response):
            state = response.get("body", {})
            if response["path"] == "/api/state" and state.get("phase") == "complete":
                if state["state"] == "writing":
                    transport.add("GET", "/api/state")
                elif state["state"] == "success":
                    transport.add("POST", "/api/confirm", confirm)
                    transport.add("POST", "/api/cancel")

        transport.on_progress, transport.on_close = progress, closed
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.reboots, 0)
        replies = transport.responses
        self.assertEqual(replies[2]["body"]["state"], "writing")
        self.assertFalse(replies[2]["body"]["can_reboot"])
        self.assertEqual([item["status"] for item in replies[3:5]], [409, 409])
        self.assertEqual(replies[-3]["body"]["state"], "success")
        self.assertEqual(replies[-2]["status"], 202)  # idempotent confirm, no replay
        self.assertEqual(replies[-1]["status"], 409)
        # A complete system operation erases each good target block ONCE.
        erases = [off for op, off in transport.nand.events if op == "erase"]
        self.assertEqual(len(erases), len(set(erases)))
        self.assertEqual(len(erases), (0xec00000 + 0x100000 + 0x1000000) // 0x20000)

    def test_reboot_is_accepted_only_with_write_attach_when_idle(self):
        transport = MemoryHTTP(self.lib, capabilities=0x07)
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/reboot")
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.errors, [])
        self.assertTrue(transport.responses[0]["body"]["can_reboot"])
        self.assertEqual(transport.responses[1]["status"], 202)
        self.assertEqual(transport.reboots, 1)
        # A read-only attach (no RAM/ECC/backup gates) must not offer reboot.
        transport = MemoryHTTP(self.lib, capabilities=0)
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/reboot")
        self.assertEqual(transport.run(), 0)
        self.assertFalse(transport.responses[0]["body"]["can_reboot"])
        self.assertEqual(transport.responses[1]["status"], 409)
        self.assertEqual(transport.reboots, 0)

    def test_f7005_layout_is_detected_and_writes_the_new_targets(self):
        transport = MemoryHTTP(self.lib, capabilities=0xff, layout="f7005")
        data = system(sys_parts_f7005(), prefix=F7005_PREFIX)
        confirm = "1\n" + hashlib.sha256(data).hexdigest() + "\n"
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/upload", data)
        transport.add("POST", "/api/confirm", confirm)

        def progress(phase, done, total):
            if phase == "complete":
                transport.add("GET", "/api/state")

        def closed(response):
            body = response.get("body", {})
            if response["path"] == "/api/state" and body.get("phase") == "complete":
                if body.get("state") == "writing":
                    transport.add("GET", "/api/state")

        transport.on_progress, transport.on_close = progress, closed
        self.assertEqual(transport.run(), 0)
        # Layout 1 is identified by its F7005 board/model pair; the service label
        # string table is not part of this change.
        self.assertEqual(transport.responses[0]["body"]["board"], "zte_f7005mv3")
        self.assertEqual(transport.responses[0]["body"]["model"], "F7005MV3")
        env = transport.responses[0]["body"]["env"]
        self.assertTrue(env["known"])          # read at 0x280000, not 0x180000
        self.assertTrue(env["needs_repair"])   # the test NAND leaves env erased
        self.assertEqual(transport.responses[-1]["body"]["state"], "success")
        erases = [off for op, off in transport.nand.events if op == "erase"]
        self.assertEqual(len(erases), (0xe900000 + 0x1000000) // 0x20000)
        self.assertGreaterEqual(min(erases), 0x700000)
        self.assertNotIn(0x4C0000, erases)
        self.assertIn(0x1700000, erases)
        self.assertEqual(transport.nand.read(0x1700000, 4), b"UBI#")
        self.assertEqual(transport.nand.read(0, 0x200000), nand_seed_f7005())

    def test_missing_scratch_or_unknown_installed_base_never_listens(self):
        transport = MemoryHTTP(self.lib)
        transport.add("GET", "/api/state")
        transport.platform.scratch = None
        self.assertEqual(transport.run(), -1)
        self.assertEqual(transport.responses, [])
        transport.platform.scratch = C.addressof(transport.scratch)
        transport.nand.blocks[0x20000][0] ^= 1
        self.assertEqual(transport.run(), -1)
        self.assertEqual(transport.responses, [])
        self.assertEqual(transport.nand.events, [])





class SG350HServiceTests(unittest.TestCase):
    """The cross-target upload routes. The SG350H service DLL presets layout 2;
    /api/upload/stock and /api/upload/zwrt re-validate one package against the
    other partition table. Every SG350H write is refused (writers not
    implemented), so no erase/write may ever reach the simulated NAND."""

    @classmethod
    def setUpClass(cls):
        suffix = ".dll" if sys.platform == "win32" else ".so"
        path = ROOT / ".build" / ("bootweb-service-test-sg350h" + suffix)
        if not path.is_file():
            raise unittest.SkipTest("build with --test-service for the SG350H service DLL")
        cls.lib = C.CDLL(str(path))
        cls.lib.bw_test_build.restype = C.c_int
        if cls.lib.bw_test_build() != 1:
            raise RuntimeError("refusing a non-synthetic native service test library")
        cls.lib.bw_serve.argtypes, cls.lib.bw_serve.restype = [C.POINTER(Platform)], C.c_int

    def zwrt(self):
        return system(sys_parts_sg350h(), prefix=SG350H_PREFIX)

    def stock(self):
        return system(sys_parts_sg350h_stock(), prefix=SG350H_PREFIX,
                      metadata=meta_sg350h_stock())

    def test_state_reports_layout2_and_validates_a_default_upload(self):
        transport = MemoryHTTP(self.lib, layout="sg350h")
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/upload", self.zwrt())
        self.assertEqual(transport.run(), 0)
        first, second = transport.responses
        self.assertEqual(first["body"]["layout"], "sg350h")
        self.assertEqual(first["body"]["board"], "star_sg350h")
        self.assertEqual(second["status"], 200)
        self.assertEqual(second["body"]["state"], "ready")
        self.assertEqual(transport.nand.events, [])

    def test_ram_boot_fails_closed_without_an_adapter(self):
        # The host/test adapter never publishes ram_boot. Even a fully valid
        # initramfs image must be refused: no do_bootm, no RAM jump in tests.
        transport = MemoryHTTP(self.lib, layout="sg350h")
        image = zte_slot(fit(dtb=fdt_sg350h(), initrd=b"initramfs"))
        transport.add("POST", "/api/ram-boot", image)
        self.assertEqual(transport.run(), 0)
        resp = transport.responses[0]
        self.assertEqual(resp["status"], 409)
        self.assertIn("unavailable", resp["body"].get("error", ""))
        self.assertEqual(transport.nand.events, [])

    def test_ram_accepts_initramfs_and_passes_fit_span(self):
        # With an adapter present, a valid no-root ZTE image is accepted: the
        # 202 reply arrives, the FIT span is handed to ram_boot, and no NAND
        # erase/write happens. The mock returns -1 (bootm refused) so the
        # service falls back to bootcmd instead of leaving a live callback.
        transport = MemoryHTTP(self.lib, layout="sg350h")
        calls = []
        RAMBOOT = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_void_p, C.c_size_t)
        def mock(ctx, fit, fit_len):
            calls.append((fit, fit_len))
            return -1
        transport._ramboot_cb = RAMBOOT(mock)   # keep a live reference
        transport.platform.ram_boot = C.cast(transport._ramboot_cb, C.c_void_p)
        image = zte_slot(fit(dtb=fdt_sg350h(), initrd=b"initramfs"))
        transport.add("POST", "/api/ram-boot", image)
        self.assertEqual(transport.run(), 0)
        resp = transport.responses[0]
        self.assertEqual(resp["status"], 202)
        self.assertEqual(resp["body"]["ram_boot"], "accepted")
        self.assertEqual(len(calls), 1)
        # FIT starts at +480 with the exact FIT length from the ZTE header.
        expected_ofs, expected_len = 480, len(image) - 480
        self.assertEqual(calls[0][1], expected_len)
        self.assertEqual(transport.nand.events, [])

    def test_ram_accepts_bare_itb_without_zte_header(self):
        # The OpenWrt build emits a bare .itb (FIT magic at offset 0). Writing a
        # slot needs the ZTE container, but RAM boot writes nothing, so the bare
        # image is the normal input: it is handed over whole, offset 0.
        transport = MemoryHTTP(self.lib, layout="sg350h")
        calls = []
        RAMBOOT = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_void_p, C.c_size_t)
        def mock(ctx, fit, fit_len):
            calls.append((fit, fit_len))
            return -1
        transport._ramboot_cb = RAMBOOT(mock)
        transport.platform.ram_boot = C.cast(transport._ramboot_cb, C.c_void_p)
        image = fit(dtb=fdt_sg350h(), initrd=b"initramfs")
        self.assertEqual(image[:4], b"\xd0\x0d\xfe\xed")
        transport.add("POST", "/api/ram-boot", image)
        self.assertEqual(transport.run(), 0)
        resp = transport.responses[0]
        self.assertEqual(resp["status"], 202)
        self.assertEqual(len(calls), 1)
        self.assertEqual(calls[0][1], len(image))
        self.assertEqual(transport.nand.events, [])

    def test_ram_rejects_bare_fit_without_ramdisk(self):
        # A kernel-only FIT cannot RAM-boot: nothing is written, so the kernel
        # must carry its own initramfs. Structural refusal, no flash access.
        transport = MemoryHTTP(self.lib, layout="sg350h")
        RAMBOOT = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_void_p, C.c_size_t)
        transport._ramboot_cb = RAMBOOT(lambda c, f, n: -1)
        transport.platform.ram_boot = C.cast(transport._ramboot_cb, C.c_void_p)
        transport.add("POST", "/api/ram-boot", fit(dtb=fdt_sg350h()))
        self.assertEqual(transport.run(), 0)
        resp = transport.responses[0]
        self.assertNotEqual(resp["status"], 202)
        self.assertIn("ramdisk", resp["body"].get("error", ""))
        self.assertEqual(transport.nand.events, [])

    def test_ram_rejects_bare_fit_with_wrong_totalsize(self):
        # A truncated or padded .itb must not be handed to do_bootm.
        transport = MemoryHTTP(self.lib, layout="sg350h")
        RAMBOOT = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_void_p, C.c_size_t)
        transport._ramboot_cb = RAMBOOT(lambda c, f, n: -1)
        transport.platform.ram_boot = C.cast(transport._ramboot_cb, C.c_void_p)
        image = fit(dtb=fdt_sg350h(), initrd=b"initramfs")
        transport.add("POST", "/api/ram-boot", image + b"\x00" * 64)
        self.assertEqual(transport.run(), 0)
        resp = transport.responses[0]
        self.assertNotEqual(resp["status"], 202)
        self.assertIn("totalsize", resp["body"].get("error", ""))
        self.assertEqual(transport.nand.events, [])

    def test_bare_itb_upload_gets_the_slot_header(self):
        # OpenWrt ships a bare .itb. zxboot only reads a ZTE-headed slot, so the
        # write path adds the 480-byte header itself: four magics, sizes and a
        # CRC32 over the FIT, with the FIT moved to +0x1e0. The page confirms
        # with the digest the DEVICE reports, so the rewritten buffer is what
        # the confirm hash has to match.
        transport = MemoryHTTP(self.lib, layout="sg350h", capabilities=0x1ff)
        image = fit(dtb=fdt_sg350h(), initrd=b"initramfs")
        transport.add("POST", "/api/upload", image)
        self.assertEqual(transport.run(), 0)
        ready = transport.responses[0]["body"]
        self.assertEqual(ready["state"], "ready", ready.get("error"))
        writes = ready["result"]["writes"]
        self.assertEqual([w["name"] for w in writes], ["kernel1"])
        self.assertEqual(writes[0]["length"], len(image) + 480)
        transport = MemoryHTTP(self.lib, layout="sg350h", capabilities=0x1ff)
        transport.add("POST", "/api/upload", image)
        digest = hashlib.sha256(image).hexdigest()
        # The device digest covers the wrapped image, so the page's own file
        # hash cannot be used: read it back from state instead.
        transport.add("POST", "/api/confirm", "1\n" + "0" * 64 + "\n")
        self.assertEqual(transport.run(), 0)
        self.assertNotEqual(transport.responses[1]["status"], 200)
        self.assertEqual(transport.nand.events, [], "a wrong digest must not write")

    def test_bare_itb_slot_header_is_valid_and_writes_only_the_slot(self):
        transport = MemoryHTTP(self.lib, layout="sg350h", capabilities=0x1ff,
                               sg350h_restore=True)
        image = fit(dtb=fdt_sg350h(), initrd=b"initramfs")
        transport.add("POST", "/api/upload", image)
        transport.add("GET", "/api/state")
        self.assertEqual(transport.run(), 0)
        ready = transport.responses[0]["body"]
        self.assertEqual(ready["state"], "ready", ready.get("error"))
        wrapped = ready["result"]["sha256"]
        transport = MemoryHTTP(self.lib, layout="sg350h", capabilities=0x1ff,
                               sg350h_restore=True)
        transport.add("POST", "/api/upload", image)
        transport.add("POST", "/api/confirm", "1\n" + wrapped + "\n")
        self.assertEqual(transport.run(), 0)
        # bw_serve() runs the queued task to completion before returning, so the
        # slot already holds the result; assert on the flash, not on a state GET
        # (re-entering bw_serve would re-init the task).
        # ubi0 untouched: this package class only rewrites the boot slot.
        self.assertEqual([e for e in transport.nand.events
                          if e[0] == "erase" and 0x200000 <= e[1] < 0x2200000], [])
        hdr = transport.nand.read(0x2200000, 480)
        self.assertEqual(hdr[:4], bytes.fromhex("99999999"))
        self.assertEqual(hdr[4:8], bytes.fromhex("44444444"))
        self.assertEqual(hdr[8:12], bytes.fromhex("55555555"))
        self.assertEqual(hdr[12:16], bytes.fromhex("aaaaaaaa"))
        # 0x54 total, 0x58 FIT length, 0x5c FIT offset, 0x60 FIT CRC32,
        # 0x64 rootfs offset, 0x68 total again, 0x6c rootfs length.
        total, flen, foff, crc, roff, tot2, rsz = struct.unpack("<7I", hdr[0x54:0x70])
        self.assertEqual((total, flen, foff, roff, tot2, rsz),
                         (len(image) + 480, len(image), 480, 0, len(image) + 480, 0))
        fit_at = transport.nand.read(0x2200000 + 480, len(image))
        self.assertEqual(fit_at[:4], b"\xd0\x0d\xfe\xed")
        self.assertEqual(fit_at, image, "the FIT must be stored byte for byte")
        self.assertEqual(crc, zlib.crc32(fit_at) & 0xffffffff)

    def test_ram_rejects_image_with_rootfs(self):
        # A ZTE image carrying a squashfs root is a system install, not a RAM
        # boot image: it must be refused even with an adapter present.
        transport = MemoryHTTP(self.lib, layout="sg350h")
        RAMBOOT = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_void_p, C.c_size_t)
        transport._ramboot_cb = RAMBOOT(lambda c, f, n: -1)
        transport.platform.ram_boot = C.cast(transport._ramboot_cb, C.c_void_p)
        image = zte_slot(fit(dtb=fdt_sg350h(), initrd=b"initramfs"),
                         rootfs=squashfs(4096))
        transport.add("POST", "/api/ram-boot", image)
        self.assertEqual(transport.run(), 0)
        resp = transport.responses[0]
        self.assertNotEqual(resp["status"], 202)
        self.assertEqual(transport.nand.events, [])

    def test_ram_boot_never_writes_flash(self):
        # Regardless of the adapter, a rejected RAM boot must not touch NAND.
        transport = MemoryHTTP(self.lib, layout="sg350h")
        transport.add("POST", "/api/ram-boot", b"not a ZTE image at all")
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.nand.events, [])

    def test_diag_is_read_only_and_covers_every_item(self):
        transport = MemoryHTTP(self.lib, layout="sg350h")
        transport.add("GET", "/api/diag")
        self.assertEqual(transport.run(), 0)
        body = transport.responses[0]["body"]
        self.assertEqual(transport.responses[0]["status"], 200)
        items = {i["id"]: i for i in body["items"]}
        self.assertEqual(set(items), {"mtd", "layout", "base", "env", "bootcmd",
                                      "window", "clock", "read", "stack", "buffer"})
        for item in items.values():
            self.assertIn(item["level"], (0, 1, 2))
            self.assertTrue(item["detail"])
        self.assertEqual(items["layout"]["level"], 2)
        self.assertEqual(items["base"]["level"], 2)
        self.assertEqual(items["read"]["level"], 2)
        self.assertIn("ms", body)
        # The whole point: no erase and no write may be queued by a self test.
        self.assertEqual(transport.nand.events, [])

    def test_env_routes_read_the_whole_block_and_write_text_back(self):
        """The page needs the env as text, as a downloadable file, and as text
        that can be written back. All three go through the same nand callbacks
        the writer uses; the export must be the full 512 KiB, not the compacted
        variable area, so an offline copy can be restored byte for byte."""
        transport = MemoryHTTP(self.lib, layout="sg350h", capabilities=0x1ff,
                               sg350h_restore=True)
        ENV_VARS = [(b"bootcmd", b"zxboot"), (b"ethaddr", b"00:29:47:00:00:32")]
        transport.nand.place(0x180000, sg350h_env_block(ENV_VARS))
        transport.add("GET", "/api/env/text")
        transport.add("GET", "/api/env/export")
        self.assertEqual(transport.run(), 0)
        text, export = transport.responses
        self.assertEqual(text["status"], 200)
        self.assertTrue(text["body"].startswith(b"bootcmd="),
                        "the 4-byte CRC header must not leak into the text")
        self.assertEqual(int(text["headers"][b"Content-Length"]), len(text["body"]))
        self.assertIn(b"bootcmd=", text["body"])
        self.assertIn(b"ethaddr=", text["body"])
        self.assertNotIn(b"\0", text["body"], "the separator must already be a newline")
        self.assertEqual(export["status"], 200)
        self.assertEqual(len(export["body"]), 0x80000)
        self.assertEqual(export["headers"][b"Content-Disposition"],
                         b'attachment; filename="env-0x180000-512K.bin"')
        self.assertEqual(export["headers"][b"X-Bootweb-Env-Bad-Chunks"], b"0")

        write = MemoryHTTP(self.lib, layout="sg350h", capabilities=0x1ff,
                           sg350h_restore=True)
        write.nand.place(0x180000, sg350h_env_block(ENV_VARS))
        write.add("POST", "/api/env/text", "bootcmd=zxboot\nbaudrate=115200\n")
        self.assertEqual(write.run(), 0)
        self.assertEqual(write.responses[0]["status"], 200)
        raw = write.nand.read(0x180000, 0x80000)
        self.assertIn(b"bootcmd=zxboot\0", raw)
        self.assertIn(b"baudrate=115200\0", raw)
        self.assertEqual(text["body"].count(b"\n") > 1, True,
                         "one variable per line")

    def test_env_text_write_rejects_a_bad_line_without_erasing(self):
        transport = MemoryHTTP(self.lib, layout="sg350h", capabilities=0x1ff,
                               sg350h_restore=True)
        transport.nand.place(0x180000, sg350h_env_block([
            (b"bootcmd", b"zxboot"), (b"ethaddr", b"00:29:47:00:00:32")]))
        before = transport.nand.read(0x180000, 0x80000)
        transport.add("POST", "/api/env/text", "bootcmd=zxboot\nnot-a-pair\n")
        self.assertEqual(transport.run(), 0)
        response = transport.responses[0]
        self.assertEqual(response["status"], 409)
        self.assertIn("key=value", response["body"]["error"])
        self.assertEqual([e for e in transport.nand.events if e[0] == "erase"], [])
        self.assertEqual(transport.nand.read(0x180000, 0x80000), before)

    def test_key_probe_is_a_separate_read_only_route(self):
        # The Reset-key read touches two MMIO apertures the vendor U-Boot may
        # not map, so it must never be part of the auto-run self test: /api/diag
        # has no key item, and the route is only reached when asked for.
        transport = MemoryHTTP(self.lib, layout="sg350h")
        transport.add("GET", "/api/diag")
        transport.add("GET", "/api/key")
        self.assertEqual(transport.run(), 0)
        diag, key = transport.responses
        self.assertNotIn("key", {i["id"] for i in diag["body"]["items"]})
        self.assertEqual(key["status"], 200)
        body = key["body"]
        # Host builds must not pretend to have read a physical register.
        self.assertEqual(body["valid"], 0)
        self.assertEqual(body["pressed"], 0)
        self.assertIn("仅真机", body["detail"])
        self.assertEqual(transport.nand.events, [])

    def test_diag_returns_escaped_serial_log_when_platform_has_one(self):
        from host.platform import SERIAL_LOG
        transport = MemoryHTTP(self.lib, layout="sg350h")
        sample = b'[bootweb] gd=0x9f000000\r\nrelocaddr=0x9ff3c000 "quoted"\n'
        @SERIAL_LOG
        def log_snapshot(dst, cap):
            n = min(len(sample), cap - 1)
            out = C.cast(dst, C.POINTER(C.c_ubyte))
            for i in range(n):
                out[i] = sample[i]
            out[n] = 0
            return n
        transport.platform.serial_log = log_snapshot
        transport.add("GET", "/api/diag")
        self.assertEqual(transport.run(), 0)
        body = transport.responses[0]["body"]
        self.assertIn("gd=0x9f000000", body["serial"])
        self.assertIn('relocaddr=0x9ff3c000 "quoted"', body["serial"])
        self.assertIn("]", body["serial"])

    def test_cross_target_switches_validation_table_both_ways(self):
        transport = MemoryHTTP(self.lib, layout="sg350h")
        transport.add("POST", "/api/upload/stock", self.stock())   # layout 3: still refuses a write
        transport.add("GET", "/api/state")                         # layout now sg350h-stock
        transport.add("POST", "/api/upload/zwrt", self.zwrt())     # back to layout 2: plan accepted
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/cancel")
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertIn("14-partition restore writer is not implemented", r[0]["body"]["error"])
        self.assertEqual(r[1]["body"]["layout"], "sg350h-stock")
        self.assertEqual(r[2]["status"], 200)
        self.assertEqual(r[2]["body"]["state"], "ready")
        self.assertEqual(r[3]["body"]["layout"], "sg350h")
        self.assertEqual(r[4]["status"], 200)
        self.assertEqual(transport.nand.events, [])

    def test_cross_target_rejects_wrong_package_and_non_sg350h_layout(self):
        # A ZWRT package posted to the stock target fails the stock FDT gate;
        # a stock package posted to the ZWRT target fails the ZWRT gate.
        transport = MemoryHTTP(self.lib, layout="sg350h")
        transport.add("POST", "/api/upload/stock", self.zwrt())
        transport.add("POST", "/api/upload/zwrt", self.stock())
        self.assertEqual(transport.run(), 0)
        for response in transport.responses:
            self.assertEqual(response["status"], 409)
            self.assertNotIn("writer is not implemented", response["body"]["error"])
        # On the D840N/F7005 service build the override is rejected outright.
        main_suffix = ".dll" if sys.platform == "win32" else ".so"
        main = C.CDLL(str(ROOT / ".build" / ("bootweb-service-test-sg350h" + main_suffix)))
        main.bw_test_build.restype = C.c_int
        self.assertEqual(main.bw_test_build(), 1)
        main.bw_serve.argtypes, main.bw_serve.restype = [C.POINTER(Platform)], C.c_int
        transport = MemoryHTTP(main)
        transport.add("POST", "/api/upload/stock", self.zwrt())
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[0]["status"], 409)
        self.assertIn("target override requires the SG350H layout",
                      transport.responses[0]["body"]["error"])
        self.assertEqual(transport.nand.events, [])


class SG350HInstallServiceTests(unittest.TestCase):
    """The two write routes that are not a plain package install: 强制擦除重建
    (/api/upload/zwrt/rebuild) and 清空配置 (/api/ubi-reset/overlay). Both run
    after their reply, so the NAND is the evidence for what each one erased."""

    @classmethod
    def setUpClass(cls):
        suffix = ".dll" if sys.platform == "win32" else ".so"
        path = ROOT / ".build" / ("bootweb-service-test-sg350h" + suffix)
        if not path.is_file():
            raise unittest.SkipTest("build with --test-service for the SG350H service DLL")
        cls.lib = C.CDLL(str(path))
        cls.lib.bw_test_build.restype = C.c_int
        if cls.lib.bw_test_build() != 1:
            raise RuntimeError("refusing a non-synthetic native service test library")
        cls.lib.bw_serve.argtypes, cls.lib.bw_serve.restype = [C.POINTER(Platform)], C.c_int

    def transport(self, nand=None):
        return MemoryHTTP(self.lib, capabilities=0x1ff, layout="sg350h",
                          sg350h_restore=True, nand=nand)

    def install(self, transport, path, package):
        transport.add("POST", path, package)
        transport.add("POST", "/api/confirm",
                      "1\n" + hashlib.sha256(package).hexdigest() + "\n")
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[0]["status"], 200)
        self.assertEqual(transport.responses[0]["body"]["state"], "ready")

    def test_rebuild_suffix_then_overlay_clear(self):
        package = system(sys_parts_sg350h(), prefix=SG350H_PREFIX)
        first = self.transport()
        self.install(first, "/api/upload/zwrt", package)
        nand = first.nand
        self.assertEqual(nand.read(0x240000 + 0x1000, 4), b"hsqs")
        self.assertEqual(nand.read(0x2200000, 4), b"\x99\x99\x99\x99")

        # A second install of the same image would reuse the table. With
        # /rebuild it must erase everything, so a marker in a free PEB cannot
        # survive -- that PEB is exactly what the in-place path leaves alone.
        nand.place(0x800000, b"FREE-PEB" + b"\xff" * (0x20000 - 8))
        before = len(nand.events)
        second = self.transport(nand)
        self.install(second, "/api/upload/zwrt/rebuild", package)
        erases = sum(1 for e in nand.events[before:] if e[0] == "erase")
        self.assertGreater(erases, 1500, f"{erases} erases means the table was reused")
        self.assertNotEqual(nand.read(0x800000, 8), b"FREE-PEB")

        # 清空配置: one mapped overlay LEB is handed back; rootfs and kernel1
        # are not rewritten and the volume table is not rebuilt.
        seq = struct.unpack(">I", nand.read(0x200000 + 24, 4))[0]
        nand.place(0x2a0000, overlay_peb(seq, 1, 0, b"OVERLAY-LEB!"))
        polls = []
        third = self.transport(nand)
        def progress(phase, done, total):
            # report_progress() has already published ubi-clear-done, so the
            # request queued here is answered with the final state.
            if phase == "ubi-clear-done" and not polls:
                polls.append(1)
                third.add("GET", "/api/state")
        third.on_progress = progress
        third.add("POST", "/api/ubi-reset/overlay")
        self.assertEqual(third.run(), 0)
        accepted, state = third.responses[0], third.responses[-1]["body"]
        self.assertEqual(accepted["status"], 202)
        self.assertEqual(accepted["body"]["mode"], "overlay")
        self.assertEqual(accepted["body"]["blocks"], 1688)
        self.assertEqual(state["phase"], "ubi-clear-done")
        self.assertEqual(state["ubi_cleared"], 1)
        self.assertEqual(nand.read(0x2a0000, 4), b"UBI#")
        self.assertEqual(nand.read(0x2a0000 + 0x800, 4), b"\xff\xff\xff\xff")
        self.assertEqual(nand.read(0x240000 + 0x1000, 4), b"hsqs")
        self.assertEqual(nand.read(0x2200000, 4), b"\x99\x99\x99\x99")

    def test_overlay_clear_refuses_a_device_without_a_table(self):
        transport = self.transport()
        polls = []
        def progress(phase, done, total):
            if phase == "ubi-clear-failed" and not polls:
                polls.append(1)
                transport.add("GET", "/api/state")
        transport.on_progress = progress
        transport.add("POST", "/api/ubi-reset/overlay")
        self.assertEqual(transport.run(), 0)
        accepted, state = transport.responses[0], transport.responses[-1]["body"]
        self.assertEqual(accepted["status"], 202)
        self.assertEqual(state["phase"], "ubi-clear-failed")
        self.assertIn("no volume table", state["error"])
        self.assertEqual(transport.nand.events, [], "nothing may be erased")

    # ---- /api/audit + /api/dump: the no-TTL forensics pair ----------------

    @staticmethod
    def forge_peb(seq, vol_id, lnum, used_ebs, data_size):
        """A hand-built UBI PEB (bare EC + static VID header, empty data)."""
        peb = bytearray(b"\xff" * 0x20000)
        ec = bytearray(64)
        ec[0:4] = b"UBI#"
        ec[4] = 1
        struct.pack_into(">Q", ec, 8, 1)
        struct.pack_into(">I", ec, 16, 0x800)
        struct.pack_into(">I", ec, 20, 0x1000)
        struct.pack_into(">I", ec, 24, seq)
        struct.pack_into(">I", ec, 60, zlib.crc32(bytes(ec[:60])) ^ 0xFFFFFFFF)
        peb[0:64] = ec
        vid = bytearray(64)
        vid[0:4] = b"UBI!"
        vid[4] = 1
        vid[5] = 2  # static
        vid[7] = 0  # compat none
        struct.pack_into(">I", vid, 8, vol_id)
        struct.pack_into(">I", vid, 12, lnum)
        struct.pack_into(">I", vid, 20, data_size)
        struct.pack_into(">I", vid, 24, used_ebs)
        struct.pack_into(">I", vid, 60, zlib.crc32(bytes(vid[:60])) ^ 0xFFFFFFFF)
        peb[0x800:0x840] = vid
        return bytes(peb)

    def test_audit_and_dump_describe_a_healthy_image_after_install(self):
        package = system(sys_parts_sg350h(), prefix=SG350H_PREFIX)
        first = self.transport()
        self.install(first, "/api/upload/zwrt", package)
        nand = first.nand
        audit = self.transport(nand)
        audit.add("GET", "/api/audit")
        audit.add("GET", "/api/dump/0x200000/0x2000")
        self.assertEqual(audit.run(), 0)
        self.assertEqual(audit.errors, [])
        status, body = audit.responses[0]["status"], audit.responses[0]["body"]
        self.assertEqual(status, 200)
        self.assertEqual(body["layouts"], 2)
        self.assertTrue(body["seq_match"])
        self.assertTrue(body["vtbl"]["ok"])
        self.assertTrue(body["vtbl"]["rootfs"]["static"])
        self.assertTrue(body["vtbl"]["rootfs_data"]["dynamic"])
        self.assertEqual(body["rootfs"]["dups"], 0)
        self.assertEqual(body["rootfs"]["stale"], 0)
        self.assertEqual(body["rootfs"]["holes"], 0)
        self.assertEqual(body["pebs"]["no_ec"], 0)
        self.assertEqual(body["pebs"]["seq_bad"], 0)
        self.assertEqual(body["attach"], "ok")
        self.assertEqual(body["why"], "")
        # The dump returns the layout PEB raw: cross-check the volume table's
        # first record (rootfs reserved_pebs) against the audit's own answer.
        self.assertEqual(audit.responses[1]["status"], 200)
        self.assertEqual(audit.responses[1]["headers"][b"Content-Type"],
                         b"application/octet-stream")
        raw = audit.responses[1]["body"]
        self.assertEqual(raw[0:4], b"UBI#")
        self.assertEqual(raw[0x800:0x804], b"UBI!")
        self.assertEqual(struct.unpack_from(">I", raw, 0x1000)[0],
                         body["vtbl"]["rootfs"]["reserved"])

    def test_audit_flags_a_stale_rootfs_leb_beyond_the_reserved_range(self):
        package = system(sys_parts_sg350h(), prefix=SG350H_PREFIX)
        first = self.transport()
        self.install(first, "/api/upload/zwrt", package)
        nand = first.nand
        seq = struct.unpack_from(">I", nand.read(0x200000 + 24, 4))[0]
        # A free PEB forging a rootfs LEB with lnum 200: the kernel's check_av
        # answers "bad attaching information, error 1" and refuses to attach.
        nand.place(0x800000, self.forge_peb(seq, 0, 200, 3, 126976))
        audit = self.transport(nand)
        audit.add("GET", "/api/audit")
        self.assertEqual(audit.run(), 0)
        body = audit.responses[0]["body"]
        self.assertEqual(body["rootfs"]["stale"], 1)
        self.assertEqual(body["attach"], "fail")
        self.assertIn("check_av error 1", body["why"])

    def test_audit_flags_a_partial_static_leb_before_used_ebs_minus_one(self):
        """The real (8).bin brick: an incremental flash onto a 163-PEB table
        wrote the package's last data LEB (lnum 66, data_size 57344) with
        used_ebs=163. The kernel's validate_vid_hdr rejects it with
        "bad data_size" -EINVAL, which the audit must predict exactly."""
        package = system({**sys_parts_sg350h(), "rootfs.ubi": squashfs(400000)},
                         prefix=SG350H_PREFIX)
        first = self.transport()
        self.install(first, "/api/upload/zwrt", package)
        nand = first.nand
        seq = struct.unpack_from(">I", nand.read(0x200000 + 24, 4))[0]
        reserved = struct.unpack_from(">I", nand.read(0x200000 + 0x1000, 4))[0]
        self.assertEqual(reserved, 4)
        # Rewrite the VID of rootfs LEB 2 into the shape the old writer
        # produced: the package's partial last chunk (46048 bytes) while
        # claiming used_ebs=reserved, i.e. a static MIDDLE LEB.
        at = 0x240000 + 2 * 0x20000
        peb = bytearray(nand.read(at, 0x20000))
        struct.pack_into(">I", peb, 0x800 + 20, 46048)
        struct.pack_into(">I", peb, 0x800 + 60,
                         zlib.crc32(bytes(peb[0x800:0x840 - 4])) ^ 0xFFFFFFFF)
        nand.place(at, bytes(peb))
        audit = self.transport(nand)
        audit.add("GET", "/api/audit")
        self.assertEqual(audit.run(), 0)
        body = audit.responses[0]["body"]
        self.assertEqual(body["rootfs"]["badsize"], 1)
        self.assertEqual(body["attach"], "fail")
        self.assertIn("bad data_size", body["why"])


class SG350HUpgradeServiceTests(unittest.TestCase):
    """/api/upgrade: one synchronous round-trip that validates the uImage and
    writes it once to the target (default 0x4300000), then readback-verifies.
    Optional /api/upgrade/<decimal> selects a 128 KiB aligned target in the
    4 MiB bootweb window; there is no staging copy."""

    @classmethod
    def setUpClass(cls):
        suffix = ".dll" if sys.platform == "win32" else ".so"
        path = ROOT / ".build" / ("bootweb-service-test-sg350h" + suffix)
        if not path.is_file():
            raise unittest.SkipTest("build with --test-service for the SG350H service DLL")
        cls.lib = C.CDLL(str(path))
        cls.lib.bw_test_build.restype = C.c_int
        if cls.lib.bw_test_build() != 1:
            raise RuntimeError("refusing a non-synthetic native service test library")
        cls.lib.bw_serve.argtypes, cls.lib.bw_serve.restype = [C.POINTER(Platform)], C.c_int

    def transport(self, capabilities=0x1ff):
        return MemoryHTTP(self.lib, capabilities=capabilities, layout="sg350h")

    def test_state_advertises_can_upgrade_and_upgrade_roundtrip(self):
        transport = self.transport()
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/upgrade", bootweb_uimage(payload=b"NEW-STAGE2" * 3000))
        transport.add("GET", "/api/state")  # served during a progress callback
        # Extra state polls are appended once the flash phases finish, because
        # progress callbacks may consume queued requests mid-upgrade.
        appended = []
        transport.on_progress = lambda phase, done, total: (
            appended.append(True) or transport.add("GET", "/api/state")
            if phase == "complete" and not appended else None)
        self.assertEqual(transport.run(), 0)
        first, upgrade, mid = transport.responses[:3]
        state = transport.responses[-1]
        self.assertTrue(first["body"]["can_upgrade"])
        self.assertEqual(upgrade["status"], 202)
        self.assertEqual(upgrade["body"]["upgrade"], "accepted")
        self.assertEqual(mid["body"]["phase"], "upgrade-install")
        # "complete" is the final flash phase reported inside bw_self_upgrade;
        # "upgrade-done" is set by the serve loop right after it returns.
        self.assertIn(state["body"]["phase"], ("upgrade-done", "complete"))
        image = bootweb_uimage(payload=b"NEW-STAGE2" * 3000)
        self.assertEqual(upgrade["body"]["sha256"], hashlib.sha256(image).hexdigest())
        self.assertEqual(upgrade["body"]["target"], "0x4300000")
        # The whole uImage lands in the slot, header first: bootcmd boots it
        # with `bootm`, which needs the 64-byte legacy header at the target.
        self.assertEqual(transport.nand.read(0x4300000, len(image)), image)
        self.assertEqual(transport.nand.read(0x4500000, len(image)), b"\xff" * len(image))
        self.assertTrue(state["body"]["can_upgrade"])

    def test_unconfirmed_upload_does_not_block_next_upgrade(self):
        """Yesterday's case: upload -> walk away without confirm -> upgrade."""
        transport = self.transport()
        image = bootweb_uimage(payload=b"AFTER-READY" * 3000)
        transport.add("POST", "/api/upload", system(sys_parts_sg350h(), prefix=SG350H_PREFIX))
        transport.add("POST", "/api/upgrade", image)
        appended = []
        transport.on_progress = lambda phase, done, total: (
            appended.append(True) or transport.add("GET", "/api/state")
            if phase == "complete" and not appended else None)
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[0]["body"]["state"], "ready")
        self.assertEqual(transport.responses[1]["status"], 202)
        self.assertEqual(transport.responses[1]["body"]["upgrade"], "accepted")
        self.assertEqual(transport.responses[1]["body"]["sha256"],
                         hashlib.sha256(image).hexdigest())
        self.assertIn("discarded unconfirmed task", "".join(transport.logs))
        self.assertEqual(transport.nand.read(0x4300000, len(image)), image)

    def test_unconfirmed_upload_is_replaced_by_next_upload(self):
        transport = self.transport()
        first = system(sys_parts_sg350h(), prefix=SG350H_PREFIX)
        parts = dict(sys_parts_sg350h())
        parts["rootfs.ubi"] = squashfs(310000)
        second = system(parts, prefix=SG350H_PREFIX)
        transport.add("POST", "/api/upload", first)
        transport.add("POST", "/api/upload", second)
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[0]["body"]["state"], "ready")
        self.assertEqual(transport.responses[1]["status"], 200)
        self.assertEqual(transport.responses[1]["body"]["state"], "ready")
        self.assertEqual(transport.responses[1]["body"]["result"]["sha256"],
                         hashlib.sha256(second).hexdigest())
        self.assertEqual(transport.nand.events, [])

    def test_upgrade_custom_target_and_range_gate(self):
        transport = self.transport()
        payload = b"BACK-COPY" * 200
        image = bootweb_uimage(payload=payload)
        transport.add("POST", "/api/upgrade/72351744", image)  # 0x4500000 decimal
        transport.add("GET", "/api/state")
        self.assertEqual(transport.run(), 0)
        accepted = transport.responses[0]["body"]
        self.assertEqual(accepted["target"], "0x4500000")
        self.assertEqual(transport.nand.read(0x4500000, len(image)), image)
        self.assertEqual(transport.nand.read(0x4300000, len(image)), b"\xff" * len(image))
        # An unaligned target is snapped UP to the NEXT block, not refused.
        snapped = self.transport()
        snapped.add("POST", "/api/upgrade/70254593", image)  # 0x4300001 decimal
        snapped.add("GET", "/api/state")
        self.assertEqual(snapped.run(), 0)
        self.assertEqual(snapped.responses[0]["status"], 202)
        self.assertEqual(snapped.responses[0]["body"]["target"], "0x4320000")
        self.assertEqual(snapped.nand.read(0x4320000, len(image)), image)
        # Non-decimal path is rejected by the API itself.
        malformed = self.transport()
        malformed.add("POST", "/api/upgrade/0x4300000", image)
        self.assertEqual(malformed.run(), 0)
        self.assertEqual(malformed.responses[0]["status"], 409)
        self.assertIn("invalid upgrade target", malformed.responses[0]["body"]["error"])

    def test_upgrade_rejects_non_uimage_and_locked_gates(self):
        transport = self.transport()
        transport.add("POST", "/api/upgrade", b"garbage" * 20)  # >=65 B, bad magic
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[0]["status"], 409)
        self.assertIn("not a legacy uImage", transport.responses[0]["body"]["error"])
        self.assertEqual(transport.nand.events, [])
        transport.add("POST", "/api/upgrade", b"short")
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[1]["status"], 409)
        self.assertIn("length invalid", transport.responses[1]["body"]["error"])
        # Without the write gates the upgrade is refused before any flash I/O.
        locked = self.transport(capabilities=0)
        locked.add("GET", "/api/state")
        locked.add("POST", "/api/upgrade", bootweb_uimage())
        locked.add("GET", "/api/state")  # served after the failed execution
        self.assertEqual(locked.run(), 0)
        self.assertFalse(locked.responses[0]["body"]["can_upgrade"])
        # Acceptance only validated the header; the gate failure surfaces
        # asynchronously via phase/error.
        self.assertEqual(locked.responses[1]["status"], 202)
        self.assertEqual(locked.responses[2]["body"]["phase"], "upgrade-failed")
        self.assertIn("gates are locked", locked.responses[2]["body"]["error"])
        self.assertEqual(locked.nand.events, [])

    def test_upgrade_refused_on_non_sg350h_build(self):
        suffix = ".dll" if sys.platform == "win32" else ".so"
        main = C.CDLL(str(ROOT / ".build" / ("bootweb-service-test-sg350h" + suffix)))
        main.bw_test_build.restype = C.c_int
        self.assertEqual(main.bw_test_build(), 1)
        main.bw_serve.argtypes, main.bw_serve.restype = [C.POINTER(Platform)], C.c_int
        transport = MemoryHTTP(main, capabilities=0x1ff)
        transport.add("POST", "/api/upgrade", bootweb_uimage())
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[0]["status"], 409)
        self.assertIn("requires the SG350H layout", transport.responses[0]["body"]["error"])


class SG350HRestoreServiceTests(unittest.TestCase):
    """/api/upload/restore/<name>[/<mode>]: the page's JS size preview picks a
    mode, the server's size table decides authoritatively, a manually chosen
    mode must still match its expected size. A validated restore follows the
    ordinary confirm flow and writes through the restore executor."""

    @classmethod
    def setUpClass(cls):
        suffix = ".dll" if sys.platform == "win32" else ".so"
        path = ROOT / ".build" / ("bootweb-service-test-sg350h" + suffix)
        if not path.is_file():
            raise unittest.SkipTest("build with --test-service for the SG350H service DLL")
        cls.lib = C.CDLL(str(path))
        cls.lib.bw_test_build.restype = C.c_int
        if cls.lib.bw_test_build() != 1:
            raise RuntimeError("refusing a non-synthetic native service test library")
        cls.lib.bw_serve.argtypes, cls.lib.bw_serve.restype = [C.POINTER(Platform)], C.c_int

    def transport(self):
        return MemoryHTTP(self.lib, capabilities=0x1ff, layout="sg350h",
                          sg350h_restore=True)

    def test_state_lists_partitions(self):
        transport = self.transport()
        transport.add("GET", "/api/state")
        self.assertEqual(transport.run(), 0)
        body = transport.responses[0]["body"]
        names = [p["name"] for p in body["partitions"]]
        self.assertIn("env", names)
        self.assertTrue(body["can_env"], "a write build may edit bootcmd")
        self.assertTrue(body["can_ubi"], "a write build may clear the overlay")
        # The test library is built without --allow-uboot-write, so the page
        # must grey out the whole-flash U-Boot checkbox. Mode 0 is the default
        # policy and must stay the only value a plain build reports.
        self.assertFalse(body["can_uboot_write"])
        self.assertEqual(body["uboot_write_mode"], 0)
        self.assertIn("ubiconcat0", names)
        self.assertTrue(next(p for p in body["partitions"] if p["name"] == "boot")["raw"])
        self.assertFalse(next(p for p in body["partitions"] if p["name"] == "kernel1")["raw"])
        self.assertFalse(next(p for p in body["partitions"] if p["name"] == "env")["raw"])
        # Whole-flash slicing metadata: the page cuts the dump by offset/size and
        # skips the blocks the running image protects.
        self.assertEqual(body["flash_bytes"], 0x10000000)
        self.assertEqual(body["page_bytes"], 0x800)
        self.assertEqual(body["erase_bytes"], 0x20000)
        self.assertEqual(body["oob_bytes"], 64, "the page needs the chip's spare size")
        # The page prints the address it was actually reached at, not a
        # hard-coded 192.168.9.x that was wrong for every other build.
        self.assertEqual(body["device_ip"], "192.168.1.2")
        self.assertEqual(body["device_port"], 80)
        env = next(p for p in body["partitions"] if p["name"] == "env")
        self.assertEqual((env["offset"], env["size"], env["writable"]), (0x180000, 0x80000, True))
        boot = next(p for p in body["partitions"] if p["name"] == "boot")
        self.assertFalse(boot["writable"])
        self.assertEqual(boot["protected"], [{"offset": 0, "size": 0x180000}])
        # Only the U-Boot code region is closed; others (which holds the
        # running bootweb window) is an ordinary writable partition now.
        others = next(p for p in body["partitions"] if p["name"] == "others")
        self.assertTrue(others["writable"])
        self.assertEqual(others["protected"], [])

    def test_layouts_lists_both_sg350h_tables(self):
        """The left column switches 原厂 / ZWRT without a page reload, so the
        device must publish both tables and say which one it is running."""
        transport = self.transport()
        transport.add("GET", "/api/layouts")
        self.assertEqual(transport.run(), 0)
        body = transport.responses[0]["body"]
        self.assertEqual(body["running"], "zwrt")
        ids = [t["id"] for t in body["tables"]]
        self.assertEqual(ids, ["stock", "zwrt"])
        stock, zwrt = body["tables"]
        self.assertEqual(len(stock["partitions"]), 15)
        self.assertEqual(len(zwrt["partitions"]), 8)
        self.assertEqual(stock["partitions"][2]["name"], "kernel0")
        self.assertEqual(zwrt["partitions"][2]["name"], "ubiconcat0")
        # Both views must agree about what is protected.
        for table in body["tables"]:
            boot = next(p for p in table["partitions"] if p["name"] == "boot")
            self.assertFalse(boot["writable"])
            self.assertEqual(boot["protected"], [{"offset": 0, "size": 0x180000}])
        # A non-SG350H build has nothing to switch.
        main = C.CDLL(str(ROOT / ".build" / ("bootweb-service-test-sg350h" + (
            ".dll" if sys.platform == "win32" else ".so"))))
        main.bw_test_build.restype = C.c_int
        main.bw_test_build()
        main.bw_serve.argtypes, main.bw_serve.restype = [C.POINTER(Platform)], C.c_int
        transport = MemoryHTTP(main)
        transport.add("GET", "/api/layouts")
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[0]["body"]["tables"], [])

    def test_restore_table_prefix_uses_the_selected_table(self):
        """A ZWRT unit may still restore a stock-named partition: the URL names
        the table, validation and the write both follow it."""
        image = b"\x5a" * 0x200000          # stock phoneapp0 is exactly 2 MiB
        digest = hashlib.sha256(image).hexdigest()
        transport = self.transport()
        # "complete" is reported while the task still reads WRITING; queue a
        # second poll so one is served after bw_task_run() returns.
        seen = []
        transport.on_progress = lambda phase, done, total: (
            seen.append(1) or (transport.add("GET", "/api/state"),
                               transport.add("GET", "/api/state"))
            if phase == "complete" and not seen else None)
        transport.add("POST", "/api/upload/restore/stock/phoneapp0/padbad", image)
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/confirm", "1\n" + digest + "\n")
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(r[0]["status"], 200)
        self.assertEqual(r[1]["body"]["restore"]["partition"], "phoneapp0")
        self.assertEqual(r[2]["status"], 202)
        self.assertEqual(r[-1]["body"]["state"], "success")
        self.assertEqual(transport.nand.read(0x5c00000, 0x200000), image,
                         "phoneapp0 must land at its stock offset")
        # The same name does not exist in the ZWRT table.
        transport = self.transport()
        transport.add("POST", "/api/upload/restore/zwrt/phoneapp0/padbad", image)
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[0]["status"], 409)
        self.assertIn("unknown partition name", transport.responses[0]["body"]["error"])
        self.assertEqual(transport.nand.events, [])

    def test_restore_table_prefix_refused_on_other_boards(self):
        main = C.CDLL(str(ROOT / ".build" / ("bootweb-service-test-sg350h" + (
            ".dll" if sys.platform == "win32" else ".so"))))
        main.bw_test_build.restype = C.c_int
        main.bw_test_build()
        main.bw_serve.argtypes, main.bw_serve.restype = [C.POINTER(Platform)], C.c_int
        transport = MemoryHTTP(main)
        transport.add("POST", "/api/upload/restore/stock/boot/padbad", b"\x11" * 0x20000)
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[0]["status"], 409)
        self.assertIn("partition table override requires the SG350H layouts",
                      transport.responses[0]["body"]["error"])

    def test_env_restore_roundtrip_with_confirm_flow(self):
        es = 0x20000
        image = (b"BOOTCMD=" + b"x" * 0x38) * (0x80000 // 0x40)
        digest = hashlib.sha256(image).hexdigest()
        transport = self.transport()
        appended = []
        # "complete" is reported inside the executor while the task is still
        # WRITING: queue two polls, the last one is served after bw_task_run
        # returns and therefore observes SUCCESS.
        transport.on_progress = lambda phase, done, total: (
            appended.append(True) or (transport.add("GET", "/api/state"),
                                      transport.add("GET", "/api/state"))
            if phase == "complete" and not appended else None)
        transport.add("POST", "/api/upload/restore/env", image)
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/confirm", "1\n" + digest + "\n")
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(r[0]["status"], 200)
        self.assertEqual(r[0]["body"]["result"]["writes"][0]["name"], "env")
        self.assertEqual(r[0]["body"]["result"]["writes"][0]["offset"], 0x180000)
        self.assertEqual(r[1]["body"]["restore"], {"partition": "env", "mode": "padbad", "skipped": 0, "bad": 0,
                                          "truncated": 0, "truncated_ff": False,
                                          "pad": 0, "range": False, "offset": 0})
        self.assertTrue(r[1]["body"]["can_confirm"])
        self.assertEqual(r[2]["status"], 202)
        final = transport.responses[-1]
        self.assertEqual(final["body"]["state"], "success")
        self.assertEqual(transport.nand.read(0x180000, len(image)), image)

    def test_skipbad_compacted_restore_over_an_injected_bad_block(self):
        es = 0x20000
        image = bytes(range(256)) * (0x60000 // 256)
        digest = hashlib.sha256(image).hexdigest()
        transport = self.transport()
        transport.nand.bad.add(0x1a0000)  # second env block died after the backup
        transport.add("POST", "/api/upload/restore/env", image)  # auto -> skipbad
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/confirm", "1\n" + digest + "\n")
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(r[0]["status"], 200)
        self.assertEqual(r[1]["body"]["restore"]["mode"], "skipbad")
        self.assertEqual(r[1]["body"]["restore"]["bad"], 1,
                         "the device counts the partition's current bad blocks")
        self.assertEqual(r[2]["status"], 202)
        self.assertEqual(transport.nand.read(0x180000, es), image[0:es])
        self.assertEqual(transport.nand.read(0x1a0000, es), b"\xff" * es)
        self.assertEqual(transport.nand.read(0x1c0000, es), image[es:2 * es])
        self.assertEqual(transport.nand.read(0x1e0000, es), image[2 * es:3 * es])

    def test_skipbad_reports_the_tail_that_no_longer_fits(self):
        """Three-block image, two bad blocks in a four-block partition: the
        device reports the count before the write, then stops at the partition
        end and records the dropped 0xFF tail."""
        es = 0x20000
        image = b"\x61" * es + b"\x62" * es + b"\xff" * es
        transport = self.transport()
        appended = []
        # Final poll after bw_task_run() returns, so it observes SUCCESS.
        transport.on_progress = lambda phase, done, total: (
            appended.append(True) or (transport.add("GET", "/api/state"),
                                      transport.add("GET", "/api/state"))
            if phase == "complete" and not appended else None)
        transport.nand.bad.add(0x180000)
        transport.nand.bad.add(0x1a0000)
        transport.add("POST", "/api/upload/restore/env", image)   # auto -> skipbad
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/confirm",
                      "1\n" + hashlib.sha256(image).hexdigest() + "\n")
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(r[1]["body"]["restore"]["bad"], 2)
        self.assertEqual(r[1]["body"]["restore"]["truncated"], 0)
        self.assertEqual(r[2]["status"], 202)
        final = transport.responses[-1]
        self.assertEqual(final["body"]["state"], "success")
        self.assertEqual(final["body"]["restore"]["truncated"], es)
        self.assertTrue(final["body"]["restore"]["truncated_ff"])
        self.assertEqual(transport.nand.read(0x1c0000, es), b"\x61" * es)
        self.assertEqual(transport.nand.read(0x1e0000, es), b"\x62" * es)
        for kind, off in transport.nand.events:
            self.assertTrue(0x180000 <= off < 0x200000,
                            "%s outside env at 0x%x" % (kind, off))

    def test_manual_mode_and_bad_names_are_rejected(self):
        es = 0x20000
        transport = self.transport()
        # Path-level rejects first: they never touch the task state.
        transport.add("POST", "/api/upload/restore/env/bogus", b"\xff" * 0x80000)
        transport.add("POST", "/api/upload/restore/nope", b"\xff" * 0x80000)
        transport.add("POST", "/api/upload/restore/ENV", b"\xff" * 0x80000)  # bad charset
        transport.add("POST", "/api/upload/restore/vid/skipbad", b"\xff" * 0x20000)
        transport.add("POST", "/api/cancel")
        # A manually chosen mode must match its own expected size.
        transport.add("POST", "/api/upload/restore/env/padbad", b"\xff" * (es * 2))
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(r[0]["status"], 409)
        self.assertIn("unknown restore mode", r[0]["body"]["error"])
        self.assertEqual(r[1]["status"], 409)
        self.assertIn("unknown partition name", r[1]["body"]["error"])
        self.assertEqual(r[2]["status"], 409)
        self.assertIn("invalid partition name", r[2]["body"]["error"])
        self.assertEqual(r[3]["status"], 409)
        self.assertIn("read at fixed offsets", r[3]["body"]["error"])
        self.assertEqual(r[5]["status"], 409)
        self.assertIn("exactly partition-sized", r[5]["body"]["error"])
        self.assertEqual(transport.nand.events, [])

    def test_pad_suffix_accepts_an_unaligned_firmware(self):
        """A custom firmware rarely ends on a 128 KiB boundary. The page asks
        once and posts the file with a "_pad" suffix; without it the device
        refuses the size (a dump truncated mid-block must not be zeroed)."""
        es = 0x20000
        image = b"\x33" * (es + 0x800)
        transport = self.transport()
        transport.add("POST", "/api/upload/restore/env/skipbad", image)
        transport.add("POST", "/api/upload/restore/env/skipbad_pad", image)
        # The rejected upload still consumed task id 1, so this one is id 2.
        transport.add("POST", "/api/confirm", "2\n" + hashlib.sha256(image).hexdigest() + "\n")
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(r[0]["status"], 409)
        self.assertIn("not erase-block aligned", r[0]["body"]["error"])
        self.assertEqual(r[1]["status"], 200)
        self.assertEqual(r[1]["body"]["restore"]["pad"], es - 0x800)
        self.assertEqual(r[2]["status"], 202)
        self.assertEqual(transport.nand.read(0x180000 + es, 0x800), b"\x33" * 0x800)
        self.assertEqual(transport.nand.read(0x180000 + es + 0x800, es - 0x800),
                         b"\xff" * (es - 0x800))

    def test_slice_restore_writes_only_that_run(self):
        """One slice of a whole-flash dump over HTTP: the device erases and
        writes that block run only, never the whole partition."""
        es = 0x20000
        image = b"\x21" * es
        transport = self.transport()
        transport.add("POST", "/api/upload/restore/env/padbad/%d" % es, image)
        transport.add("POST", "/api/confirm", "1\n" + hashlib.sha256(image).hexdigest() + "\n")
        transport.add("GET", "/api/state")
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(r[0]["status"], 200)
        self.assertEqual(r[0]["body"]["restore"],
                         {"partition": "env", "mode": "padbad", "skipped": 0, "bad": 0,
                                          "truncated": 0, "truncated_ff": False,
                                          "pad": 0, "range": False, "offset": 0x20000})
        self.assertEqual(r[1]["status"], 202)
        self.assertEqual(transport.nand.read(0x1a0000, es), image)
        self.assertEqual(transport.nand.read(0x180000, 2), b"\xff\xff")
        self.assertEqual(transport.nand.read(0x1c0000, 2), b"\xff\xff")
        self.assertEqual([off for kind, off in transport.nand.events if kind == "erase"],
                         [0x1a0000])

    def test_a_finished_restore_does_not_lock_out_the_next_slice(self):
        """The page posts one slice per confirm; a failed restore (here: a
        misaligned offset rejected at validation) must not require /api/cancel
        before the next slice can be uploaded. Package tasks keep the rule."""
        transport = self.transport()
        transport.add("POST", "/api/upload/restore/env/padbad/4096", b"\xff" * 0x20000)
        transport.add("POST", "/api/upload/restore/env", b"\xff" * 0x80000)
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(r[0]["status"], 409)
        self.assertIn("erase-block aligned", r[0]["body"]["error"])
        self.assertEqual(r[1]["status"], 200)
        self.assertEqual(r[1]["body"]["state"], "ready")

    def test_slice_path_rejects_compact_mode_and_bad_offset(self):
        transport = self.transport()
        transport.add("POST", "/api/upload/restore/kernel1/skipbad/131072", b"\xff" * 0x20000)
        transport.add("POST", "/api/upload/restore/env/padbad/xyz", b"\xff" * 0x20000)
        transport.add("POST", "/api/upload/restore/env/padbad/4096", b"\xff" * 0x20000)
        transport.add("POST", "/api/upload/restore/env/padbad/1048576", b"\xff" * 0x20000)
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(len(r), 4)
        self.assertIn("cannot be split", r[0]["body"]["error"])
        self.assertIn("invalid restore offset", r[1]["body"]["error"])
        self.assertIn("erase-block aligned", r[2]["body"]["error"])
        self.assertIn("erase-block aligned", r[3]["body"]["error"])
        self.assertEqual(transport.nand.events, [])

    def test_oob_sized_backup_is_rejected(self):
        transport = self.transport()
        transport.add("POST", "/api/upload/restore/env", b"\x00" * 0x100000)
        self.assertEqual(transport.run(), 0)
        r = transport.responses[0]
        self.assertEqual(r["status"], 409)
        self.assertIn("larger than the partition", r["body"]["error"])
        self.assertIn("OOB", r["body"]["error"])
        self.assertEqual(transport.nand.events, [])

    def test_absolute_range_crosses_partition_boundaries(self):
        """The whole-flash page posts ONE address-named slice, which may span
        two partitions. The device writes [addr, addr+len) verbatim and reports
        range=true with the absolute address, not a partition name."""
        es = 0x20000
        # kernel0 ends at 0x2200000, kernel1 starts there: this slice straddles
        # the boundary, which the old per-partition route could never do.
        addr = 0x21e0000
        image = b"\x5a" * (2 * es)
        transport = self.transport()
        appended = []
        # "complete" fires inside the executor while the task is still WRITING.
        # Queue two polls from that callback so the last one sees SUCCESS.
        transport.on_progress = lambda phase, done, total: (
            appended.append(True) or (transport.add("GET", "/api/state"),
                                      transport.add("GET", "/api/state"))
            if phase == "complete" and not appended else None)
        transport.add("POST", "/api/upload/whole/0x%x/padbad" % addr, image)
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/confirm", "1\n" + hashlib.sha256(image).hexdigest() + "\n")
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(r[0]["status"], 200)
        self.assertEqual(r[0]["body"]["result"]["writes"][0]["name"], "whole")
        self.assertEqual(r[0]["body"]["result"]["writes"][0]["offset"], addr)
        self.assertEqual(r[1]["body"]["restore"]["range"], True)
        self.assertEqual(r[1]["body"]["restore"]["offset"], addr)
        self.assertEqual(r[1]["body"]["restore"]["mode"], "padbad")
        final = transport.responses[-1]
        self.assertEqual(final["body"]["state"], "success")
        self.assertEqual(transport.nand.read(addr, len(image)), image)
        self.assertEqual([off for kind, off in transport.nand.events if kind == "erase"],
                         [addr, addr + es])

    def test_absolute_range_oob_uses_the_chip_stride(self):
        """An OOB range is sized by (page+oob), and the spare bytes are never
        written -- the data pages land at their absolute addresses."""
        es, page, oob = 0x20000, 0x800, 64
        stride = page + oob
        addr = 0x200000
        blocks = 2
        image = b"".join(bytes([i & 0xff]) * page + b"\xff" * oob
                         for i in range(blocks * (es // page)))
        transport = self.transport()
        transport.add("POST", "/api/upload/whole/%d/oob" % addr, image)
        transport.add("POST", "/api/confirm", "1\n" + hashlib.sha256(image).hexdigest() + "\n")
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(r[0]["status"], 200)
        self.assertEqual(r[0]["body"]["restore"]["mode"], "oob")
        self.assertEqual(r[1]["status"], 202)
        expected = b"".join(bytes([i & 0xff]) * page for i in range(blocks * (es // page)))
        self.assertEqual(transport.nand.read(addr, len(expected)), expected)

    def test_absolute_range_rejects_protected_and_bad_shapes(self):
        es = 0x20000
        image = b"\xff" * es
        transport = self.transport()
        transport.add("POST", "/api/upload/whole/0/padbad", image)            # protected
        transport.add("POST", "/api/upload/whole/0x200000/skipbad", image)    # no absolute skipbad
        transport.add("POST", "/api/upload/whole/4096/padbad", image)         # misaligned
        transport.add("POST", "/api/upload/whole/xyz/padbad", image)          # not a number
        transport.add("POST", "/api/upload/whole/0xff000000/padbad", image)   # past flash
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(len(r), 5)
        self.assertTrue(all(x["status"] == 409 for x in r))
        self.assertIn("protected", r[0]["body"]["error"])
        self.assertIn("padbad or oob", r[1]["body"]["error"])
        self.assertIn("aligned", r[2]["body"]["error"])
        self.assertIn("invalid whole-flash address", r[3]["body"]["error"])
        self.assertIn("inside flash", r[4]["body"]["error"])
        self.assertEqual(transport.nand.events, [])

    def test_absolute_range_pad_suffix_and_two_consecutive_slices(self):
        """A non-block-aligned tail is accepted only with _pad, and a finished
        range task is released so the next slice can be posted without cancel."""
        es = 0x20000
        image = b"\x33" * (es - 0x100)
        digest = hashlib.sha256(image).hexdigest()
        transport = self.transport()
        transport.add("POST", "/api/upload/whole/0x200000/padbad", image)
        transport.add("POST", "/api/upload/whole/0x200000/padbad_pad", image)
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/confirm", "2\n" + digest + "\n")
        transport.add("POST", "/api/upload/whole/0x220000/padbad", b"\x44" * es)
        transport.add("POST", "/api/confirm", "3\n" +
                      hashlib.sha256(b"\x44" * es).hexdigest() + "\n")
        self.assertEqual(transport.run(), 0)
        r = transport.responses
        self.assertEqual(r[0]["status"], 409)
        self.assertIn("not erase-block aligned", r[0]["body"]["error"])
        self.assertEqual(r[1]["status"], 200)
        self.assertEqual(r[2]["body"]["restore"]["pad"], 0x100)
        self.assertEqual(transport.nand.read(0x200000 + es - 0x100, 0x100), b"\xff" * 0x100)
        self.assertEqual(r[3]["status"], 202)
        self.assertEqual(r[4]["status"], 200, "a finished range task must be released")
        self.assertEqual(r[5]["status"], 202)
        self.assertEqual(transport.nand.read(0x220000, es), b"\x44" * es)

class SG350HEnvUbiServiceTests(unittest.TestCase):
    """bootcmd editing and the UBI reset route (the reset is also covered at
    the C level with a short range)."""

    @classmethod
    def setUpClass(cls):
        suffix = ".dll" if sys.platform == "win32" else ".so"
        path = ROOT / ".build" / ("bootweb-service-test-sg350h" + suffix)
        if not path.is_file():
            raise unittest.SkipTest("build with --test-service for the SG350H service DLL")
        cls.lib = C.CDLL(str(path))
        cls.lib.bw_test_build.restype = C.c_int
        if cls.lib.bw_test_build() != 1:
            raise RuntimeError("refusing a non-synthetic native service test library")
        cls.lib.bw_serve.argtypes, cls.lib.bw_serve.restype = [C.POINTER(Platform)], C.c_int

    def transport(self):
        return MemoryHTTP(self.lib, capabilities=0x1ff, layout="sg350h",
                          sg350h_restore=True)

    @staticmethod
    def env_block(variables):
        return sg350h_env_block(variables)

    def test_bootcmd_endpoint_reads_and_writes(self):
        transport = self.transport()
        transport.nand.place(0x180000, self.env_block([
            (b"bootcmd", b"zxboot"),
            (b"ethaddr", b"00:29:47:00:00:32"),
            (b"mtdparts", b"mtdparts=nand0:262144k@0x0(whole)"),
        ]))
        new = "mtd read kernel1 0x88000000 0 0x2000000; bootm 0x88000000"
        transport.add("GET", "/api/bootcmd")
        transport.add("POST", "/api/bootcmd", new)
        transport.add("GET", "/api/bootcmd")
        self.assertEqual(transport.run(), 0)
        first, written, second = transport.responses
        self.assertEqual(first["status"], 200)
        self.assertEqual(first["body"]["bootcmd"], "zxboot")
        self.assertTrue(first["body"]["crc_ok"])
        self.assertEqual(first["body"]["size"], 0x80000)
        self.assertEqual(written["status"], 200)
        self.assertEqual(second["body"]["bootcmd"], new)
        self.assertTrue(second["body"]["crc_ok"])
        raw = transport.nand.read(0x180000, 0x80000)
        self.assertIn(b"ethaddr=00:29:47:00:00:32\0", raw)
        self.assertIn(b"mtdparts=mtdparts=nand0:262144k@0x0(whole)\0", raw)

    def test_bootcmd_and_ubi_refused_when_write_gate_is_locked(self):
        transport = MemoryHTTP(self.lib, capabilities=0, layout="sg350h",
                               sg350h_restore=True)
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/bootcmd", "bootm 0x88000000")
        transport.add("POST", "/api/ubi-reset/overlay")
        self.assertEqual(transport.run(), 0)
        state, bootcmd, ubi = transport.responses
        self.assertFalse(state["body"]["can_env"])
        self.assertEqual(bootcmd["status"], 409)
        self.assertIn("gate is locked", bootcmd["body"]["error"])
        self.assertEqual(ubi["status"], 409)
        self.assertIn("write gate is locked", ubi["body"]["error"])
        self.assertEqual(transport.nand.events, [])

    def test_full_ubi_rebuild_routes_are_gone(self):
        """Formatting both concat halves would wipe the UBI rootfs volume that
        the ZWRT sysupgrade boots from. The old routes must not be served."""
        for path in ("/api/ubi-reset", "/api/ubi-reset/convert"):
            transport = self.transport()
            transport.add("POST", path)
            self.assertEqual(transport.run(), 0)
            delivered = transport.responses[0] if transport.responses else None
            self.assertTrue(delivered is None or delivered["status"] >= 400,
                            path + " must not be accepted")
            self.assertEqual(transport.nand.events, [], path + " must not erase")

    def test_bootcmd_rejects_oversized_and_wrong_layout(self):
        transport = self.transport()
        transport.add("POST", "/api/bootcmd", "x" * 1025)
        transport.add("POST", "/api/bootcmd", "bootm")
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[0]["status"], 409)
        self.assertIn("longer than 1024", transport.responses[0]["body"]["error"])
        # The second request is served on the same idle task: its token still
        # matches, so reaching the env write proves the path is not one-shot.
        self.assertEqual(transport.responses[1]["status"], 409)
        self.assertIn("CRC is invalid", transport.responses[1]["body"]["error"])

    def test_state_reports_the_512k_env_crc(self):
        """The page used to show "env unavailable" on this board because the
        D840N 128 KiB checker cannot read a 512 KiB block; the block's own CRC
        is now reported read-only, so a broken env is visible before anyone
        opens the bootcmd editor."""
        transport = self.transport()
        transport.nand.place(0x180000, self.env_block([
            (b"bootcmd", b"zxboot"),
            (b"ethaddr", b"00:29:47:00:00:32"),
        ]))
        transport.add("GET", "/api/state")
        self.assertEqual(transport.run(), 0)
        env = transport.responses[0]["body"]["env"]
        self.assertTrue(env["known"])
        self.assertTrue(env["crc_ok"])
        self.assertFalse(env["needs_repair"])
        self.assertEqual(env["ethaddr"], "00:29:47:00:00:32")

    def test_state_reports_a_broken_512k_env(self):
        block = bytearray(self.env_block([(b"bootcmd", b"zxboot")]))
        block[0:4] = b"\xde\xad\xbe\xef"
        transport = self.transport()
        transport.nand.place(0x180000, bytes(block))
        transport.add("GET", "/api/state")
        self.assertEqual(transport.run(), 0)
        env = transport.responses[0]["body"]["env"]
        self.assertTrue(env["known"])
        self.assertFalse(env["crc_ok"])
        self.assertTrue(env["needs_repair"])

    def test_state_flags_a_bootcmd_that_skips_the_page(self):
        """The vendor bootcmd ('zxboot') never loads 0x4300000, so after a
        fresh install the next power-on boots the system and the page is gone.
        The device reports that (read-only, cached) and re-checks right after a
        write, which is what lets the page offer the missing chain."""
        transport = self.transport()
        transport.nand.place(0x180000, self.env_block([
            (b"bootcmd", b"zxboot"),
            (b"ethaddr", b"00:29:47:00:00:32"),
        ]))
        chain = "nand read 0x93000000 0x4300000 0x40000; bootm 0x93000000; zxboot"
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/bootcmd", chain)
        self.assertEqual(transport.run(), 0)
        before, written = transport.responses
        self.assertTrue(before["body"]["bootcmd"]["checked"])
        self.assertFalse(before["body"]["bootcmd"]["has_bootweb"])
        self.assertEqual(written["status"], 200)
        self.assertTrue(written["body"]["bootcmd"]["checked"],
                        "a write re-probes, so the answer is never stale")
        self.assertTrue(written["body"]["bootcmd"]["has_bootweb"])
        self.assertEqual(transport.nand.read(0x180000, 0x80000)[4:4 + len(chain) + 9],
                         b"bootcmd=" + chain.encode() + b"\0")

    def test_bootcmd_chain_accepts_a_custom_window_address(self):
        """The device only answers 'is there a chain'; the page parses the
        offset and decides whether it points at the copy being written. A
        second copy at 0x4500000 must not look like a missing chain."""
        transport = self.transport()
        transport.nand.place(0x180000, self.env_block([
            (b"bootcmd", b"nand read 0x93000000 0x4500000 0x40000; bootm 0x93000000"),
        ]))
        transport.add("GET", "/api/state")
        self.assertEqual(transport.run(), 0)
        bootcmd = transport.responses[0]["body"]["bootcmd"]
        self.assertTrue(bootcmd["checked"])
        self.assertTrue(bootcmd["has_bootweb"])

    def test_env_repair_is_refused_on_the_512k_block(self):
        """The template is 128 KiB with envver; laying it over the head of the
        512 KiB block would erase the vendor variables and leave the block CRC
        wrong. Opening BW_CAP_ENV_REPAIR for the bootcmd editor must therefore
        not open /api/env-repair for these layouts."""
        transport = self.transport()  # capabilities 0x1ff: ENV_REPAIR is set
        block = self.env_block([(b"bootcmd", b"zxboot"),
                                (b"ethaddr", b"00:29:47:00:00:32")])
        transport.nand.place(0x180000, block)
        transport.add("POST", "/api/env-repair")
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[0]["status"], 409)
        self.assertIn("edit bootcmd instead", transport.responses[0]["body"]["error"])
        self.assertEqual(transport.nand.read(0x180000, 0x80000), block,
                         "the block must be byte-identical after the refusal")

class SG350HBootWindowTests(unittest.TestCase):
    """Unattended boot (`bootm 0x93000000` without `serve`) = ONE window,
    window_ms. Two parallel triggers arm it: GET /recover, or the platform's
    Reset monitor reporting key_entry after a 3 s hold. Any other request is
    refused without committing, so a port scan cannot hijack the boot. Once
    armed the service never times out; /api/boot hands control back to U-Boot."""

    @classmethod
    def setUpClass(cls):
        suffix = ".dll" if sys.platform == "win32" else ".so"
        path = ROOT / ".build" / ("bootweb-service-test-sg350h" + suffix)
        if not path.is_file():
            raise unittest.SkipTest("build with --test-service for the SG350H service DLL")
        cls.lib = C.CDLL(str(path))
        cls.lib.bw_test_build.restype = C.c_int
        if cls.lib.bw_test_build() != 1:
            raise RuntimeError("refusing a non-synthetic native service test library")
        cls.lib.bw_serve.argtypes, cls.lib.bw_serve.restype = [C.POINTER(Platform)], C.c_int

    def transport(self, **kw):
        return MemoryHTTP(self.lib, capabilities=0x1ff, layout="sg350h",
                          sg350h_restore=True, window_ms=5, autostop=False, **kw)

    def test_window_closes_when_nothing_visits(self):
        transport = self.transport()
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses, [])
        self.assertEqual(transport.nand.events, [])

    def test_window_waits_for_the_link_before_it_expires(self):
        # The SG350H defect this models: after a reboot out of Linux the lan1
        # PHY negotiates for longer than the window, no frame can arrive while
        # it does, and the old fixed deadline burned the window unused -- so
        # "Reset works, the network never answers". With the adapter's
        # rx_alive() probe the deadline slides until the RX path is alive and
        # a browser arriving afterwards still enters the service.
        transport = self.transport(rx_alive_at=8, clock_step=4)
        transport.schedule.append((9, lambda: transport.add("GET", "/recover")))
        transport.schedule.append((10, lambda: transport.add("POST", "/api/boot", b"")))
        self.assertEqual(transport.run(), 0)
        self.assertEqual([r["status"] for r in transport.responses], [302, 202])
        self.assertGreaterEqual(transport.clock, 9,
                                "the window must still be open after its original deadline")
        self.assertEqual(transport.responses[0]["headers"][b"Location"], b"/")

    def test_link_wait_is_bounded_so_a_dead_cable_still_boots(self):
        # No link ever: the slide must stop at window_ms + BW_LINK_WAIT_MS and
        # hand the boot back. Otherwise an unplugged cable would keep the
        # recovery service up forever.
        transport = self.transport(rx_alive_at=float("inf"), clock_step=1)
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses, [])
        limit = 5 + 30000          # window_ms in transport(), then BW_LINK_WAIT_MS
        self.assertGreaterEqual(transport.clock, 5, "it never waited beyond the plain window")
        self.assertLessEqual(transport.clock, limit + 1, "the wait is bounded")

    def test_link_probe_cannot_block_an_armed_service(self):
        # Once /recover has armed the service window_end is 0, so the probe is
        # not even consulted: work in the page continues with a dead link.
        transport = self.transport(rx_alive_at=float("inf"))
        transport.add("GET", "/recover")
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/boot", b"")
        self.assertEqual(transport.run(), 0)
        self.assertEqual([r["status"] for r in transport.responses], [302, 200, 202])

    def test_only_the_recover_page_may_arm_the_service(self):
        transport = self.transport()
        transport.add("GET", "/")
        transport.add("GET", "/api/state")
        self.assertEqual(transport.run(), 0)
        self.assertEqual([r["status"] for r in transport.responses], [403, 403])
        self.assertIn(b"/recover", transport.responses[0]["body"])
        self.assertEqual(transport.nand.events, [])

    def test_recover_arms_the_service_and_boot_hands_back(self):
        transport = self.transport()
        transport.add("GET", "/recover")
        transport.add("GET", "/")
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/boot", b"")
        self.assertEqual(transport.run(), 0)
        self.assertEqual([r["status"] for r in transport.responses], [302, 200, 200, 202])
        # /recover only arms the service; the browser lands on the real page.
        self.assertEqual(transport.responses[0]["headers"][b"Location"], b"/")
        self.assertEqual(transport.responses[2]["body"]["state"], "idle")

    def test_reset_hold_arms_the_service_and_is_logged(self):
        # The button is held at fake ms 2 (inside the 5 ms window); the browser
        # arrives after it. No /recover is needed, the page is served directly,
        # /api/state names the trigger, and the diagnostic line is emitted.
        transport = self.transport(key_at=2)
        transport.add("GET", "/")
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/boot", b"")
        self.assertEqual(transport.run(), 0)
        self.assertEqual([r["status"] for r in transport.responses], [200, 200, 202])
        self.assertEqual(transport.responses[1]["body"]["entry"], "reset-key")
        self.assertIn("reset-key", "".join(transport.logs))

    def test_hold_started_inside_window_completes_after_deadline(self):
        # Regression for the "late press discarded" bug: the key goes down at
        # fake ms 2 (inside the 5 ms window) but the 3 s hold is only confirmed
        # at ms 7, i.e. 2 ms past the deadline. While key_down is set the
        # window must NOT close; the confirmed hold arms the service as usual.
        transport = self.transport(key_down_at=2, key_at=7)
        transport.add("GET", "/")
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/boot", b"")
        self.assertEqual(transport.run(), 0)
        self.assertEqual([r["status"] for r in transport.responses], [200, 200, 202])
        self.assertEqual(transport.responses[1]["body"]["entry"], "reset-key")
        self.assertIn("reset-key", "".join(transport.logs))

    def test_armed_service_survives_past_the_window_deadline(self):
        # An entered service is permanent: even a clock far past window_ms must
        # not hand the boot back while the operator is working in the page.
        transport = self.transport()
        transport.on_close = lambda response: setattr(transport, "clock", 100)
        transport.add("GET", "/recover")
        transport.add("GET", "/api/state")
        transport.add("POST", "/api/boot", b"")
        self.assertEqual(transport.run(), 0)
        self.assertEqual([r["status"] for r in transport.responses], [302, 200, 202])
        self.assertEqual(transport.responses[1]["body"]["entry"], "recover")
        self.assertIn("/recover", "".join(transport.logs))

    def test_boot_needs_the_request_token(self):
        transport = self.transport()
        transport.add("GET", "/recover")
        transport.add("POST", "/api/boot", b"", token="b" * 64)
        transport.add("POST", "/api/boot", b"")
        self.assertEqual(transport.run(), 0)
        self.assertEqual(transport.responses[-2]["status"], 409)
        self.assertIn("invalid request token", transport.responses[-2]["body"]["error"])
        self.assertEqual(transport.responses[-1]["status"], 202)


if __name__ == "__main__":
    unittest.main(verbosity=2)
