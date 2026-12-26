import ctypes as ct
import os
from pathlib import Path
import random
import struct
import sys
import tempfile

library = ct.CDLL(sys.argv[1])
progress = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
secure = library.ps_secure_archive_file
secure.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, ct.c_char_p, ct.c_uint32,
                   progress, ct.c_void_p]
secure.restype = ct.c_int
OK, EXISTS, CORRUPT, CANCELLED, AUTH, INVALID_PASSWORD = 0, 3, 5, 6, 8, 9
ENCRYPT, DECRYPT = 3, 4
HEADER, TAGS = 32, 32
BLOCK = 256 * 1024
PASSWORD = "test phrase 🧪 café".encode()

def run(operation, source, output, password=PASSWORD, provider=1, cancel_after=None):
    callback = progress(lambda done, _total, _: int(cancel_after is not None and done >= cancel_after))
    return secure(operation, provider, os.fsencode(source), os.fsencode(output),
                  password, len(password), callback, None)

def assert_no_output(path, expected, label):
    assert expected in (AUTH, CORRUPT, CANCELLED, INVALID_PASSWORD), (label, expected)
    assert not path.exists(), label
    assert not list(path.parent.glob(".ps-*.part")), label

def change(data, position):
    replacement = bytes([data[position] ^ 1])
    return data[:position] + replacement + data[position + 1:]

with tempfile.TemporaryDirectory(prefix="paraseal-secure-") as tmp:
    folder = Path(tmp)
    source = folder / "input.dat"
    archive = folder / "sealed.pse"
    output = folder / "output.dat"
    invalid = folder / "damaged.pse"
    repeated = (b"don't store original passwords or content" * BLOCK)[:BLOCK]
    rng = random.Random(15941)
    payload = repeated + rng.randbytes(BLOCK) + bytes(range(128)) * 1600

    for provider, sample in enumerate((b"", b"a", payload)):
        source.write_bytes(sample)
        assert run(ENCRYPT, source, archive, provider=provider) == OK
        assert run(DECRYPT, archive, output, provider=(provider + 1) % 3) == OK
        assert output.read_bytes() == sample
        assert run(DECRYPT, archive, output, provider=provider) == EXISTS
        output.unlink()
        reference = archive.read_bytes()
        archive.unlink()

    assert reference[:8] == b"PSKF\x01\x00\x00\x00"
    # This transitional format encrypts an entire ZIP, so the recorded size is
    # the ZIP stream length, not the length of the source file.
    assert struct.unpack_from("<Q", reference, 8)[0] > 0
    assert repeated[:120] not in reference
    archive.write_bytes(reference)
    for provider in range(3):
        assert run(DECRYPT, archive, output, provider=provider) == OK
        assert output.read_bytes() == payload
        output.unlink()
    assert run(DECRYPT, archive, output, b"incorrect", 2) == AUTH
    assert_no_output(output, AUTH, "wrong password")
    assert run(DECRYPT, archive, output, b"") == INVALID_PASSWORD
    assert_no_output(output, INVALID_PASSWORD, "empty password")
    assert run(ENCRYPT, source, output, b"x" * 1025) == INVALID_PASSWORD
    assert_no_output(output, INVALID_PASSWORD, "oversized password")

    first = struct.unpack_from("<I", reference, HEADER)[0] or BLOCK
    second = HEADER + 4 + first + TAGS
    for label, contents in {
        "salt": change(reference, 16),
        "length metadata": change(reference, 8),
        "first ciphertext": change(reference, HEADER + 4),
        "first tag": change(reference, second - 1),
        "later ciphertext": change(reference, second + 4),
        "footer": change(reference, len(reference) - 1),
        "truncated": reference[:-20],
        "trailing bytes": reference + b"extra",
        "duplicated record": reference[:second] + reference[HEADER:],
    }.items():
        invalid.write_bytes(contents)
        assert_no_output(output, run(DECRYPT, invalid, output, provider=2), label)

    assert run(ENCRYPT, source, output, cancel_after=BLOCK, provider=2) == CANCELLED
    assert_no_output(output, CANCELLED, "encrypt cancellation")
    assert run(DECRYPT, archive, output, cancel_after=BLOCK, provider=2) == CANCELLED
    assert_no_output(output, CANCELLED, "decrypt cancellation")
    assert run(ENCRYPT, source, output, provider=2) == OK
    second_archive = output.read_bytes()
    assert reference[16:32] != second_archive[16:32]

print("Verified encryption and decryption across providers, fresh salts, wrong-password rejection, tampering and cancellation.")

