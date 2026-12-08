"""service-ple-connector: the engine-independent part of the service-ple connectors.

Ships the client library `libserviceple.so` (C ABI) and its header, and loads the library with ctypes for Python engines.
Engine adapters (`pip install "service-ple-connector[vllm]"`) depend on this package; C/C++ engines link the library directly:
`library_path()` and `include_dir()` give the paths. `SERVICE_PLE_LIB` overrides the library location.
"""
import ctypes
import os
from importlib import metadata

try:
    __version__ = metadata.version("service-ple-connector")
except metadata.PackageNotFoundError:  # used from a source tree
    __version__ = "0+unknown"

_DIR = os.path.dirname(os.path.abspath(__file__))
_LIB = None


def library_path():
    """Path of libserviceple.so: SERVICE_PLE_LIB, or the copy inside this package."""
    return os.environ.get("SERVICE_PLE_LIB") or os.path.join(_DIR, "libserviceple.so")


def include_dir():
    """Directory with serviceple.h, for engines that link the library from C or C++."""
    return os.path.join(_DIR, "include")


def load():
    """The library loaded with ctypes, with the argument and return types of the C ABI set (loaded once per process)."""
    global _LIB
    if _LIB is None:
        lib = ctypes.CDLL(library_path())
        p, u64, i64, i32 = ctypes.c_void_p, ctypes.c_uint64, ctypes.c_int64, ctypes.c_int
        lib.sple_abrir.restype = p
        lib.sple_abrir.argtypes = [ctypes.c_char_p, ctypes.c_char_p, i32]
        lib.sple_cerrar.restype = None
        lib.sple_cerrar.argtypes = [p]
        lib.sple_info.argtypes = [p] + [p] * 4
        lib.sple_filas.argtypes = [p, p, u64, i64, i64, p, ctypes.c_char_p, i32]
        lib.sple_encolar.argtypes = [p, p, p, u64, i64, i64, p, i32, ctypes.c_char_p, i32]
        lib.sple_errores.restype = u64
        lib.sple_errores.argtypes = [ctypes.c_char_p, i32]
        _LIB = lib
    return _LIB


class Connection:
    """A connection to a proxy or a server ("unix:/run/service-ple/proxy.sock;HOST:18460"), with the table geometry."""

    def __init__(self, address):
        lib, err = load(), ctypes.create_string_buffer(512)
        self._h = lib.sple_abrir(address.encode(), err, len(err))
        if not self._h:
            raise RuntimeError(f"service-ple: {err.value.decode(errors='replace')}")
        rows, row_bytes, scale, fingerprint = ctypes.c_uint64(), ctypes.c_uint32(), ctypes.c_uint16(), ctypes.c_uint64()
        lib.sple_info(self._h, ctypes.byref(rows), ctypes.byref(row_bytes), ctypes.byref(scale), ctypes.byref(fingerprint))
        self.rows, self.row_bytes = rows.value, row_bytes.value
        self.scale_bf16, self.fingerprint = scale.value, fingerprint.value

    @property
    def handle(self):
        return self._h

    def close(self):
        """Only when no queued work or captured CUDA graph still uses the connection."""
        if self._h:
            load().sple_cerrar(self._h)
            self._h = None
