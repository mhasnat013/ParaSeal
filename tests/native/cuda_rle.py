"""Run the packaged CUDA RLE kernel on adversarial segment boundaries."""
import ctypes as ct
from pathlib import Path
import random

driver = ct.WinDLL("nvcuda.dll")
ptr, integer, size, deviceptr = ct.c_void_p, ct.c_int, ct.c_size_t, ct.c_uint64

def api(name, *signature):
    function = getattr(driver, name)
    function.argtypes = signature
    function.restype = integer
    def call(*args):
        result = function(*args)
        if result:
            raise RuntimeError(f"{name} failed with CUDA status {result}")
    return call

api("cuInit", ct.c_uint)(0)
device = integer()
api("cuDeviceGet", ct.POINTER(integer), integer)(ct.byref(device), 0)
context = ptr()
api("cuCtxCreate_v2", ct.POINTER(ptr), ct.c_uint, integer)(ct.byref(context), 0, device)
try:
    ptx = (Path(__file__).resolve().parents[2] / "backend/src/compression/techniques/rle_cuda.ptx").read_bytes() + b"\0"
    module, kernel = ptr(), ptr()
    api("cuModuleLoadData", ct.POINTER(ptr), ptr)(ct.byref(module), ct.c_char_p(ptx))
    api("cuModuleGetFunction", ct.POINTER(ptr), ptr, ct.c_char_p)(ct.byref(kernel), module, b"paraseal_rle_segments")
    allocate = api("cuMemAlloc_v2", ct.POINTER(deviceptr), size)
    upload = api("cuMemcpyHtoD_v2", deviceptr, ptr, size)
    download = api("cuMemcpyDtoH_v2", ptr, deviceptr, size)
    launch = api("cuLaunchKernel", ptr, *([ct.c_uint] * 7), ptr, ptr, ptr)
    first, segments, lengths = deviceptr(), deviceptr(), deviceptr()
    capacity = 256 * 1024
    chunks = capacity // 128
    allocate(ct.byref(first), capacity)
    allocate(ct.byref(segments), chunks * 129)
    allocate(ct.byref(lengths), chunks * 4)
    rng = random.Random(451)
    cases = [b"x", b"a" * 127, b"a" * 128, b"a" * 129,
             b"aabbb" * 83, bytes(range(256)) * 1024,
             b"z" * capacity, rng.randbytes(capacity)]
    for _ in range(100):
        data = bytearray()
        while len(data) < 8192:
            if rng.randrange(2):
                data.extend(bytes([rng.randrange(256)]) * rng.randrange(1, 180))
            else:
                data.extend(rng.randbytes(rng.randrange(1, 180)))
        cases.append(bytes(data[:rng.randrange(1, 8193)]))
    for sample in cases:
        count = (len(sample) + 127) // 128
        upload(first, ct.c_char_p(sample), len(sample))
        length = ct.c_uint(len(sample))
        arguments = (ptr * 4)(ct.addressof(first), ct.addressof(segments), ct.addressof(lengths), ct.addressof(length))
        launch(kernel, (count + 127) // 128, 1, 1, 128, 1, 1, 0, None, arguments, None)
        sizes = (ct.c_uint32 * count)()
        output = ct.create_string_buffer(count * 129)
        download(sizes, lengths, count * 4)
        download(output, segments, len(output))
        encoded = b"".join(output.raw[index * 129:index * 129 + sizes[index]] for index in range(count))
        decoded = bytearray()
        pos = 0
        while pos < len(encoded):
            control = encoded[pos]; pos += 1
            amount = (control & 127) + 1
            if control & 128:
                decoded.extend(encoded[pos:pos + 1] * amount); pos += 1
            else:
                decoded.extend(encoded[pos:pos + amount]); pos += amount
        assert all(1 <= size <= 129 for size in sizes)
        assert decoded == sample, f"RLE mismatch for {len(sample)} bytes"
    print(f"CUDA RLE verified on {len(cases)} inputs including 128-byte boundaries and {capacity:,} byte blocks.")
finally:
    api("cuCtxDestroy_v2", ptr)(context)
