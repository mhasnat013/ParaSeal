"""Exercise MPI folder ZIP64 interoperability, safety and cancellation."""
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
lib = ct.CDLL(str(Path(native).resolve()))
progress = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
restore = lib.ps_archive_file_with_provider
restore.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, progress, ct.c_void_p]
restore.restype = ct.c_int
random_bytes = random.Random(283).randbytes(1_100_033)
with tempfile.TemporaryDirectory(prefix='ps-mpi-folder-') as temp:
    parent = Path(temp)
    folder = parent / 'source'
    (folder / 'nested' / 'empty-dir').mkdir(parents=True)
    (folder / 'zero.bin').write_bytes(b'')
    (folder / 'tiny.bin').write_bytes(b'ab')
    (folder / 'nested' / 'data.bin').write_bytes(random_bytes)
    expected = {'source/zero.bin': b'', 'source/tiny.bin': b'ab', 'source/nested/data.bin': random_bytes}
    expected_dirs = {'source/', 'source/nested/', 'source/nested/empty-dir/'}
    for ranks in (1, 3, 5):
        dest = parent / f'folder-{ranks}.zip'
        result = subprocess.run([launcher, count_flag, str(ranks), worker, str(folder), str(dest)],
                                capture_output=True, text=True, timeout=60)
        assert result.returncode == 0, (result.stdout, result.stderr)
        rows = re.findall(r'PSMPI,PROGRESS,(\d+),0,(\d+)', result.stdout)
        first = {}
        for rank, total in rows: first.setdefault(int(rank), int(total))
        assert len(first) == ranks and sum(first.values()) == len(random_bytes) + 2, result.stdout
        with zipfile.ZipFile(dest) as archive:
            assert set(archive.namelist()) == set(expected) | expected_dirs
            for name, data in expected.items(): assert archive.read(name) == data
            assert archive.testzip() is None
        output = parent / f'restored-{ranks}'
        assert restore(2, 0, os.fsencode(dest), os.fsencode(output), progress(lambda *_: 0), None) == 0
        for name, data in expected.items(): assert (output / Path(name)).read_bytes() == data
        assert (output / 'source/nested/empty-dir').is_dir()
        original = dest.read_bytes()
        collision = subprocess.run([launcher, count_flag, str(ranks), worker, str(folder), str(dest)], capture_output=True, timeout=60)
        assert collision.returncode != 0 and dest.read_bytes() == original
        assert not list(parent.glob('.ps-*.part'))
    inside = folder / 'inside.zip'
    result = subprocess.run([launcher, count_flag, '3', worker, str(folder), str(inside)], capture_output=True, timeout=60)
    assert result.returncode != 0 and not inside.exists()
    many = folder / 'many'
    many.mkdir()
    for index in range(128): (many / f'{index:03}.txt').write_bytes(str(index).encode())
    many_output = parent / 'many.zip'
    result = subprocess.run([launcher, count_flag, '3', worker, str(folder), str(many_output)], capture_output=True, timeout=120)
    assert result.returncode == 0, result.stderr
    with zipfile.ZipFile(many_output) as archive:
        for index in range(128): assert archive.read(f'source/many/{index:03}.txt') == str(index).encode()
    unicode_file = folder / 'café.txt'
    unicode_file.write_text('unicode', encoding='utf-8')
    unicode_output = parent / 'unicode.zip'
    result = subprocess.run([launcher, count_flag, '3', worker, str(folder), str(unicode_output)], capture_output=True, timeout=60)
    assert result.returncode != 0 and not unicode_output.exists()
    unicode_file.unlink()
    kernel = ct.WinDLL('kernel32', use_last_error=True)
    kernel.CreateEventW.argtypes = [ct.c_void_p, ct.c_int, ct.c_int, ct.c_wchar_p]
    kernel.CreateEventW.restype = ct.c_void_p
    kernel.SetEvent.argtypes = [ct.c_void_p]
    kernel.CloseHandle.argtypes = [ct.c_void_p]
    name = 'Local\\ParaSealFolderTest-' + uuid.uuid4().hex
    event = kernel.CreateEventW(None, 1, 0, name)
    assert event
    try:
        big = folder / 'large.bin'
        block = random.Random(982).randbytes(1024 * 1024)
        with big.open('wb') as stream:
            for _ in range(32): stream.write(block)
        cancelled = parent / 'cancelled.zip'
        process = subprocess.Popen([launcher, count_flag, '3', worker, str(folder), str(cancelled), '6', name],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        line = process.stdout.readline()
        assert line.startswith('PSMPI,PROGRESS,'), line
        assert kernel.SetEvent(event)
        stdout, stderr = process.communicate(timeout=60)
        assert process.returncode == 2, (process.returncode, line, stdout, stderr)
        assert not cancelled.exists() and not list(parent.glob('.ps-*.part'))
    finally:
        kernel.CloseHandle(event)
print('MPI folder ZIP64: hierarchy, empty files/directories, multi-rank, restore, collision and cancellation passed.')
