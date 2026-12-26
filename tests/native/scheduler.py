"""Check provider eligibility and thresholds independently of the desktop UI."""
import ctypes as ct
import os
from pathlib import Path
import sys
import tempfile

lib = ct.CDLL(str(Path(sys.argv[1]).resolve()))
choose = lib.ps_recommend_provider
choose.argtypes = [ct.c_int, ct.c_uint64, ct.c_uint32, ct.c_uint64, ct.c_int]
choose.restype = ct.c_int

SEQ, OMP, THREADS, CUDA = range(4)
MIB = 1024 * 1024
assert choose(1, 100 * MIB, 8, 1024 * MIB, 1) == SEQ
assert choose(2, 100 * MIB, 8, 1024 * MIB, 1) == SEQ
assert choose(3, 100, 8, 1024 * MIB, 1) == SEQ
assert choose(3, 16 * MIB, 1, 1024 * MIB, 1) == SEQ
assert choose(3, 16 * MIB, 8, 32 * MIB, 1) == SEQ
assert choose(3, 4 * MIB, 4, 1024 * MIB, 1) == OMP
assert choose(3, 16 * MIB, 4, 1024 * MIB, 0) == THREADS
assert choose(3, 8 * MIB, 4, 1024 * MIB, 1) == CUDA
assert choose(4, 16 * MIB, 4, 1024 * MIB, 1) == THREADS
assert choose(4, 4 * MIB, 2, 0, 1) == OMP
assert choose(99, 4 * MIB, 2, 1024 * MIB, 1) == -1
zip_choose = lib.ps_recommend_zip_provider
zip_choose.argtypes = [ct.c_uint64, ct.c_uint32, ct.c_uint64, ct.c_uint64, ct.c_int]
zip_choose.restype = ct.c_int
MPI = 4
assert zip_choose(128 * MIB, 4, 1024 * MIB, 4096 * MIB, 1) == MPI
assert zip_choose(127 * MIB, 4, 1024 * MIB, 4096 * MIB, 1) == SEQ
assert zip_choose(128 * MIB, 3, 1024 * MIB, 4096 * MIB, 1) == SEQ
assert zip_choose(128 * MIB, 4, 128 * MIB, 4096 * MIB, 1) == SEQ
assert zip_choose(128 * MIB, 4, 1024 * MIB, 767 * MIB, 1) == SEQ
assert zip_choose(128 * MIB, 4, 1024 * MIB, 4096 * MIB, 0) == SEQ
assert zip_choose((1 << 64) - 1, 8, 1024 * MIB, (1 << 64) - 1, 1) == SEQ
choose_with_load = lib.ps_recommend_zip_provider_with_load
choose_with_load.argtypes = [ct.c_uint64, ct.c_uint32, ct.c_uint64, ct.c_uint64, ct.c_int, ct.c_uint32]
choose_with_load.restype = ct.c_int
assert choose_with_load(128 * MIB, 4, 1024 * MIB, 4096 * MIB, 1, 7999) == MPI
assert choose_with_load(128 * MIB, 4, 1024 * MIB, 4096 * MIB, 1, 8000) == SEQ
assert choose_with_load(128 * MIB, 4, 1024 * MIB, 4096 * MIB, 1, 10000) == SEQ
assert choose_with_load(128 * MIB, 4, 1024 * MIB, 4096 * MIB, 1, 10001) == SEQ
assert choose_with_load(128 * MIB, 4, 1024 * MIB, 4096 * MIB, 1, (1 << 32) - 1) == SEQ
assert choose_with_load(127 * MIB, 4, 1024 * MIB, 4096 * MIB, 1, 0) == SEQ
callback = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
measure = lib.ps_measure_folder
measure.argtypes = [ct.c_char_p, ct.POINTER(ct.c_uint64), ct.POINTER(ct.c_uint64), ct.POINTER(ct.c_int), callback, ct.c_void_p]
measure.restype = ct.c_int
with tempfile.TemporaryDirectory(prefix='ps-workload-') as temp:
    root = Path(temp) / 'folder'
    (root / 'empty').mkdir(parents=True)
    (root / 'nested').mkdir()
    (root / 'nested' / 'a.bin').write_bytes(b'a' * 101)
    (root / 'b.bin').write_bytes(b'b' * 13)
    size, files, ascii_paths = ct.c_uint64(), ct.c_uint64(), ct.c_int()
    keep_going = callback(lambda *_: 0)
    assert measure(os.fsencode(root), ct.byref(size), ct.byref(files), ct.byref(ascii_paths), keep_going, None) == 0
    assert (size.value, files.value, ascii_paths.value) == (114, 2, 1)
    (root / 'nested' / 'café.txt').write_bytes(b'abc')
    assert measure(os.fsencode(root), ct.byref(size), ct.byref(files), ct.byref(ascii_paths), keep_going, None) == 0
    assert (size.value, files.value, ascii_paths.value) == (117, 3, 0)
    assert measure(os.fsencode(root), ct.byref(size), ct.byref(files), ct.byref(ascii_paths), callback(lambda *_: 1), None) == 6
    bulk = root / 'bulk'
    bulk.mkdir()
    for index in range(140): (bulk / f'{index:03}').touch()
    calls = []
    def cancel_during_scan(*_):
        calls.append(1)
        return int(len(calls) >= 2)
    assert measure(os.fsencode(root), ct.byref(size), ct.byref(files), ct.byref(ascii_paths), callback(cancel_during_scan), None) == 6
    assert len(calls) >= 2
print("Verified scheduler operation eligibility, memory and workload thresholds.")
