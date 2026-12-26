# ParaSeal PDC

ParaSeal creates and restores ZIP archives and password-protected PSK containers on Windows x64. It preserves nested folders and empty directories. The Avalonia desktop calls a C17 library and can launch local Microsoft MPI workers.

## Build and run

Use PowerShell from the repository root. Install the .NET 10 SDK, Python 3, CMake, Ninja and a UCRT64 GCC toolchain with OpenMP, Pthreads, pkg-config, zlib, libarchive and OpenSSL 3.2 or later. Put the tools on PATH. For a custom CMake and Ninja bundle set PARASEAL_BUILD_TOOLS to a directory containing cmake/data/bin/cmake.exe and bin/ninja.exe.

~~~powershell
.\scripts\build-windows.ps1 -Publish
.\build\desktop\ParaSeal.Desktop.exe
~~~

The script builds the native engine and runs configured tests before publishing. For local MPI install the Microsoft MPI runtime and SDK and use the following build command instead.

~~~powershell
.\scripts\build-windows.ps1 -WithMpi -Publish
~~~

## Try a round trip

1. Create a temporary folder containing a text file and an empty subdirectory.
2. Choose Compress, add the folder and select an unused ZIP destination outside the input.
3. Choose Decompress and extract to a fresh location. Compare the file contents and directory layout.
4. Repeat with Encrypt and Decrypt using a test password. Keep the original until you verify the restored data.

## Execution paths

| Operation | Support |
| --- | --- |
| CPU ZIP | General file and folder compression and extraction |
| MPI ZIP | Local file and folder creation on supported ASCII paths |
| CUDA ZIP | Experimental single-file encoder and matching decoder on compatible NVIDIA hardware |
| PSK v1 | CPU ZIP followed by authenticated record protection |
| Transitional records | Separate OpenMP, Pthreads and optional forward CUDA transformations |

Automatic ZIP scheduling considers CPU load, size, available memory, storage and MPI availability. CUDA ZIP requires manual selection. Use the CPU reader for general ZIPs. The custom protection format has no external security audit.

## Tests and source

Run `ctest --preset windows-cpu -N` to list configured checks. Use `ctest --preset windows-cpu --output-on-failure` to run them. Standalone NVRTC experiments expect compatible CUDA 12.9 DLLs under CUDA_PATH/bin or PARASEAL_CUDA_BIN.

- backend/src/archive implements ZIP, staging, block processing and MPI workers.
- backend/src/security implements PSK and key derivation.
- backend/src/compression/techniques contains CPU transforms and GPU kernel sources.
- frontend/ParaSeal.Desktop holds the UI and interop layer.
- tests includes native, MPI and desktop checks.
