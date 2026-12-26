"""Exercise folder ZIP output, empty directories, cancellation and destination safety."""
import ctypes as ct
import os
from pathlib import Path
import sys
import tempfile
import zipfile

lib = ct.CDLL(str(Path(sys.argv[1]).resolve()))
progress = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
run = lib.ps_archive_file_with_provider
run.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, progress, ct.c_void_p]
run.restype = ct.c_int
configured = lib.ps_observed_archive_configured
configured.argtypes = [ct.c_int, ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, ct.c_char_p,
                       ct.c_uint32, progress, ct.c_void_p, ct.c_void_p]
configured.restype = ct.c_int
secure = lib.ps_secure_archive_file
secure.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, ct.c_char_p, ct.c_uint32, progress, ct.c_void_p]
secure.restype = ct.c_int

with tempfile.TemporaryDirectory(prefix="paraseal-folder-") as temp:
    root = Path(temp) / "source"
    (root / "empty").mkdir(parents=True)
    (root / "nested").mkdir()
    data = b"Parallel and distributed computing\0" * 10000
    (root / "nested" / "data.bin").write_bytes(data)
    (root / "nested" / "café.txt").write_bytes(b"unicode name")
    destination = root.parent / "result.zip"

    def compress(output, callback=lambda *_: 0):
        return run(1, 0, os.fsencode(root), os.fsencode(output), progress(callback), None)

    assert compress(destination) == 0
    with zipfile.ZipFile(destination) as archive:
        assert set(archive.namelist()) == {"source/", "source/empty/", "source/nested/", "source/nested/data.bin", "source/nested/café.txt"}
        assert archive.read("source/nested/data.bin") == data
        assert archive.read("source/nested/café.txt") == b"unicode name"
        assert archive.testzip() is None
    restored = root.parent / "restored"
    result = run(2, 0, os.fsencode(destination), os.fsencode(restored), progress(lambda *_: 0), None)
    assert result == 0, f"folder restore status: {result}"
    assert (restored / "source" / "empty").is_dir()
    assert (restored / "source" / "nested" / "data.bin").read_bytes() == data
    assert (restored / "source" / "nested" / "café.txt").read_bytes() == b"unicode name"
    assert run(2, 0, os.fsencode(destination), os.fsencode(restored), progress(lambda *_: 0), None) == 3
    cancelled_restore = root.parent / "cancelled-restore"
    assert run(2, 0, os.fsencode(destination), os.fsencode(cancelled_restore), progress(lambda done, *_: int(done > 0)), None) == 6
    assert not cancelled_restore.exists()
    assert not list(root.parent.glob(".ps-dir-*"))
    truncated = root.parent / "truncated.zip"
    zip_bytes = destination.read_bytes()
    eocd = zip_bytes.rfind(b"PK\x05\x06")
    assert eocd > 0
    truncated.write_bytes(zip_bytes[:eocd])
    truncated_out = root.parent / "truncated-output"
    assert run(2, 0, os.fsencode(truncated), os.fsencode(truncated_out), progress(lambda *_: 0), None) != 0
    assert not truncated_out.exists()
    zip64_archive = root.parent / "zip64.zip"
    with zipfile.ZipFile(zip64_archive, "w", allowZip64=True) as archive:
        archive.writestr("folder/", b"")
        with archive.open("folder/entry.bin", "w", force_zip64=True) as entry:
            entry.write(data)
    zip64_out = root.parent / "zip64-restored"
    assert run(2, 0, os.fsencode(zip64_archive), os.fsencode(zip64_out), progress(lambda *_: 0), None) == 0
    assert (zip64_out / "folder" / "entry.bin").read_bytes() == data
    single_zip64 = root.parent / "single-zip64.zip"
    with zipfile.ZipFile(single_zip64, "w", allowZip64=True) as archive:
        with archive.open("entry.bin", "w", force_zip64=True) as entry:
            entry.write(data)
    single_out = root.parent / "single-output.bin"
    assert run(2, 0, os.fsencode(single_zip64), os.fsencode(single_out), progress(lambda *_: 0), None) == 0
    assert single_out.is_file() and single_out.read_bytes() == data
    broken_crc = root.parent / "broken-crc.zip"
    with zipfile.ZipFile(broken_crc, "w", compression=zipfile.ZIP_STORED) as archive:
        archive.writestr("folder/", b"")
        archive.writestr("folder/value", b"crc-test-payload")
    damaged = broken_crc.read_bytes().replace(b"crc-test-payload", b"crc-test-payloae", 1)
    broken_crc.write_bytes(damaged)
    crc_out = root.parent / "crc-output"
    assert run(2, 0, os.fsencode(broken_crc), os.fsencode(crc_out), progress(lambda *_: 0), None) != 0
    assert not crc_out.exists()
    link_zip = root.parent / "link.zip"
    with zipfile.ZipFile(link_zip, "w") as archive:
        archive.writestr("folder/", b"")
        link = zipfile.ZipInfo("folder/link")
        link.create_system = 3
        link.external_attr = 0o120777 << 16
        archive.writestr(link, "../../outside")
    link_out = root.parent / "link-output"
    assert run(2, 0, os.fsencode(link_zip), os.fsencode(link_out), progress(lambda *_: 0), None) != 0
    assert not link_out.exists()
    for name in ("../escape.txt", "C:/escape.txt", "source/../../escape.txt", "source/CON.txt", "source/bad:stream"):
        malicious = root.parent / "malicious.zip"
        with zipfile.ZipFile(malicious, "w") as archive:
            archive.writestr("safe/", b"")
            archive.writestr(name, b"bad")
        output = root.parent / "unsafe-output"
        assert run(2, 0, os.fsencode(malicious), os.fsencode(output), progress(lambda *_: 0), None) != 0, name
        assert not output.exists()
        assert not (root.parent / "escape.txt").exists()
        assert not list(root.parent.glob(".ps-dir-*"))
    assert compress(destination) == 3
    assert compress(root / "inside.zip") == 1
    assert not (root / "inside.zip").exists()
    cancelled = root.parent / "cancelled.zip"
    assert compress(cancelled, lambda done, *_: int(done > 0)) == 6
    assert not cancelled.exists()
    assert not list(root.parent.glob(".ps-*.part"))
    for level in (3, 9):
        output = root.parent / f"level-{level}.zip"
        assert configured(1, 0, level, os.fsencode(root), os.fsencode(output), None, 0,
                          progress(lambda *_: 0), None, None) == 0
        with zipfile.ZipFile(output) as archive:
            assert archive.read("source/nested/data.bin") == data
    protected = root.parent / "protected.psk"
    decrypted = root.parent / "decrypted"
    password = b"folder password"
    assert secure(3, 2, os.fsencode(root), os.fsencode(protected), password, len(password), progress(lambda *_: 0), None) == 0
    assert secure(4, 2, os.fsencode(protected), os.fsencode(decrypted), b"wrong", 5, progress(lambda *_: 0), None) == 8
    assert not decrypted.exists()
    assert secure(4, 2, os.fsencode(protected), os.fsencode(decrypted), password, len(password), progress(lambda *_: 0), None) == 0
    assert (decrypted / "source" / "empty").is_dir()
    assert (decrypted / "source" / "nested" / "data.bin").read_bytes() == data

print("Verified folder ZIP entries, empty directories, contents, collision, cancellation and destination safety.")
