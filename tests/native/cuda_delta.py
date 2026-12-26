"""Compile the CUDA delta kernel and compare real device output with the CPU codec."""
import ctypes as ct
import os
from pathlib import Path

root = Path(__file__).resolve().parents[2]
cuda_root = os.environ.get("CUDA_PATH")
cuda_bin = os.environ.get("PARASEAL_CUDA_BIN")
if not cuda_bin and not cuda_root:
    raise SystemExit("Set CUDA_PATH or PARASEAL_CUDA_BIN to run the NVRTC test.")
runtime = Path(cuda_bin) if cuda_bin else Path(cuda_root) / "bin"
os.environ["PATH"] = str(runtime) + os.pathsep + os.environ.get("PATH", "")
with os.add_dll_directory(str(runtime)):
    builtins = ct.CDLL(str(runtime / "nvrtc-builtins64_129.dll"))
    nvrtc = ct.CDLL(str(runtime / "nvrtc64_120_0.dll"))
    driver = ct.WinDLL("nvcuda.dll")
    ptr, int_, size, dev = ct.c_void_p, ct.c_int, ct.c_size_t, ct.c_uint64

    def api(library, name, *signature):
        function = getattr(library, name)
        function.argtypes = signature
        function.restype = int_
        def call(*args):
            result = function(*args)
            if result:
                raise RuntimeError(f"{name} failed with status {result}")
        return call

    init = api(driver, "cuInit", ct.c_uint)
    init(0)
    device = int_()
    api(driver, "cuDeviceGet", ct.POINTER(int_), int_)(ct.byref(device), 0)
    attribute = api(driver, "cuDeviceGetAttribute", ct.POINTER(int_), int_, int_)
    major, minor = int_(), int_()
    attribute(ct.byref(major), 75, device)
    attribute(ct.byref(minor), 76, device)

    source = root / "backend" / "src" / "compression" / "techniques" / "delta_cuda.cu"
    program = ptr()
    api(nvrtc, "nvrtcCreateProgram", ct.POINTER(ptr), ct.c_char_p, ct.c_char_p, int_, ptr, ptr)(
        ct.byref(program), source.read_bytes(), b"delta_cuda.cu", 0, None, None)
    try:
        architecture = f"--gpu-architecture=sm_{major.value}{minor.value}".encode()
        options = (ct.c_char_p * 1)(architecture)
        try:
            api(nvrtc, "nvrtcCompileProgram", ptr, int_, ct.POINTER(ct.c_char_p))(program, 1, options)
        except RuntimeError as error:
            log_size = size()
            api(nvrtc, "nvrtcGetProgramLogSize", ptr, ct.POINTER(size))(program, ct.byref(log_size))
            log = ct.create_string_buffer(log_size.value)
            api(nvrtc, "nvrtcGetProgramLog", ptr, ptr)(program, log)
            raise RuntimeError(f"{error}: {log.value.decode(errors='replace')}") from error
        length = size()
        api(nvrtc, "nvrtcGetCUBINSize", ptr, ct.POINTER(size))(program, ct.byref(length))
        cubin = ct.create_string_buffer(length.value)
        api(nvrtc, "nvrtcGetCUBIN", ptr, ptr)(program, cubin)
    finally:
        api(nvrtc, "nvrtcDestroyProgram", ct.POINTER(ptr))(ct.byref(program))

    context = ptr()
    api(driver, "cuCtxCreate_v2", ct.POINTER(ptr), ct.c_uint, int_)(ct.byref(context), 0, device)
    try:
        module, kernel = ptr(), ptr()
        api(driver, "cuModuleLoadData", ct.POINTER(ptr), ptr)(ct.byref(module), cubin)
        api(driver, "cuModuleGetFunction", ct.POINTER(ptr), ptr, ct.c_char_p)(
            ct.byref(kernel), module, b"paraseal_delta")
        allocate = api(driver, "cuMemAlloc_v2", ct.POINTER(dev), size)
        first, second = dev(), dev()
        payload = bytes((index * 7 + index // 19) & 255 for index in range(262147))
        allocate(ct.byref(first), len(payload))
        allocate(ct.byref(second), len(payload))
        api(driver, "cuMemcpyHtoD_v2", dev, ptr, size)(first, ct.c_char_p(payload), len(payload))
        count = ct.c_uint(len(payload))
        arguments = (ptr * 3)(ct.addressof(first), ct.addressof(second), ct.addressof(count))
        launch = api(driver, "cuLaunchKernel", ptr, *([ct.c_uint] * 7), ptr, ptr, ptr)
        launch(kernel, (len(payload) + 127) // 128, 1, 1, 128, 1, 1, 0, None, arguments, None)
        output = ct.create_string_buffer(len(payload))
        api(driver, "cuMemcpyDtoH_v2", ptr, dev, size)(output, second, len(payload))
        expected = bytes((byte - previous) & 255 for byte, previous in zip(payload, b"\0" + payload))
        assert output.raw == expected
        print(f"CUDA Delta verified on compute capability {major.value}.{minor.value}: {len(payload):,} bytes.")
    finally:
        api(driver, "cuCtxDestroy_v2", ptr)(context)

