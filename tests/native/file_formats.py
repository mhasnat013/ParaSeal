"""Verify that ZIP keeps familiar file names, bytes, and folder structure."""
import base64
import ctypes as ct
import io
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
cb = progress(lambda *_: 0)

image = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+X2Z8AAAAASUVORK5CYII=")
pdf = b"%PDF-1.4\n" + b"Sample document text\n" * 50000 + b"%%EOF\n"
docx = io.BytesIO()
with zipfile.ZipFile(docx, "w", zipfile.ZIP_DEFLATED) as document:
    document.writestr("[Content_Types].xml", "<Types/>")
    document.writestr("word/document.xml", "<document><body>Original content</body></document>")
samples = {"picture.png": image, "report.pdf": pdf, "document.docx": docx.getvalue()}

with tempfile.TemporaryDirectory(prefix="paraseal-formats-") as temp:
    root = Path(temp)
    folder = root / "source"
    folder.mkdir()
    (folder / "empty").mkdir()
    for name, contents in samples.items():
        source = folder / name
        source.write_bytes(contents)
        packed = root / (name + ".zip")
        restored = root / ("restored-" + name)
        assert run(1, 0, os.fsencode(source), os.fsencode(packed), cb, None) == 0
        with zipfile.ZipFile(packed) as archive:
            assert archive.namelist() == [name]
            assert archive.read(name) == contents
        assert run(2, 0, os.fsencode(packed), os.fsencode(restored), cb, None) == 0
        assert restored.suffix == source.suffix and restored.read_bytes() == contents

    packed = root / "folder.zip"
    restored = root / "restored-folder"
    assert run(1, 0, os.fsencode(folder), os.fsencode(packed), cb, None) == 0
    assert packed.stat().st_size < sum(len(contents) for contents in samples.values())
    assert run(2, 0, os.fsencode(packed), os.fsencode(restored), cb, None) == 0
    assert (restored / "source" / "empty").is_dir()
    for name, contents in samples.items():
        assert (restored / "source" / name).read_bytes() == contents
print("Verified PNG, PDF, DOCX, and folder ZIP round trips preserve names and bytes.")
