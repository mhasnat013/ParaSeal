"""Verify GPU-produced standard ZIP64 against independent and native readers."""
import ctypes as ct
from pathlib import Path
import random
import sys
import tempfile
import zipfile

lib = ct.CDLL(str(Path(sys.argv[1]).resolve()))
lib.ps_cuda_available.restype = ct.c_int
lib.ps_cuda_deflate_completed_chunks.restype = ct.c_uint64
lib.ps_cuda_inflate_completed_chunks.restype = ct.c_uint64
progress = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
run = lib.ps_archive_file_with_provider
run.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, progress, ct.c_void_p]
run.restype = ct.c_int
assert lib.ps_cuda_available(), 'No compatible CUDA device detected'

def encoded(path): return str(path).encode('utf-8')
def job(operation, provider, source, destination, callback=lambda *_: 0):
    return run(operation, provider, encoded(source), encoded(destination), progress(callback), None)

rng = random.Random(3819)
samples = [b'', b'a', b'a' * 1023, b'a' * 1024, b'a' * 1025,
           bytes(range(256)) * 4001, rng.randbytes(1024 * 1024 + 31), b'z' * (2 * 1024 * 1024 + 19)]
with tempfile.TemporaryDirectory(prefix='paraseal-gpu-zip-') as temp:
    root = Path(temp)
    for index, plain in enumerate(samples):
        source, output, restored = root / f'input-{index}-é.bin', root / f'{index}.zip', root / f'{index}.out'
        source.write_bytes(plain)
        before = lib.ps_cuda_deflate_completed_chunks()
        assert job(1, 3, source, output) == 0, f'GPU ZIP failed for case {index}'
        after = lib.ps_cuda_deflate_completed_chunks()
        if plain: assert after - before == (len(plain) + 1023) // 1024
        with zipfile.ZipFile(output) as archive:
            assert archive.namelist() == [source.name]
            assert archive.read(source.name) == plain
            assert archive.testzip() is None
        assert job(2, 0, output, restored) == 0
        assert restored.read_bytes() == plain
        gpu_restored = root / f'{index}.gpu.out'
        before_inflate = lib.ps_cuda_inflate_completed_chunks()
        assert job(2, 3, output, gpu_restored) == 0
        assert gpu_restored.read_bytes() == plain
        if plain: assert lib.ps_cuda_inflate_completed_chunks() - before_inflate == (len(plain) + 1023) // 1024
        if index == len(samples) - 1: assert output.stat().st_size < len(plain) // 5
        original = output.read_bytes()
        assert job(1, 3, source, output) == 3
        assert output.read_bytes() == original
    source = root / 'cancel-source'
    source.write_bytes(b'a' * (2 * 1024 * 1024))
    for index, callback in enumerate((lambda done, *_: done == 0, lambda done, *_: done >= 1024 * 1024)):
        output = root / f'cancel-{index}.zip'
        assert job(1, 3, source, output, callback) == 6
        assert not output.exists()
    valid = root / 'valid.zip'
    assert job(1, 3, source, valid) == 0
    for index, callback in enumerate((lambda done, *_: done == 0, lambda done, *_: done >= 1024 * 1024)):
        output = root / f'cancel-restore-{index}.bin'
        assert job(2, 3, valid, output, callback) == 6
        assert not output.exists()
    original = valid.read_bytes()
    name_len = int.from_bytes(original[26:28], 'little')
    extra_len = int.from_bytes(original[28:30], 'little')
    start = 30 + name_len + extra_len
    variants = []
    for offset in (start, start + 16, 14):
        contents = bytearray(original)
        contents[offset] ^= 0x40
        variants.append(contents)
    variants.append(original[:-1])
    for index, contents in enumerate(variants):
        damaged, corrupt_output = root / f'damaged-{index}.zip', root / f'corrupt-{index}.bin'
        damaged.write_bytes(contents)
        assert job(2, 3, damaged, corrupt_output) != 0 and not corrupt_output.exists()
    foreign = root / 'foreign.zip'
    with zipfile.ZipFile(foreign, 'w', compression=zipfile.ZIP_DEFLATED) as archive: archive.writestr('data', b'other')
    foreign_out = root / 'foreign.bin'
    assert job(2, 3, foreign, foreign_out) == 4 and not foreign_out.exists()
    folder, output = root / 'folder', root / 'folder.zip'
    folder.mkdir()
    assert job(1, 3, folder, output) == 4
    assert not output.exists()
    assert not list(root.glob('.ps-*.part'))
print('CUDA ZIP64: GPU compression/restoration, standard CPU restore, Unicode, corruption, cancellation and collision passed.')
