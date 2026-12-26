"""Optional disk-intensive MPI ZIP64 check using a sparse input above 4 GiB."""
import ctypes as ct
import hashlib
import msvcrt
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

launcher, count_flag, worker, temp_dir = sys.argv[1:]
length = (1 << 32) + 4096

def digest(stream):
    value = hashlib.sha256()
    while block := stream.read(1024 * 1024):
        value.update(block)
    return value.digest()

with tempfile.TemporaryDirectory(prefix="paraseal-mpi-large-", dir=temp_dir) as temp:
    root = Path(temp)
    source = root / "large.bin"
    with source.open("wb") as stream:
        ioctl = ct.WinDLL("kernel32", use_last_error=True).DeviceIoControl
        ioctl.argtypes = [ct.c_void_p, ct.c_uint32, ct.c_void_p, ct.c_uint32,
                          ct.c_void_p, ct.c_uint32, ct.POINTER(ct.c_uint32), ct.c_void_p]
        ioctl.restype = ct.c_int
        returned = ct.c_uint32()
        assert ioctl(msvcrt.get_osfhandle(stream.fileno()), 0x900C4, None, 0, None, 0, ct.byref(returned), None), ct.get_last_error()
        stream.truncate(length)
        stream.seek(length - 16)
        stream.write(b"PARASEAL-MPI-ZIP")
    with source.open("rb") as stream:
        expected = digest(stream)
    print("Created sparse 4 GiB MPI input and calculated its digest.", flush=True)
    output = root / "distributed.zip"
    result = subprocess.run([launcher, count_flag, "3", worker, str(source.resolve()), str(output.resolve())],
                            capture_output=True, text=True, timeout=600)
    assert result.returncode == 0, (result.stdout, result.stderr)
    with zipfile.ZipFile(output) as archive:
        assert archive.infolist()[0].file_size == length
        with archive.open(source.name) as stream:
            assert digest(stream) == expected
    print("Three-rank MPI ZIP64 output passed a full SHA-256 comparison.", flush=True)
