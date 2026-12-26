"""Exercise real archive phase notifications without displaying the desktop."""
import ctypes as ct
from pathlib import Path
import sys
import tempfile

library = ct.CDLL(str(Path(sys.argv[1]).resolve()))
progress = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
stage = ct.CFUNCTYPE(None, ct.c_int, ct.c_void_p)
observe = library.ps_observed_archive_file
observe.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, ct.c_char_p,
                   ct.c_uint32, progress, stage, ct.c_void_p]
observe.restype = ct.c_int
KEYS, READ, AUTHENTICATE, TRANSFORM, SEAL, WRITE, VERIFY, PUBLISH = range(8)
ZIP, EXTRACT = 8, 9

def run(operation, source, destination, password=b"", cancel=False):
    phases = []
    result = observe(operation, 1, str(source).encode(), str(destination).encode(),
                     password, len(password), progress(lambda *_: int(cancel)),
                     stage(lambda value, _: phases.append(value)), None)
    assert len(phases) == len(set(phases)), phases
    return result, phases

with tempfile.TemporaryDirectory(prefix="paraseal-activity-") as tmp:
    root = Path(tmp)
    plain = root / "source.bin"
    archive = root / "archive.psc"
    protected = root / "protected.pse"
    sample = bytes(range(256)) * 3000
    plain.write_bytes(sample)
    forward = [READ, TRANSFORM, WRITE, VERIFY, PUBLISH]
    assert run(1, plain, archive) == (0, forward)
    assert run(2, archive, root / "from-psc.bin") == (0, forward)
    assert (root / "from-psc.bin").read_bytes() == sample

    encrypt = [ZIP, KEYS, READ, TRANSFORM, SEAL, WRITE, VERIFY, PUBLISH]
    decrypt = [KEYS, READ, AUTHENTICATE, TRANSFORM, WRITE, VERIFY, EXTRACT, PUBLISH]
    assert run(3, plain, protected, b"activity-test") == (0, encrypt)
    assert run(4, protected, root / "restored.bin", b"activity-test") == (0, decrypt)
    assert (root / "restored.bin").read_bytes() == sample
    wrong = root / "wrong-password.bin"
    assert run(4, protected, wrong, b"wrong") == (8, [KEYS, READ, AUTHENTICATE])
    assert not wrong.exists()
    aborted = root / "cancelled.psc"
    assert run(1, plain, aborted, cancel=True) == (6, [])
    assert not aborted.exists()

print("Verified real job stages for all four operations, wrong-password failure and cancellation.")

