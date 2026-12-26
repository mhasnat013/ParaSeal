using System.Diagnostics;
using System.Globalization;
using System.Text;

namespace ParaSeal.Desktop.Features.Archives;

internal readonly record struct MpiProgress(ulong Done, ulong Total, int Ranks, int ReportingRanks, string Stage);

internal static class MpiZipJob
{
    private static string Worker => Path.Combine(AppContext.BaseDirectory, "paraseal_mpi_zip.exe");
    private static string FolderWorker => Path.Combine(AppContext.BaseDirectory, "paraseal_mpi_folder_zip.exe");

    private static string? Launcher
    {
        get
        {
            string? directory = Environment.GetEnvironmentVariable("MSMPI_BIN");
            string candidate = Path.Combine(string.IsNullOrWhiteSpace(directory)
                ? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "Microsoft MPI", "Bin")
                : directory, "mpiexec.exe");
            return File.Exists(candidate) ? candidate : null;
        }
    }

    public static bool Available => OperatingSystem.IsWindows() && File.Exists(Worker) &&
                                    SupportsPath(Worker) && Launcher is not null;
    public static bool FolderAvailable => OperatingSystem.IsWindows() && File.Exists(FolderWorker) &&
                                          SupportsPath(FolderWorker) && Launcher is not null;
    public static bool SupportsPath(string path) => path.All(character => character is >= ' ' and <= '~');
    public static int RankCount => Math.Clamp(Environment.ProcessorCount - 1, 2, 4);

    public static ulong AvailableStorage(string path)
    {
        try
        {
            string? root = Path.GetPathRoot(Path.GetFullPath(path));
            if (string.IsNullOrEmpty(root)) return 0;
            long available = new DriveInfo(root).AvailableFreeSpace;
            return available > 0 ? (ulong)available : 0;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or ArgumentException or NotSupportedException)
        {
            return 0;
        }
    }

    public static async Task Run(string source, string destination, ulong inputSize, int level,
                                 IProgress<MpiProgress> progress, IProgress<string> activity,
                                 CancellationToken cancellation, bool folder = false)
    {
        string? launcher = Launcher;
        string worker = folder ? FolderWorker : Worker;
        if (launcher is null || !File.Exists(worker) || !SupportsPath(worker)) throw new IOException("MPI is not installed or the MPI ZIP worker is missing.");
        if (!SupportsPath(source) || !SupportsPath(destination))
            throw new IOException("MPI ZIP currently requires ASCII paths. Choose automatic or sequential mode for Unicode paths.");
        cancellation.ThrowIfCancellationRequested();
        int ranks = RankCount;
        string eventName = @"Local\ParaSeal-MPI-" + Guid.NewGuid().ToString("N");
        using var signal = new EventWaitHandle(false, EventResetMode.ManualReset, eventName);
        using var registration = cancellation.Register(() => signal.Set());
        var start = new ProcessStartInfo(launcher)
        {
            UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardOutput = true, RedirectStandardError = true,
            WorkingDirectory = AppContext.BaseDirectory
        };
        string? temporaryDirectory = Path.GetDirectoryName(destination);
        if (!string.IsNullOrEmpty(temporaryDirectory))
        {
            start.Environment["TMP"] = temporaryDirectory;
            start.Environment["TEMP"] = temporaryDirectory;
        }
        foreach (string value in new[] { "-n", ranks.ToString(CultureInfo.InvariantCulture), worker,
                                        source, destination, level.ToString(CultureInfo.InvariantCulture), eventName })
            start.ArgumentList.Add(value);
        using var process = Process.Start(start) ?? throw new IOException("Could not start the MPI ZIP worker.");
        var errors = new StringBuilder();
        ulong[] completed = new ulong[ranks];
        ulong[] totals = new ulong[ranks];
        bool[] reporting = new bool[ranks];
        ulong AggregateTotal()
        {
            if (!folder) return inputSize;
            ulong value = 0;
            foreach (ulong total in totals) value = value > ulong.MaxValue - total ? ulong.MaxValue : value + total;
            return value;
        }
        async Task ReadOutput()
        {
            string? line;
            while ((line = await process.StandardOutput.ReadLineAsync()) is not null)
            {
                string[] fields = line.Split(',');
                if (fields.Length == 5 && fields[0] == "PSMPI" && fields[1] == "PROGRESS" &&
                    int.TryParse(fields[2], NumberStyles.None, CultureInfo.InvariantCulture, out int rank) &&
                    rank >= 0 && rank < ranks &&
                    ulong.TryParse(fields[3], NumberStyles.None, CultureInfo.InvariantCulture, out ulong done) &&
                    ulong.TryParse(fields[4], NumberStyles.None, CultureInfo.InvariantCulture, out ulong total) && done <= total)
                {
                    completed[rank] = Math.Max(completed[rank], done);
                    totals[rank] = total;
                    reporting[rank] = true;
                    ulong sum = 0;
                    foreach (ulong value in completed) sum = sum > ulong.MaxValue - value ? ulong.MaxValue : sum + value;
                    ulong aggregateTotal = AggregateTotal();
                    progress.Report(new MpiProgress(Math.Min(sum, aggregateTotal), aggregateTotal, ranks, reporting.Count(value => value), "compressing"));
                }
                else if (line == "PSMPI,STAGE,ASSEMBLE") progress.Report(new MpiProgress(AggregateTotal(), AggregateTotal(), ranks, reporting.Count(value => value), "assembling"));
                else if (line == "PSMPI,STAGE,PUBLISH") progress.Report(new MpiProgress(AggregateTotal(), AggregateTotal(), ranks, reporting.Count(value => value), "publishing"));
                else if (line.StartsWith("rank ", StringComparison.Ordinal)) activity.Report(line);
            }
        }
        async Task ReadErrors()
        {
            string? line;
            while ((line = await process.StandardError.ReadLineAsync()) is not null)
                if (errors.Length < 4096) errors.AppendLine(line);
        }
        await Task.WhenAll(ReadOutput(), ReadErrors(), process.WaitForExitAsync());
        if (process.ExitCode == 2) throw new OperationCanceledException(cancellation);
        if (process.ExitCode != 0)
            throw new IOException(errors.Length == 0 ? $"MPI ZIP failed (exit {process.ExitCode})." : errors.ToString().Trim());
    }
}
