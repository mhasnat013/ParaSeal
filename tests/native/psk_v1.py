"""Independently check PSK v1 framing, cryptography and archive interoperability."""
import ctypes as ct
import hashlib
import hmac
import io
import os
from pathlib import Path
import random
import struct
import sys
import tempfile
import zipfile

from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM, ChaCha20Poly1305
from cryptography.hazmat.primitives.kdf.argon2 import Argon2id
from cryptography.hazmat.primitives.kdf.hkdf import HKDF

lib = ct.CDLL(str(Path(sys.argv[1]).resolve()))
progress = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
stage = ct.CFUNCTYPE(None, ct.c_int, ct.c_void_p)
api = lib.ps_observed_psk_v1
api.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, ct.c_char_p, ct.c_uint32,
                progress, stage, ct.c_void_p]
api.restype = ct.c_int
legacy = lib.ps_secure_archive_file
legacy.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, ct.c_char_p, ct.c_uint32,
                   progress, ct.c_void_p]
legacy.restype = ct.c_int
detect = lib.ps_is_psk_v1
detect.argtypes = [ct.c_char_p]
detect.restype = ct.c_int
password = "PSK test café".encode()
magic = b"PSK\0\r\n\x1a\n"
block_size = 262144

def keys(header):
    master = Argon2id(salt=header[32:48], length=32, iterations=3, lanes=1, memory_cost=65536).derive(password)
    return tuple(HKDF(algorithm=hashes.SHA256(), length=32, salt=header[32:48], info=label).derive(master)
                 for label in (b"ParaSeal/PSK1/AES-256-GCM", b"ParaSeal/PSK1/ChaCha20-Poly1305"))

def nonce(header, index):
    return hmac.new(header[48:64], b"ParaSeal/PSK1/nonce" + struct.pack("<Q", index), hashlib.sha256).digest()[:12]

def read_independently(data):
    header = data[:80]
    assert header[:8] == magic
    assert struct.unpack_from("<HHIIIII", header, 8) == (1, 80, 0, 1, 65536, 3, 1)
    assert struct.unpack_from("<II", header, 72) == (block_size, 0)
    total = struct.unpack_from("<Q", header, 64)[0]
    aes, chacha = keys(header)
    pos, index, plain = 80, 0, bytearray()
    while True:
        record = data[pos:pos + 17]; assert len(record) == 17; pos += 17
        record_index, length, kind, protected = struct.unpack("<QIBI", record)
        assert record_index == index and protected == length + 32
        cipher = data[pos:pos + protected]; assert len(cipher) == protected; pos += protected
        aad = header + record
        inner = ChaCha20Poly1305(chacha).decrypt(nonce(header, index), cipher, aad)
        contents = AESGCM(aes).decrypt(nonce(header, index), inner, aad)
        if kind == 1:
            assert length == 32 and contents == hashlib.sha256(plain).digest()
            assert len(plain) == total and pos == len(data)
            return bytes(plain)
        assert kind == 0 and 1 <= length <= block_size
        plain.extend(contents)
        index += 1

def write_independently(zip_bytes):
    header = struct.pack("<8sHHIIIII16s16sQII", magic, 1, 80, 0, 1, 65536, 3, 1,
                         os.urandom(16), os.urandom(16), len(zip_bytes), block_size, 0)
    aes, chacha = keys(header)
    result = bytearray(header)
    records = [(0, zip_bytes[i:i + block_size]) for i in range(0, len(zip_bytes), block_size)]
    records.append((1, hashlib.sha256(zip_bytes).digest()))
    for index, (kind, contents) in enumerate(records):
        record = struct.pack("<QIBI", index, len(contents), kind, len(contents) + 32)
        aad = header + record
        inner = AESGCM(aes).encrypt(nonce(header, index), contents, aad)
        result += record + ChaCha20Poly1305(chacha).encrypt(nonce(header, index), inner, aad)
    return bytes(result)

def write_legacy_pse(payload):
    salt = os.urandom(16)
    header = b"PSEF\x01\x00\x00\x00" + struct.pack("<Q", len(payload)) + salt
    master = Argon2id(salt=salt, length=32, iterations=3, lanes=1, memory_cost=65536).derive(password)
    aes, chacha = (HKDF(algorithm=hashes.SHA256(), length=32, salt=salt, info=label).derive(master)
                   for label in (b"ParaSeal/PSE1/AES-256-GCM", b"ParaSeal/PSE1/ChaCha20-Poly1305"))
    result = bytearray(header)
    blocks = [payload[i:i + block_size] for i in range(0, len(payload), block_size)]
    for index, block in enumerate(blocks):
        field = struct.pack("<I", 0)
        nonce_bytes = b"PSE1" + struct.pack("<Q", index)
        aad = header + struct.pack("<Q", index) + field + b"\0"
        result += field + ChaCha20Poly1305(chacha).encrypt(nonce_bytes, AESGCM(aes).encrypt(nonce_bytes, block, aad), aad)
    index = len(blocks)
    nonce_bytes = b"PSE1" + struct.pack("<Q", index)
    aad = header + struct.pack("<Q", index) + struct.pack("<I", 0) + b"\1"
    digest = hashlib.sha256(payload).digest()
    result += ChaCha20Poly1305(chacha).encrypt(nonce_bytes, AESGCM(aes).encrypt(nonce_bytes, digest, aad), aad)
    return bytes(result)

def run(operation, source, destination, supplied=password, cancel=False, cancel_after=None):
    return api(operation, 6, os.fsencode(source), os.fsencode(destination), supplied, len(supplied),
               progress(lambda done, *_: int(cancel or (cancel_after is not None and done >= cancel_after))),
               stage(lambda *_: None), None)

with tempfile.TemporaryDirectory(prefix="paraseal-pskv1-") as temp:
    root = Path(temp)
    source, sealed, restored = root / "original.bin", root / "sealed.psk", root / "restored.bin"
    sample = random.Random(740).randbytes(600123)
    source.write_bytes(sample)
    assert run(3, source, sealed) == 0
    data = sealed.read_bytes()
    assert detect(os.fsencode(sealed)) == 1
    second_sealed = root / "second.psk"
    assert run(3, source, second_sealed) == 0
    second_header = second_sealed.read_bytes()[:80]
    assert data[32:48] != second_header[32:48] and data[48:64] != second_header[48:64]
    zip_bytes = read_independently(data)
    with zipfile.ZipFile(io.BytesIO(zip_bytes)) as archive:
        assert archive.read(source.name) == sample
    assert run(4, sealed, restored) == 0 and restored.read_bytes() == sample
    restored.unlink()
    restored.write_bytes(b"existing content")
    assert run(4, sealed, restored) == 3 and restored.read_bytes() == b"existing content"
    restored.unlink()
    assert run(4, sealed, restored, b"wrong password") == 8 and not restored.exists()
    for position in (12, 32, 48, 64, 80, 88, 92, 93, 97, len(data) - 1):
        changed = bytearray(data); changed[position] ^= 1; sealed.write_bytes(changed)
        assert run(4, sealed, restored) != 0 and not restored.exists(), position
    for changed in (data[:-1], data + b"extra"):
        sealed.write_bytes(changed)
        assert run(4, sealed, restored) != 0 and not restored.exists()
    sealed.write_bytes(data)
    assert run(4, sealed, restored, cancel_after=block_size) == 6 and not restored.exists()
    second = 80 + 17 + struct.unpack_from("<I", data, 93)[0]
    for changed in (data[:second] + data[80:second] + data[second:], data[:second] + data[second + 20:]):
        sealed.write_bytes(changed)
        assert run(4, sealed, restored) != 0 and not restored.exists()
    independent = write_independently(zip_bytes)
    sealed.write_bytes(independent)
    callback = progress(lambda *_: 0)
    assert legacy(4, 0, os.fsencode(sealed), os.fsencode(restored), password, len(password), callback, None) == 0
    assert restored.read_bytes() == sample
    restored.unlink()
    sealed.write_bytes(write_legacy_pse(sample))
    assert detect(os.fsencode(sealed)) == 0
    assert run(4, sealed, restored) == 0 and restored.read_bytes() == sample
    restored.unlink()
    assert run(3, source, restored, cancel=True) == 6 and not restored.exists()
    folder = root / "folder"
    (folder / "empty").mkdir(parents=True)
    (folder / "report.txt").write_bytes(sample)
    sealed.unlink()
    assert run(3, folder, sealed) == 0
    folder_out = root / "folder-restored"
    assert run(4, sealed, folder_out) == 0
    assert (folder_out / "folder" / "empty").is_dir()
    assert (folder_out / "folder" / "report.txt").read_bytes() == sample
    unsafe_zip = io.BytesIO()
    with zipfile.ZipFile(unsafe_zip, "w") as archive:
        archive.writestr("safe/", b"")
        archive.writestr("../outside.txt", b"unsafe")
    sealed.write_bytes(write_independently(unsafe_zip.getvalue()))
    unsafe_out = root / "unsafe-out"
    assert run(4, sealed, unsafe_out) != 0
    assert not unsafe_out.exists() and not (root / "outside.txt").exists()
    assert not list(root.glob(".ps-*.part"))
print("PSK v1 passed independent encode/decode, metadata, wrong-password, tampering and cancellation checks.")
