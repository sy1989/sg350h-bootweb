"""ctypes transport ABI for in-memory tests. No hardware adapter is provided."""
import ctypes as C
from .core import Port

INIT = C.CFUNCTYPE(C.c_int, C.c_void_p)
NOW = C.CFUNCTYPE(C.c_uint64, C.c_void_p)
POLL = C.CFUNCTYPE(None, C.c_void_p)
LISTEN = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_uint32, C.c_uint16)
ACCEPT = C.CFUNCTYPE(C.c_int, C.c_void_p)
RECV = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_int, C.c_void_p, C.c_size_t, C.c_uint32)
SEND = C.CFUNCTYPE(C.c_int, C.c_void_p, C.c_int, C.c_void_p, C.c_size_t)
CLOSE = C.CFUNCTYPE(None, C.c_void_p, C.c_int)
SERIAL_LOG = C.CFUNCTYPE(C.c_size_t, C.c_void_p, C.c_size_t)
LOG = C.CFUNCTYPE(None, C.c_char_p)


class Platform(C.Structure):
    # Field order MUST match struct bw_platform in include/platform.h: the
    # in-memory transport passes the first callbacks positionally, and a
    # missing key_entry here used to shift serial_log onto a uint32 value.
    _fields_ = [("nand", Port), ("context", C.c_void_p), ("upload", C.c_void_p),
                ("upload_capacity", C.c_size_t), ("scratch", C.c_void_p), ("scratch_capacity", C.c_size_t),
                ("token", C.c_char * 65), ("layout", C.c_uint32), ("listen", LISTEN),
                ("accept", ACCEPT), ("recv", RECV), ("send", SEND), ("close", CLOSE),
                ("poll", POLL), ("milliseconds", NOW), ("reboot", INIT), ("stop_requested", INIT),
                ("window_ms", C.c_uint32), ("key_entry", C.c_uint32),
                ("serial_log", SERIAL_LOG), ("log", LOG), ("ram_boot", C.c_void_p),
                ("key_down", C.c_uint32), ("rx_alive", INIT)]
