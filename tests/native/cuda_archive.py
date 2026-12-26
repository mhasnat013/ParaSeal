"""Exercise the GPU Delta/RLE path and CPU restoration on a real CUDA device."""
import ctypes as ct
import os
from pathlib import Path
import random
import sys
import tempfile

library = ct.CDLL(str(Path(sys.argv[1]).resolve()))
library.ps_cuda_available.restype = ct.c_int
library.ps_cuda_rle_completed_blocks.restype = ct.c_uint64
library.ps_cuda_uploaded_bytes.restype = ct.c_uint64
library.ps_cuda_downloaded_bytes.restype = ct.c_uint64
progress = ct.CFUNCTYPE(ct.c_int, ct.c_uint64, ct.c_uint64, ct.c_void_p)
secure = library.ps_secure_archive_file
secure.argtypes = [ct.c_int, ct.c_int, ct.c_char_p, ct.c_char_p, ct.c_char_p, ct.c_uint32,
                   progress, ct.c_void_p]
secure.restype = ct.c_int
if not library.ps_cuda_available():
    raise SystemExit("No compatible CUDA device available for this hardware test.")

password = b"cuda round trip"
callback = progress(lambda *_: 0)
rng = random.Random(742)
samples = [bytes(range(256)) * 4096, rng.randbytes(1024 * 1024 + 131),
           (b"AAAABCCCDDEEEEEEEEEFG" * 70000) + rng.randbytes(4096)]
with tempfile.TemporaryDirectory(prefix="paraseal-cuda-") as temp:
    root = Path(temp)
    for index, payload in enumerate(samples):
        source, archive, restored = root / f"source-{index}", root / f"sealed-{index}", root / f"restored-{index}"
        source.write_bytes(payload)
        before = library.ps_cuda_rle_completed_blocks()
        uploaded_before = library.ps_cuda_uploaded_bytes()
        downloaded_before = library.ps_cuda_downloaded_bytes()
        assert secure(3, 3, os.fsencode(source), os.fsencode(archive), password, len(password), callback, None) == 0
        after = library.ps_cuda_rle_completed_blocks()
        assert after > before, "GPU RLE did not execute; CPU fallback was used"
        uploaded_after = library.ps_cuda_uploaded_bytes()
        downloaded_after = library.ps_cuda_downloaded_bytes()
        assert uploaded_after > uploaded_before, "GPU upload was not recorded"
        assert downloaded_after > downloaded_before, "GPU download was not recorded"
        assert secure(4, 0, os.fsencode(archive), os.fsencode(restored), password, len(password), callback, None) == 0
        assert library.ps_cuda_uploaded_bytes() == uploaded_after, "CPU restore unexpectedly reported GPU upload"
        assert library.ps_cuda_downloaded_bytes() == downloaded_after, "CPU restore unexpectedly reported GPU download"
        assert restored.read_bytes() == payload
        print(f"GPU Delta and RLE round trip {index + 1}: {after - before} blocks", flush=True)
print("Verified CUDA Delta/RLE archives restore correctly on the CPU.")
