using System.IO.Compression;
using System.Security.Cryptography;
using ParaSeal.Desktop.Features.Archives;

if (!MpiZipJob.Available) throw new Exception("MPI worker or Microsoft MPI is unavailable.");
string parent = Path.GetFullPath(AppContext.BaseDirectory);
string root = Path.GetFullPath(Path.Combine(parent, "mpi-harness-" + Guid.NewGuid().ToString("N")));
if (!string.Equals(Path.GetDirectoryName(root), parent.TrimEnd(Path.DirectorySeparatorChar), StringComparison.OrdinalIgnoreCase))
    throw new Exception("Scratch directory is outside the harness directory.");
Directory.CreateDirectory(root);
try
{
    string source = Path.Combine(root, "source.bin"), output = Path.Combine(root, "result.zip");
    byte[] data = new byte[4 * 1024 * 1024 + 17];
    new Random(551).NextBytes(data);
    await File.WriteAllBytesAsync(source, data);
    int reported = 0;
    bool assembled = false;
    var progress = new InlineProgress<MpiProgress>(value =>
    {
        reported = Math.Max(reported, value.ReportingRanks);
        assembled |= value.Stage == "assembling";
        if (value.Done > value.Total) throw new Exception("Invalid MPI progress.");
    });
    await MpiZipJob.Run(source, output, (ulong)data.Length, 6, progress, new InlineProgress<string>(_ => { }), CancellationToken.None);
    using (var zip = ZipFile.OpenRead(output))
    {
        if (zip.Entries.Count != 1 || zip.Entries[0].FullName != "source.bin") throw new Exception("Unexpected ZIP entry.");
        using var stream = zip.Entries[0].Open();
        if (!SHA256.HashData(stream).SequenceEqual(SHA256.HashData(data))) throw new Exception("ZIP content differs.");
    }
    if (reported != MpiZipJob.RankCount || !assembled) throw new Exception("MPI rank or assembly progress missing.");
    byte[] originalArchive = await File.ReadAllBytesAsync(output);
    try
    {
        await MpiZipJob.Run(source, output, (ulong)data.Length, 6, progress, new InlineProgress<string>(_ => { }), CancellationToken.None);
        throw new Exception("Existing output was accepted.");
    }
    catch (IOException) { }
    if (!(await File.ReadAllBytesAsync(output)).SequenceEqual(originalArchive)) throw new Exception("Existing archive changed.");
    string cancelSource = Path.Combine(root, "cancel-source.bin"), cancelled = Path.Combine(root, "cancelled.zip");
    using (var stream = File.Create(cancelSource))
        for (int i = 0; i < 8; ++i) await stream.WriteAsync(data);
    using var cancellation = new CancellationTokenSource();
    var cancelProgress = new InlineProgress<MpiProgress>(value => { if (value.Stage == "compressing") cancellation.Cancel(); });
    try
    {
        await MpiZipJob.Run(cancelSource, cancelled, (ulong)new FileInfo(cancelSource).Length, 6,
                            cancelProgress, new InlineProgress<string>(_ => { }), cancellation.Token);
        throw new Exception("MPI cancellation was ignored.");
    }
    catch (OperationCanceledException) { }
    if (File.Exists(cancelled) || Directory.EnumerateFiles(root, ".ps-*.part").Any()) throw new Exception("Cancelled job left output behind.");
    if (!MpiZipJob.FolderAvailable) throw new Exception("MPI folder worker is unavailable.");
    string folder = Path.Combine(root, "folder"), nested = Path.Combine(folder, "nested");
    Directory.CreateDirectory(Path.Combine(nested, "empty"));
    await File.WriteAllBytesAsync(Path.Combine(nested, "data.bin"), data);
    await File.WriteAllBytesAsync(Path.Combine(folder, "tiny.bin"), [1, 2, 3]);
    string folderOutput = Path.Combine(root, "folder.zip");
    ulong maxTotal = 0;
    var folderProgress = new InlineProgress<MpiProgress>(value =>
    {
        if (value.Done > value.Total) throw new Exception("Invalid folder progress.");
        maxTotal = Math.Max(maxTotal, value.Total);
    });
    await MpiZipJob.Run(folder, folderOutput, 0, 6, folderProgress, new InlineProgress<string>(_ => { }),
                        CancellationToken.None, folder: true);
    using (var zip = ZipFile.OpenRead(folderOutput))
    {
        if (zip.GetEntry("folder/nested/empty/") is null) throw new Exception("Empty folder was not preserved.");
        var entry = zip.GetEntry("folder/nested/data.bin") ?? throw new Exception("Folder file was not preserved.");
        using var stream = entry.Open();
        if (!SHA256.HashData(stream).SequenceEqual(SHA256.HashData(data))) throw new Exception("Folder content differs.");
    }
    if (maxTotal != (ulong)data.Length + 3) throw new Exception("Folder byte totals were not aggregated.");
    Console.WriteLine("Desktop MPI integration: file/folder ZIP round trip, progress, collision, and cancellation passed.");
}
finally
{
    Directory.Delete(root, true);
}

sealed class InlineProgress<T>(Action<T> report) : IProgress<T>
{
    public void Report(T value) => report(value);
}
