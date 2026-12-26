"""Optional disk-intensive ZIP64 boundary round trips using a sparse 4 GiB input."""
import ctypes as ct
import hashlib
import msvcrt
import os
from pathlib import Path
import sys
import tempfile
import zipfile

library = ct.CDLL(str(Path(sys.argv[1]).resolve()))
progress = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
archive = library.ps_archive_file_with_provider
archive.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, progress, ct.c_void_p]
secure = library.ps_secure_archive_file
secure.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, ct.c_char_p, ct.c_uint32, progress, ct.c_void_p]
stage = ct.CFUNCTYPE(None, ct.c_int, ct.c_void_p)
psk_v1 = library.ps_observed_psk_v1
psk_v1.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, ct.c_char_p, ct.c_uint32, progress, stage, ct.c_void_p]
use_v1 = len(sys.argv) > 3 and sys.argv[3] == "--psk-v1"
SIZE = (1 << 32) + 4096
password = b"zip64 boundary check"

def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        while block := stream.read(1024 * 1024):
            result.update(block)
    return result.digest()

with tempfile.TemporaryDirectory(prefix="paraseal-large-", dir=sys.argv[2]) as temp:
    root = Path(temp)
    source = root / "large.bin"
    with source.open("wb") as stream:
        kernel = ct.WinDLL("kernel32", use_last_error=True)
        ioctl = kernel.DeviceIoControl
        ioctl.argtypes = [ct.c_void_p, ct.c_uint32, ct.c_void_p, ct.c_uint32,
                          ct.c_void_p, ct.c_uint32, ct.POINTER(ct.c_uint32), ct.c_void_p]
        ioctl.restype = ct.c_int
        returned = ct.c_uint32()
        assert ioctl(msvcrt.get_osfhandle(stream.fileno()), 0x900C4, None, 0, None, 0, ct.byref(returned), None), ct.get_last_error()
        stream.truncate(SIZE)
        stream.seek(SIZE - 16)
        stream.write(b"PARASEAL-ZIP64!!")
    original_hash = digest(source)
    print("Created sparse ZIP64 input and calculated its digest.", flush=True)
    cb = progress(lambda *_: 0)
    path = lambda value: os.fsencode(value)
    packed, restored = root / "large.zip", root / "restored.bin"
    if not use_v1:
        assert archive(1, 0, path(source), path(packed), cb, None) == 0
        with zipfile.ZipFile(packed) as check:
            assert check.infolist()[0].file_size == SIZE
        assert archive(2, 0, path(packed), path(restored), cb, None) == 0
        assert restored.is_file() and restored.stat().st_size == SIZE and digest(restored) == original_hash
        restored.unlink()
        print("ZIP64 compression and restoration passed.", flush=True)
    sealed = root / "sealed.psk"
    if use_v1:
        events = stage(lambda *_: None)
        assert psk_v1(3, 6, path(source), path(sealed), password, len(password), cb, events, None) == 0
        with sealed.open("rb") as stream:
            assert stream.read(8) == b"PSK\0\r\n\x1a\n"
        assert psk_v1(4, 6, path(sealed), path(restored), password, len(password), cb, events, None) == 0
    else:
        assert secure(3, 0, path(source), path(sealed), password, len(password), cb, None) == 0
        assert secure(4, 0, path(sealed), path(restored), password, len(password), cb, None) == 0
    assert restored.is_file() and restored.stat().st_size == SIZE and digest(restored) == original_hash
    print("ZIP64 encryption and authenticated restoration passed.", flush=True)
