"""ctypes binding to the SAME freestanding C validator/flash engine.

No writable device/file backend is exposed. The test DLL has a separate name,
fingerprint and mandatory build-mode check; it cannot be mistaken for production.
"""
import ctypes as C
from pathlib import Path
import sys
import threading

ROOT = Path(__file__).resolve().parents[1]
LAYOUTS = {"d840n-ubi": 0, "f7005": 1, "sg350h": 2, "sg350h-stock": 3}
STATES = ("idle", "receiving", "validating", "ready", "queued", "writing", "success", "failed", "cancelled")
MAX_UPLOAD = 0x0FA10000


class ValidationError(ValueError):
    pass


class Span(C.Structure):
    _fields_ = [("offset", C.c_uint32), ("capacity", C.c_uint32),
                ("data_offset", C.c_uint64), ("length", C.c_uint64),
                ("name", C.c_char * 16), ("sha256", C.c_char * 65)]


class Result(C.Structure):
    _fields_ = [("kind", C.c_uint32), ("layout", C.c_uint32), ("count", C.c_uint32),
                ("package_bytes", C.c_uint64), ("package_sha256", C.c_char * 65), ("writes", Span * 3),
                ("root_generated", C.c_uint32), ("reserved0", C.c_uint32),
                ("root_source_offset", C.c_uint64), ("root_source_length", C.c_uint64),
                ("restore_mode", C.c_uint32), ("restore_skipped", C.c_uint32),
                ("restore_bad", C.c_uint32),
                ("restore_oob", C.c_uint32), ("restore_offset", C.c_uint32),
                ("restore_truncated", C.c_uint32), ("restore_truncated_ff", C.c_uint32),
                ("restore_pad", C.c_uint32), ("restore_range", C.c_uint32)]

    def report(self):
        return {"kind": "system" if self.kind == 1 else "uboot", "layout": list(LAYOUTS)[self.layout],
                "bytes": self.package_bytes, "sha256": self.package_sha256.decode(),
                "writes": [{"name": s.name.decode(), "offset": f"0x{s.offset:08x}",
                            "capacity": s.capacity, "length": s.length, "sha256": s.sha256.decode()}
                           for s in self.writes[:self.count]],
                "authenticity_verified": False, "hardware_verified": False,
                "flashable_release": False}


class Range(C.Structure):
    _fields_ = [("offset", C.c_uint32), ("size", C.c_uint32)]


class Task(C.Structure):
    _fields_ = [("state", C.c_uint32), ("layout", C.c_uint32),
                ("restore", C.c_uint32), ("restore_mode", C.c_uint32),
                ("restore_offset", C.c_uint32), ("restore_chunked", C.c_uint32),
                ("restore_pad_tail", C.c_uint32), ("restore_layout", C.c_uint32),
                ("restore_range", C.c_uint32),
                ("install_flags", C.c_uint32),
                ("chip_oob", C.c_uint32), ("partition", C.c_char * 16),
                ("id", C.c_uint64),
                ("expected", C.c_size_t), ("received", C.c_size_t), ("capacity", C.c_size_t),
                ("buffer", C.c_void_p), ("token", C.c_char * 65), ("base", C.c_char * 65),
                ("error", C.c_char * 192), ("result", Result)]


class Request(C.Structure):
    _fields_ = [("method", C.c_char * 8), ("path", C.c_char * 96),
                ("token", C.c_char * 65), ("host", C.c_char * 64),
                ("origin", C.c_char * 96), ("length", C.c_uint64)]


class Partition(C.Structure):
    _fields_ = [("name", C.c_char_p), ("offset", C.c_uint32),
                ("size", C.c_uint32), ("flags", C.c_uint32)]


class EnvStatus(C.Structure):
    _fields_ = [("crc_ok", C.c_uint32), ("version_ok", C.c_uint32),
                ("needs_repair", C.c_uint32), ("crc_stored", C.c_uint32),
                ("crc_calc", C.c_uint32), ("ethaddr", C.c_char * 18)]


BAD = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_uint32)
READ = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_uint32, C.c_void_p, C.c_size_t)
ERASE = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_uint32)
WRITE = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_uint32, C.c_void_p)
VERIFY_BOOT = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_void_p, C.c_size_t)
WATCH = C.CFUNCTYPE(None, C.c_void_p)
PROGRESS = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, C.c_uint32, C.c_uint32)


class Port(C.Structure):
    _fields_ = [("context", C.c_void_p), ("capabilities", C.c_uint32),
                ("is_bad", BAD), ("read", READ), ("erase", ERASE),
                ("write_page", WRITE), ("verify_boot", VERIFY_BOOT),
                ("watchdog", WATCH), ("progress", PROGRESS),
                ("oob_bytes", C.c_uint32)]


class Core:
    def __init__(self, *, testing=False):
        suffix = ".dll" if sys.platform == "win32" else ".so"
        path = ROOT / ".build" / (("bootweb-test" if testing else "bootweb") + suffix)
        if not path.is_file():
            raise RuntimeError("build the C core first: python bootweb/tools/build.py --host-only --test-core")
        self.lib = C.CDLL(str(path))
        self.lib.bw_layout_base.restype = C.c_char_p
        self.lib.bw_layout_base.argtypes = [C.c_uint32]
        self.bases = {name: (self.lib.bw_layout_base(index) or b"").decode()
                      for name, index in LAYOUTS.items()}
        if bool(self.lib.bw_test_build()) != testing:
            raise RuntimeError("refusing mismatched test/production C library")
        self.lock = threading.RLock()
        signatures = {
            "bw_sha256": ([C.c_void_p, C.c_size_t, C.c_void_p], None),
            "bw_crc32": ([C.c_void_p, C.c_size_t], C.c_uint32),
            "bw_validate": ([C.c_void_p, C.c_size_t, C.c_char_p, C.c_uint32, C.POINTER(Result), C.c_void_p], C.c_int),
            "bw_execute": ([C.c_void_p, C.c_size_t, C.c_char_p, C.c_uint32, C.POINTER(Port), C.c_void_p, C.c_size_t, C.c_void_p, C.c_size_t, C.c_void_p], C.c_int),
            "bw_execute_ex": ([C.c_void_p, C.c_size_t, C.c_char_p, C.c_uint32, C.c_uint32, C.POINTER(Port), C.c_void_p, C.c_size_t, C.c_void_p, C.c_size_t, C.c_void_p], C.c_int),
            "bw_sg350h_clear_overlay": ([C.POINTER(Port), C.c_void_p, C.c_size_t, C.c_void_p, C.c_void_p], C.c_int),
            "bw_restore_validate": ([C.c_void_p, C.c_size_t, C.c_uint32, C.c_char_p, C.c_uint32,
                                     C.c_uint32, C.c_int, C.c_int, C.c_uint32,
                                     C.POINTER(Result), C.c_void_p], C.c_int),
            "bw_restore_validate_range": ([C.c_void_p, C.c_size_t, C.c_uint32, C.c_uint32,
                                           C.c_uint32, C.c_int, C.c_uint32,
                                           C.POINTER(Result), C.c_void_p], C.c_int),
            "bw_span_writable": ([C.c_uint32, C.c_uint32, C.c_uint32], C.c_int),
            "bw_protected_ranges": ([C.c_uint32, C.c_void_p, C.c_uint], C.c_uint),
            "bw_task_release": ([C.POINTER(Task)], C.c_int),
            "bw_restore_execute": ([C.c_void_p, C.c_size_t, C.c_uint32, C.POINTER(Result), C.POINTER(Port), C.c_void_p, C.c_size_t, C.c_void_p], C.c_int),
            "bw_partitions": ([C.c_uint32, C.POINTER(C.c_uint)], C.POINTER(Partition)),
            "bw_env_check": ([C.POINTER(Port), C.c_void_p, C.c_size_t, C.POINTER(EnvStatus), C.c_void_p], C.c_int),
            "bw_env_check_at": ([C.POINTER(Port), C.c_uint32, C.c_void_p, C.c_size_t, C.POINTER(EnvStatus), C.c_int, C.c_void_p], C.c_int),
            "bw_env_repair": ([C.POINTER(Port), C.c_char_p, C.c_void_p, C.c_size_t, C.c_void_p], C.c_int),
            "bw_env_check_block": ([C.POINTER(Port), C.c_uint32, C.c_uint32, C.c_void_p, C.c_size_t, C.POINTER(EnvStatus), C.c_void_p], C.c_int),
            "bw_env_get": ([C.POINTER(Port), C.c_uint32, C.c_uint32, C.c_char_p, C.c_void_p, C.c_size_t, C.c_void_p, C.c_size_t, C.c_void_p], C.c_int),
            "bw_env_set": ([C.POINTER(Port), C.c_uint32, C.c_uint32, C.c_char_p, C.c_char_p, C.c_void_p, C.c_size_t, C.c_void_p], C.c_int),
            "bw_ubi_reset": ([C.POINTER(Port), C.c_void_p, C.c_void_p, C.c_size_t, C.c_void_p], C.c_int),
            "bw_ubi_format_range": ([C.POINTER(Port), C.c_uint32, C.c_uint32, C.c_uint32, C.c_int, C.c_void_p, C.c_size_t, C.c_void_p, C.c_uint32, C.c_void_p, C.c_void_p], C.c_int),
            "bw_task_init": ([C.POINTER(Task), C.c_void_p, C.c_size_t, C.c_char_p, C.c_uint32, C.c_char_p], C.c_int),
            "bw_task_begin": ([C.POINTER(Task), C.c_size_t, C.c_uint64], C.c_int),
            "bw_task_feed": ([C.POINTER(Task), C.c_void_p, C.c_size_t], C.c_int),
            "bw_task_finish": ([C.POINTER(Task)], C.c_int),
            "bw_task_confirm": ([C.POINTER(Task), C.c_uint64, C.c_char_p, C.c_char_p], C.c_int),
            "bw_task_cancel": ([C.POINTER(Task), C.c_char_p], C.c_int),
            "bw_task_run": ([C.POINTER(Task), C.POINTER(Port), C.c_void_p, C.c_size_t], C.c_int),
            "bw_http_parse": ([C.c_void_p, C.c_size_t, C.POINTER(Request), C.c_void_p], C.c_int),
        }
        for name, (args, result) in signatures.items():
            fn = getattr(self.lib, name)
            fn.argtypes, fn.restype = args, result

    def base_for(self, layout="d840n-ubi"):
        return self.bases[layout]

    def validate(self, data, *, base=None, layout="d840n-ubi"):
        if not 1536 <= len(data) <= MAX_UPLOAD:
            raise ValidationError("upload length outside fixed limits")
        result, error = Result(), C.create_string_buffer(192)
        if base is None:
            base = self.base_for(layout)
            if not base:
                raise ValidationError("layout has no configured base fingerprint")
        with self.lock:
            rc = self.lib.bw_validate(data, len(data), base.encode(),
                                      LAYOUTS[layout], C.byref(result), error)
        if rc:
            raise ValidationError(error.value.decode())
        return result

    def parse_http(self, header):
        request, error = Request(), C.create_string_buffer(192)
        if self.lib.bw_http_parse(header, len(header), C.byref(request), error):
            raise ValidationError(error.value.decode())
        return request

    def partitions(self, layout="sg350h-stock"):
        count = C.c_uint(0)
        with self.lock:
            ptr = self.lib.bw_partitions(LAYOUTS[layout], C.byref(count))
        if not ptr:
            return []
        return [{"name": ptr[i].name.decode(), "offset": ptr[i].offset,
                 "size": ptr[i].size, "raw": bool(ptr[i].flags & 1),
                 "writable": bool(self.lib.bw_span_writable(LAYOUTS[layout], ptr[i].offset,
                                                            ptr[i].size)),
                 "protected": self.protected_ranges(layout, ptr[i].offset, ptr[i].size)}
                for i in range(count.value)]

    def protected_ranges(self, layout="sg350h-stock", offset=0, size=0x10000000):
        buf = (Range * 8)()
        with self.lock:
            n = self.lib.bw_protected_ranges(LAYOUTS[layout], C.byref(buf), 8)
        out = []
        for i in range(min(n, 8)):
            a, b = buf[i].offset, buf[i].offset + buf[i].size
            if b <= offset or a >= offset + size:
                continue
            a, b = max(a, offset), min(b, offset + size)
            out.append({"offset": a - offset, "size": b - a})
        return out

    def env_check_block(self, offset=0x180000, size=0x80000, *, port=None):
        """CRC verdict for an SG350H-style block (512 KiB, no envver)."""
        status, error = EnvStatus(), C.create_string_buffer(192)
        scratch = C.create_string_buffer(0x10000)
        rc = self.lib.bw_env_check_block(C.byref(port), offset, size, scratch,
                                         len(scratch), C.byref(status), error)
        if rc:
            raise ValidationError(error.value.decode() or "env check failed")
        return status

    def env_get(self, key, offset=0x180000, size=0x80000, *, port=None):
        out, error = C.create_string_buffer(1025), C.create_string_buffer(192)
        scratch = C.create_string_buffer(0x10000)
        rc = self.lib.bw_env_get(C.byref(port), offset, size, key.encode(), out,
                                 len(out), scratch, len(scratch), error)
        if rc:
            raise ValidationError(error.value.decode() or "env get failed")
        return out.value.decode()

    def env_set(self, key, value, offset=0x180000, size=0x80000, *, port=None):
        work, error = C.create_string_buffer(0x20000), C.create_string_buffer(192)
        rc = self.lib.bw_env_set(C.byref(port), offset, size, key.encode(),
                                 value.encode(), work, len(work), error)
        if rc:
            raise ValidationError(error.value.decode() or "env set failed")
        return work

    def env_replace(self, text, offset=0x180000, size=0x80000, *, port=None):
        body = text.encode() if isinstance(text, str) else text
        work, error = C.create_string_buffer(0x20000), C.create_string_buffer(192)
        rc = self.lib.bw_env_replace_block(C.byref(port), offset, size, body,
                                          len(body), work, len(work), error)
        if rc:
            raise ValidationError(error.value.decode() or "env replace failed")
        return work

    def ubi_format_range(self, offset, size, *, seq=0x12345678, layout=True, port=None):
        work, error = C.create_string_buffer(0x20000), C.create_string_buffer(192)
        done, skipped = C.c_uint32(0), C.c_uint32(0)
        rc = self.lib.bw_ubi_format_range(C.byref(port), offset, size, seq,
                                          1 if layout else 0, work, len(work),
                                          C.byref(done), size // 0x20000,
                                          C.byref(skipped), error)
        if rc:
            raise ValidationError(error.value.decode() or "ubi format failed")
        return {"done": done.value, "skipped": skipped.value, "work": work}

    def ubi_reset(self, *, port=None):
        work, error = C.create_string_buffer(0x20000), C.create_string_buffer(192)
        skipped = C.c_uint32(0)
        rc = self.lib.bw_ubi_reset(C.byref(port), C.byref(skipped), work,
                                   len(work), error)
        if rc:
            raise ValidationError(error.value.decode() or "ubi reset failed")
        return skipped.value

    def restore_validate(self, data, *, partition, layout="sg350h-stock", mode=0,
                         offset=0, chunked=None, pad_tail=False, oob_bytes=0):
        """mode: 0=auto, 1=padbad, 2=skipbad, 3=oob (BW_RESTORE_* in bootweb.h).

        offset/chunked describe one slice of a whole-flash dump; chunked
        defaults to "the caller named an offset". pad_tail accepts an image
        that ends part-way into an erase block (the tail block reads back
        0xFF). oob_bytes is the chip's spare size (0 = unknown, probe 64/128)."""
        result, error = Result(), C.create_string_buffer(192)
        if chunked is None:
            chunked = offset != 0
        with self.lock:
            rc = self.lib.bw_restore_validate(data, len(data), LAYOUTS[layout],
                                              partition.encode(), mode, offset,
                                              1 if chunked else 0,
                                              1 if pad_tail else 0, oob_bytes,
                                              C.byref(result), error)
        if rc:
            raise ValidationError(error.value.decode())
        return result


def read_package(path):
    with Path(path).open("rb") as source:
        size = source.seek(0, 2)
        if not 1536 <= size <= MAX_UPLOAD:
            raise ValidationError("upload length outside fixed limits")
        source.seek(0)
        data = source.read(MAX_UPLOAD + 1)
    if len(data) != size:
        raise ValidationError("package changed while reading")
    return data
