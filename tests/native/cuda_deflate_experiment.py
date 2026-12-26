"""Validate the experimental CUDA Deflate chunks on a real NVIDIA device.

This is not a production ZIP path. It requires the external NVRTC toolkit.
"""
import ctypes as ct
import os
from pathlib import Path
import random
import struct
import zipfile
import zlib
from io import BytesIO

root = Path(__file__).resolve().parents[2]
cuda_root = os.environ.get("CUDA_PATH")
cuda_bin = os.environ.get("PARASEAL_CUDA_BIN")
if not cuda_bin and not cuda_root:
    raise SystemExit("Set CUDA_PATH or PARASEAL_CUDA_BIN to run the NVRTC test.")
runtime = Path(cuda_bin) if cuda_bin else Path(cuda_root) / "bin"
ptr, integer, size, deviceptr = ct.c_void_p, ct.c_int, ct.c_size_t, ct.c_uint64

def api(library, name, *signature):
    function = getattr(library, name)
    function.argtypes, function.restype = signature, integer
    def call(*args):
        status = function(*args)
        if status:
            raise RuntimeError(f'{name} failed with status {status}')
    return call

def verify_zip(raw, plain):
    name = b'test.bin'
    crc = zlib.crc32(plain)
    local = struct.pack('<IHHHHHIIIHH', 0x04034b50, 20, 0, 8, 0, 0, crc, len(raw), len(plain), len(name), 0) + name
    central = struct.pack('<IHHHHHHIIIHHHHHII', 0x02014b50, 20, 20, 0, 8, 0, 0, crc, len(raw), len(plain), len(name), 0, 0, 0, 0, 0, 0) + name
    end = struct.pack('<IHHHHIIH', 0x06054b50, 0, 0, 1, 1, len(central), len(local) + len(raw), 0)
    with zipfile.ZipFile(BytesIO(local + raw + central + end)) as archive:
        assert archive.read('test.bin') == plain
        assert archive.testzip() is None

with os.add_dll_directory(str(runtime)):
    builtins = ct.CDLL(str(runtime / 'nvrtc-builtins64_129.dll'))
    nvrtc = ct.CDLL(str(runtime / 'nvrtc64_120_0.dll'))
    driver = ct.WinDLL('nvcuda.dll')
    api(driver, 'cuInit', ct.c_uint)(0)
    device = integer()
    api(driver, 'cuDeviceGet', ct.POINTER(integer), integer)(ct.byref(device), 0)
    attribute = api(driver, 'cuDeviceGetAttribute', ct.POINTER(integer), integer, integer)
    major, minor = integer(), integer()
    attribute(ct.byref(major), 75, device)
    attribute(ct.byref(minor), 76, device)
    source = (root / 'backend/src/compression/techniques/deflate_cuda.cu').read_bytes()
    program = ptr()
    api(nvrtc, 'nvrtcCreateProgram', ct.POINTER(ptr), ct.c_char_p, ct.c_char_p, integer, ptr, ptr)(ct.byref(program), source, b'deflate_cuda.cu', 0, None, None)
    try:
        options = (ct.c_char_p * 1)(f'--gpu-architecture=sm_{major.value}{minor.value}'.encode())
        try:
            api(nvrtc, 'nvrtcCompileProgram', ptr, integer, ct.POINTER(ct.c_char_p))(program, 1, options)
        except RuntimeError as error:
            length = size()
            api(nvrtc, 'nvrtcGetProgramLogSize', ptr, ct.POINTER(size))(program, ct.byref(length))
            log = ct.create_string_buffer(length.value)
            api(nvrtc, 'nvrtcGetProgramLog', ptr, ptr)(program, log)
            raise RuntimeError(f'{error}: {log.value.decode(errors="replace")}') from error
        length = size()
        api(nvrtc, 'nvrtcGetCUBINSize', ptr, ct.POINTER(size))(program, ct.byref(length))
        cubin = ct.create_string_buffer(length.value)
        api(nvrtc, 'nvrtcGetCUBIN', ptr, ptr)(program, cubin)
    finally:
        api(nvrtc, 'nvrtcDestroyProgram', ct.POINTER(ptr))(ct.byref(program))
    context = ptr()
    api(driver, 'cuCtxCreate_v2', ct.POINTER(ptr), ct.c_uint, integer)(ct.byref(context), 0, device)
    try:
        module, kernel, decoder = ptr(), ptr(), ptr()
        api(driver, 'cuModuleLoadData', ct.POINTER(ptr), ptr)(ct.byref(module), cubin)
        api(driver, 'cuModuleGetFunction', ct.POINTER(ptr), ptr, ct.c_char_p)(ct.byref(kernel), module, b'paraseal_deflate_chunks')
        api(driver, 'cuModuleGetFunction', ct.POINTER(ptr), ptr, ct.c_char_p)(ct.byref(decoder), module, b'paraseal_inflate_chunks')
        allocate = api(driver, 'cuMemAlloc_v2', ct.POINTER(deviceptr), size)
        upload = api(driver, 'cuMemcpyHtoD_v2', deviceptr, ptr, size)
        download = api(driver, 'cuMemcpyDtoH_v2', ptr, deviceptr, size)
        launch = api(driver, 'cuLaunchKernel', ptr, *([ct.c_uint] * 7), ptr, ptr, ptr)
        capacity, stride, chunk_size = 256 * 1024, 1184, 1024
        max_chunks = capacity // chunk_size
        first, chunks, lengths = deviceptr(), deviceptr(), deviceptr()
        allocate(ct.byref(first), capacity)
        allocate(ct.byref(chunks), max_chunks * stride)
        allocate(ct.byref(lengths), max_chunks * 4)
        rng = random.Random(5749)
        cases = [b'', b'a', b'a' * 3, b'a' * 258, b'a' * 1023, b'a' * 1024,
                 b'a' * 1025, b'\xff' * capacity, bytes(range(256)) * 1024,
                 rng.randbytes(capacity)]
        cases += [rng.randbytes(n) for n in (2, 3, 127, 128, 1023, 1024, 1025, 8193)]
        for _ in range(64):
            data = bytearray()
            while len(data) < 8193:
                if rng.randrange(2):
                    data.extend(bytes([rng.randrange(256)]) * rng.randrange(1, 300))
                else:
                    data.extend(rng.randbytes(rng.randrange(1, 300)))
            cases.append(bytes(data[:rng.randrange(1, 8194)]))
        for data in cases:
            count = (len(data) + chunk_size - 1) // chunk_size
            if count:
                upload(first, ct.c_char_p(data), len(data))
                input_length = ct.c_uint(len(data))
                args = (ptr * 4)(ct.addressof(first), ct.addressof(chunks), ct.addressof(lengths), ct.addressof(input_length))
                launch(kernel, (count + 127) // 128, 1, 1, 128, 1, 1, 0, None, args, None)
                sizes = (ct.c_uint32 * count)()
                encoded = ct.create_string_buffer(count * stride)
                download(sizes, lengths, count * 4)
                download(encoded, chunks, len(encoded))
                assert all(1 <= n <= stride for n in sizes)
                raw = b''.join(encoded.raw[i * stride:i * stride + sizes[i]] for i in range(count))
                chunk_count = ct.c_uint(count)
                decode_args = (ptr * 4)(ct.addressof(chunks), ct.addressof(lengths), ct.addressof(first), ct.addressof(chunk_count))
                launch(decoder, (count + 127) // 128, 1, 1, 128, 1, 1, 0, None, decode_args, None)
                decoded_sizes = (ct.c_uint32 * count)()
                decoded = ct.create_string_buffer(count * chunk_size)
                download(decoded_sizes, lengths, count * 4)
                download(decoded, first, len(decoded))
                assert list(decoded_sizes) == [min(chunk_size, len(data) - i * chunk_size) for i in range(count)]
                assert decoded.raw[:len(data)] == data
            else:
                raw = b''
            raw += b'\x01\x00\x00\xff\xff' # Final empty stored block.
            assert zlib.decompress(raw, -15) == data
            verify_zip(raw, data)
            if len(data) == capacity and data[:1] == b'\xff': assert len(raw) < len(data) // 5
        print(f'Experimental CUDA Deflate/Inflate: {len(cases)} cases passed GPU, zlib and ZIP readers on sm_{major.value}{minor.value}.')
    finally:
        api(driver, 'cuCtxDestroy_v2', ptr)(context)
