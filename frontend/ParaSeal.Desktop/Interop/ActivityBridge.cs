using System.Runtime.InteropServices;

namespace ParaSeal.Desktop.Interop;

[StructLayout(LayoutKind.Sequential)]
internal struct ActivitySample
{
    public ulong SystemTotal, SystemIdle, ProcessCpu;
    public uint LogicalProcessors, ProcessThreads, ActiveWorkers, PeakWorkers;
}

internal static class ActivityBridge
{
    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern int ps_read_activity(out ActivitySample sample);

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    private static extern int ps_cuda_available();

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern ulong ps_cuda_completed_blocks();

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern ulong ps_cuda_rle_completed_blocks();

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern ulong ps_cuda_deflate_completed_chunks();

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern ulong ps_cuda_inflate_completed_chunks();

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern ulong ps_cuda_uploaded_bytes();

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern ulong ps_cuda_downloaded_bytes();

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int ps_memory_activity(out ulong total, out ulong available);

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int ps_recommend_provider(ArchiveOperation operation, ulong inputBytes,
                                                       uint logicalProcessors, ulong availableMemory,
                                                       int cudaAvailable);

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int ps_recommend_zip_provider(ulong inputBytes, uint logicalProcessors,
                                                        ulong availableMemory, ulong availableStorage,
                                                        int mpiAvailable);

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern int ps_recommend_zip_provider_with_load(ulong inputBytes, uint logicalProcessors,
        ulong availableMemory, ulong availableStorage, int mpiAvailable, uint cpuBasisPoints);

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern nint ps_core_activity_open();

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern uint ps_core_activity_read(nint handle, [Out] double[] values, uint capacity);

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    internal static extern void ps_core_activity_close(nint handle);

    public static bool HasCudaDevice() => ps_cuda_available() != 0;
    public static ActivitySample? Read() => ps_read_activity(out var sample) == 0 ? sample : null;
}

