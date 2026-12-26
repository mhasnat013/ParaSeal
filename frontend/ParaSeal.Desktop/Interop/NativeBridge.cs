using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using ParaSeal.Desktop.Features.Workspace;

namespace ParaSeal.Desktop.Interop;

internal enum ArchiveOperation { Compress = 1, Decompress, Encrypt, Decrypt }
internal enum ExecutionProvider { Sequential, OpenMP, Pthreads, CUDA, MPI }
internal enum ArchiveStage { Keys, Read, Authenticate, Transform, Seal, Write, Verify, Publish, Zip, Extract }
internal enum NativeStatus { Ok, InvalidPath, Io, Exists, Unsupported, Corrupt, Cancelled, Memory, Authentication, InvalidPassword }

internal static class NativeBridge
{
    private const string Library = "paraseal_native";
    public const ulong Publishing = ulong.MaxValue;

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int EntryCallback(nint name, ulong size, EntryKind kind, nint context);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate int ProgressCallback(ulong completed, ulong total, nint context);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    private delegate void StageCallback(ArchiveStage stage, nint context);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint ps_abi_version();

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern NativeStatus ps_inspect(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, out ulong bytes, out EntryKind kind);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern NativeStatus ps_list_directory(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, EntryCallback callback, nint context);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern NativeStatus ps_measure_folder([MarshalAs(UnmanagedType.LPUTF8Str)] string? path,
        out ulong bytes, out ulong files, out int asciiPaths, ProgressCallback? callback, nint context);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern NativeStatus ps_observed_archive_configured(ArchiveOperation operation, ExecutionProvider provider, int compressionLevel,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string source, [MarshalAs(UnmanagedType.LPUTF8Str)] string destination,
        [In] byte[]? password, uint passwordLength, ProgressCallback callback, StageCallback stage, nint context);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern NativeStatus ps_observed_psk_v1(ArchiveOperation operation, int compressionLevel,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string source, [MarshalAs(UnmanagedType.LPUTF8Str)] string destination,
        [In] byte[]? password, uint passwordLength, ProgressCallback callback, StageCallback stage, nint context);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern int ps_is_psk_v1([MarshalAs(UnmanagedType.LPUTF8Str)] string source);

    public static bool IsPskV1(string source) => ps_is_psk_v1(source) == 1;

    public static void VerifyAbi()
    {
        if (ps_abi_version() != 1) throw new InvalidOperationException("The installed ParaSeal engine has an incompatible version.");
        _ = ActivityBridge.ps_recommend_zip_provider(0, 0, 0, 0, 0);
        _ = ActivityBridge.ps_recommend_zip_provider_with_load(0, 0, 0, 0, 0, uint.MaxValue);
        _ = ActivityBridge.ps_cuda_uploaded_bytes();
        _ = ActivityBridge.ps_cuda_downloaded_bytes();
        _ = ActivityBridge.ps_cuda_deflate_completed_chunks();
        _ = ActivityBridge.ps_cuda_inflate_completed_chunks();
        _ = ps_measure_folder(null, out _, out _, out _, null, 0);
    }

    public static (ulong Bytes, ulong Files, bool AsciiPaths) MeasureFolder(string path, CancellationToken cancellation)
    {
        ProgressCallback callback = (_, _, _) => cancellation.IsCancellationRequested ? 1 : 0;
        var status = ps_measure_folder(path, out ulong bytes, out ulong files, out int ascii, callback, 0);
        Check(status);
        return (bytes, files, ascii != 0);
    }

    public static FileEntry Inspect(string path)
    {
        Check(ps_inspect(path, out var bytes, out var kind));
        var name = Path.GetFileName(Path.TrimEndingDirectorySeparator(path));
        return new(string.IsNullOrEmpty(name) ? path : name, path, bytes, kind);
    }

    public static IReadOnlyList<FileEntry> ListDirectory(string folder, CancellationToken cancellation)
    {
        List<FileEntry> entries = [];
        Exception? callbackError = null;
        var status = ps_list_directory(folder, (name, size, kind, _) =>
        {
            if (cancellation.IsCancellationRequested) return 1;
            try
            {
                var item = Marshal.PtrToStringUTF8(name) ?? throw new IOException("Missing directory entry name.");
                entries.Add(new(item, Path.Combine(folder, item), size, kind));
                return 0;
            }
            catch (Exception error)
            {
                callbackError = error;
                return 1;
            }
        }, 0);
        if (callbackError is not null) throw callbackError;
        Check(status);
        return entries;
    }

    public static void Run(ArchiveOperation operation, ExecutionProvider provider, int compressionLevel, string source, string destination,
                           string? password, IProgress<(ulong Done, ulong Total)> progress, IProgress<ArchiveStage> activity,
                           CancellationToken cancellation, bool pskV1)
    {
        long lastUpdate = -100;
        var timer = System.Diagnostics.Stopwatch.StartNew();
        Exception? callbackError = null;
        ProgressCallback report = (done, total, _) =>
        {
            if (cancellation.IsCancellationRequested) return 1;
            try
            {
                if (done == 0 || done == total || done == Publishing || timer.ElapsedMilliseconds - lastUpdate >= 100)
                {
                    lastUpdate = timer.ElapsedMilliseconds;
                    progress.Report((done, total));
                }
                return 0;
            }
            catch (Exception error)
            {
                callbackError = error;
                return 1;
            }
        };

        StageCallback stage = (step, _) =>
        {
            try { activity.Report(step); }
            catch (Exception error) { callbackError = error; }
        };
        byte[]? bytes = password is null ? null : Encoding.UTF8.GetBytes(password);
        NativeStatus status;
        try
        {
            status = pskV1 && operation == ArchiveOperation.Encrypt
                ? ps_observed_psk_v1(operation, compressionLevel, source, destination, bytes,
                                     (uint)(bytes?.Length ?? 0), report, stage, 0)
                : ps_observed_archive_configured(operation, provider, compressionLevel, source, destination, bytes,
                                                 (uint)(bytes?.Length ?? 0), report, stage, 0);
        }
        finally
        {
            if (bytes is not null) CryptographicOperations.ZeroMemory(bytes);
        }
        if (callbackError is not null) throw callbackError;
        if (status == NativeStatus.Unsupported && operation == ArchiveOperation.Compress && provider == ExecutionProvider.CUDA)
            throw new IOException("CUDA ZIP could not start on this device or driver. Choose Automatic to use an available CPU or MPI path.");
        if (status == NativeStatus.Unsupported && operation == ArchiveOperation.Decompress && provider == ExecutionProvider.CUDA)
            throw new IOException("GPU restore supports ZIP files made by the current GPU ZIP encoder. Choose Automatic for other ZIPs or unsupported devices.");
        Check(status);
    }

    private static void Check(NativeStatus status)
    {
        if (status == NativeStatus.Ok) return;
        if (status == NativeStatus.Cancelled) throw new OperationCanceledException();
        throw new IOException(status switch
        {
            NativeStatus.InvalidPath => "ParaSeal could not find or open that path.",
            NativeStatus.Exists => "An item already exists at the output path. Choose a different name.",
            NativeStatus.Unsupported => "The selected input, archive format, or execution mode is not supported for this operation.",
            NativeStatus.Corrupt => "The archive is incomplete, damaged, or uses an unsupported format.",
            NativeStatus.Authentication => "Authentication failed. Check the password and archive.",
            NativeStatus.InvalidPassword => "Enter a password between 1 and 1,024 UTF-8 bytes.",
            NativeStatus.Memory => "ParaSeal could not allocate its working buffers.",
            _ => "Windows could not complete the file operation. Check access permissions and available disk space."
        });
    }
}
