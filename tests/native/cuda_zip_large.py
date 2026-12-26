"""Optional disk/time-intensive GPU ZIP64 round trip above 4 GiB (Windows)."""
import ctypes as ct
import hashlib
import msvcrt
from pathlib import Path
import sys
import tempfile
import zipfile

library, temp_dir = sys.argv[1:]
lib = ct.CDLL(str(Path(library).resolve()))
lib.ps_cuda_deflate_completed_chunks.restype = ct.c_uint64
lib.ps_cuda_inflate_completed_chunks.restype = ct.c_uint64
callback = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
run = lib.ps_archive_file_with_provider
run.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, callback, ct.c_void_p]
run.restype = ct.c_int
length = (1 << 32) + 4096

def digest(stream):
    value = hashlib.sha256()
    while block := stream.read(1024 * 1024): value.update(block)
    return value.digest()

with tempfile.TemporaryDirectory(prefix='paraseal-gpu-large-', dir=temp_dir) as temp:
    root = Path(temp)
    source, output = root / 'large.bin', root / 'large.zip'
    with source.open('wb') as stream:
        ioctl = ct.WinDLL('kernel32', use_last_error=True).DeviceIoControl
        ioctl.argtypes = [ct.c_void_p, ct.c_uint32, ct.c_void_p, ct.c_uint32,
                          ct.c_void_p, ct.c_uint32, ct.POINTER(ct.c_uint32), ct.c_void_p]
        ioctl.restype = ct.c_int
        returned = ct.c_uint32()
        assert ioctl(msvcrt.get_osfhandle(stream.fileno()), 0x900C4, None, 0, None, 0, ct.byref(returned), None), ct.get_last_error()
        stream.truncate(length)
        stream.seek(length - 16)
        stream.write(b'PARASEAL-GPU-ZIP')
    with source.open('rb') as stream: expected = digest(stream)
    print('Created and hashed sparse input above 4 GiB.', flush=True)
    last, phase = -1, 'compress'
    def report(done, total, _):
        global last
        if total and done // (512 * 1024 * 1024) > last:
            last = done // (512 * 1024 * 1024)
            print(f'GPU {phase}: {done / (1024 ** 3):.2f} GiB / {total / (1024 ** 3):.2f} GiB', flush=True)
        return 0
    before = lib.ps_cuda_deflate_completed_chunks()
    assert run(1, 3, str(source).encode('utf-8'), str(output).encode('utf-8'), callback(report), None) == 0
    assert lib.ps_cuda_deflate_completed_chunks() - before == (length + 1023) // 1024
    with zipfile.ZipFile(output) as archive:
        assert archive.infolist()[0].file_size == length
        with archive.open(source.name) as stream: assert digest(stream) == expected
    restored = root / 'restored.bin'
    phase, last = 'restore', -1
    before = lib.ps_cuda_inflate_completed_chunks()
    assert run(2, 3, str(output).encode('utf-8'), str(restored).encode('utf-8'), callback(report), None) == 0
    assert lib.ps_cuda_inflate_completed_chunks() - before == (length + 1023) // 1024
    with restored.open('rb') as stream: assert digest(stream) == expected
    print('GPU ZIP64 compression and restoration above 4 GiB passed full SHA-256 comparisons.', flush=True)
