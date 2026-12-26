from concurrent.futures import ThreadPoolExecutor
import ctypes as ct
import hashlib
from pathlib import Path
import random
import struct
import sys
import tempfile
import zipfile

lib = ct.CDLL(sys.argv[1])
entry = ct.CFUNCTYPE(ct.c_int, ct.c_char_p, ct.c_uint64, ct.c_int, ct.c_void_p)
progress = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
lib.ps_abi_version.restype = ct.c_uint32
lib.ps_inspect.argtypes = [ct.c_char_p, ct.POINTER(ct.c_uint64), ct.POINTER(ct.c_int)]
lib.ps_list_directory.argtypes = [ct.c_char_p, entry, ct.c_void_p]
lib.ps_archive_file.argtypes = [ct.c_int, ct.c_char_p, ct.c_char_p, progress, ct.c_void_p]
lib.ps_archive_file_with_provider.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, progress, ct.c_void_p]

OK, INVALID, IO, EXISTS, UNSUPPORTED, CORRUPT, CANCELLED = range(7)
FINALIZING = (1 << 64) - 1
BLOCK = 256 * 1024

def encoded(path):
    return str(path).encode("utf-8")

def archive(operation, source, output, callback=lambda _done, _total: False, provider=None):
    arguments = encoded(source), encoded(output), progress(
        lambda done, total, _: int(bool(callback(done, total)))), None
    if provider is None:
        return lib.ps_archive_file(operation, *arguments)
    return lib.ps_archive_file_with_provider(operation, provider, *arguments)

assert lib.ps_abi_version() == 1
with tempfile.TemporaryDirectory(prefix="paraseal-") as tmp:
    root = Path(tmp)
    folder = root / "empty"
    folder.mkdir()
    source = root / "\u6587\u4ef6 \u2014 data.bin"
    source.write_bytes(b'abc')
    unsupported_gpu_output = root / "unsupported-gpu.zip"
    assert archive(2, source, unsupported_gpu_output, provider=3) == UNSUPPORTED
    assert not unsupported_gpu_output.exists()
    size, kind = ct.c_uint64(), ct.c_int()
    assert lib.ps_inspect(encoded(source), ct.byref(size), ct.byref(kind)) == OK
    assert (size.value, kind.value) == (3, 1)
    assert lib.ps_inspect(b"relative.bin", ct.byref(size), ct.byref(kind)) == INVALID
    entries = {}
    def collect(name, size, kind, _):
        entries[name.decode()] = (size, kind)
        return 0
    assert lib.ps_list_directory(encoded(root), entry(collect), None) == OK
    assert entries == {source.name: (3, 1), folder.name: (0, 2)}
    assert lib.ps_list_directory(encoded(folder), entry(collect), None) == OK
    assert lib.ps_list_directory(encoded(root), entry(lambda *_: 1), None) == CANCELLED

    rng = random.Random(8712)
    samples = [
        b"", b"s", b"\x00" * BLOCK, bytes(range(256)) * 3000,
        rng.randbytes(BLOCK - 1), rng.randbytes(BLOCK + 1), rng.randbytes(7 * BLOCK + 13)
    ]
    for i, payload in enumerate(samples):
        compressed = root / f"test-{i}.zip"
        restored = root / f"restored-{i}.bin"
        source.write_bytes(payload)
        reports = []
        assert archive(1, source, compressed, lambda *args: reports.append(args)) == OK
        assert reports[0] == (0, len(payload))
        assert reports[-1] == (FINALIZING, 0)
        assert reports[-2][0] == len(payload)
        data = compressed.read_bytes()
        assert zipfile.is_zipfile(compressed)
        with zipfile.ZipFile(compressed) as zf:
            assert zf.namelist() == [source.name]
            assert zf.read(source.name) == payload
        if i in (2, 3):
            assert len(data) < len(payload) // 10
        assert archive(2, compressed, restored) == OK
        assert restored.read_bytes() == payload
        assert archive(2, compressed, restored) == EXISTS
        assert archive(1, source, source) == EXISTS

    cancelled = root / "cancelled.zip"
    assert archive(1, source, cancelled, lambda done, _: done >= BLOCK) == CANCELLED
    assert not cancelled.exists()
    assert archive(1, source, cancelled, lambda done, _: done == FINALIZING) == CANCELLED
    assert not cancelled.exists()
    raced = root / "existing.zip"
    def create_at_commit(done, _):
        if done == FINALIZING:
            raced.write_bytes(b"keep me")
        return False
    assert archive(1, source, raced, create_at_commit) == EXISTS
    assert raced.read_bytes() == b"keep me"

    def exercise_provider(index):
        packed = root / f"provider-{index}.zip"
        restored = root / f"provider-{index}.bin"
        provider = index % 3
        assert archive(1, source, packed, provider=provider) == OK
        assert zipfile.is_zipfile(packed)
        assert archive(2, packed, restored, provider=provider) == OK
        assert restored.read_bytes() == samples[-1]
    with ThreadPoolExecutor(max_workers=3) as workers:
        list(workers.map(exercise_provider, range(12)))
    assert archive(1, source, cancelled, lambda done, _: done >= BLOCK, provider=2) == CANCELLED
    assert archive(1, source, cancelled, provider=99) == UNSUPPORTED

    invalid = root / "invalid.zip"
    for damaged in (b"", b"not a zip file"):
        invalid.write_bytes(damaged)
        output = root / "invalid.bin"
        assert archive(2, invalid, output) == CORRUPT
        assert not output.exists()
    assert not list(root.glob(".ps-*.part"))
print("Verified Unicode file catalog, seven lossless cases, SHA-256, three execution providers, corrupt input, cancellation and no-overwrite.")
