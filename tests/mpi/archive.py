"""Validate actual MPI-compressed ZIP output against standard and native readers."""
import ctypes as ct
import os
from pathlib import Path
import random
import re
import subprocess
import sys
import tempfile
import uuid
import zipfile

launcher, count_flag, worker, native = sys.argv[1:]
library = ct.CDLL(str(Path(native).resolve()))
progress = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
restore = library.ps_archive_file_with_provider
restore.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, progress, ct.c_void_p]
restore.restype = ct.c_int
rng = random.Random(851)
datasets = [(3, b""), (5, b"\x01\x02"), (1, b"abc" * 150000),
            (3, rng.randbytes(1_100_031)), (3, b"a" * 65537 + rng.randbytes(1400000) + b"b" * 66001)]
with tempfile.TemporaryDirectory(prefix="paraseal-mpi-zip-") as temp:
    root = Path(temp)
    source = root / "source.bin"
    for index, (ranks, data) in enumerate(datasets):
        source.write_bytes(data)
        output = root / f"result-{index}.zip"
        result = subprocess.run([launcher, count_flag, str(ranks), worker, str(source), str(output)],
                                capture_output=True, text=True, timeout=45)
        assert result.returncode == 0, (index, result.stdout, result.stderr)
        ranks_reported = re.findall(r"rank (\d+): (\d+) input bytes, (\d+) compressed bytes", result.stdout)
        assert len(ranks_reported) == ranks, result.stdout
        assert {int(row[0]) for row in ranks_reported} == set(range(ranks))
        assert sum(int(row[1]) for row in ranks_reported) == len(data)
        with zipfile.ZipFile(output) as archive:
            assert archive.namelist() == [source.name]
            assert archive.read(source.name) == data
            assert archive.testzip() is None
        restored = root / f"restored-{index}.bin"
        assert restore(2, 0, os.fsencode(output), os.fsencode(restored), progress(lambda *_: 0), None) == 0
        assert restored.read_bytes() == data
        existing = output.read_bytes()
        result = subprocess.run([launcher, count_flag, str(ranks), worker, str(source), str(output)],
                                capture_output=True, text=True, timeout=45)
        assert result.returncode != 0 and output.read_bytes() == existing
        assert not list(root.glob(".ps-*.part"))
    missing = root / "missing.zip"
    result = subprocess.run([launcher, count_flag, "3", worker, str(root / "missing.bin"), str(missing)],
                            capture_output=True, text=True, timeout=45)
    assert result.returncode != 0 and not missing.exists()
    kernel = ct.WinDLL("kernel32", use_last_error=True)
    kernel.CreateEventW.argtypes = [ct.c_void_p, ct.c_int, ct.c_int, ct.c_wchar_p]
    kernel.CreateEventW.restype = ct.c_void_p
    kernel.SetEvent.argtypes = [ct.c_void_p]
    kernel.CloseHandle.argtypes = [ct.c_void_p]
    name = "Local\\ParaSealTest-" + uuid.uuid4().hex
    event = kernel.CreateEventW(None, 1, 0, name)
    assert event
    try:
        chunk = rng.randbytes(1024 * 1024)
        with source.open("wb") as stream:
            for _ in range(32): stream.write(chunk)
        cancelled = root / "cancelled.zip"
        process = subprocess.Popen([launcher, count_flag, "3", worker, str(source), str(cancelled), "6", name],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        line = process.stdout.readline()
        assert line.startswith("PSMPI,PROGRESS,"), line
        assert kernel.SetEvent(event)
        stdout, stderr = process.communicate(timeout=45)
        assert process.returncode == 2, (process.returncode, line, stdout, stderr)
        assert not cancelled.exists()
        assert not list(root.glob(".ps-*.part"))
    finally:
        kernel.CloseHandle(event)
print("MPI ZIP output passed standard/native restoration, uneven ranks, collision, and missing-input checks.")
