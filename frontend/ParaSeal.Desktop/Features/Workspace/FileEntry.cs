namespace ParaSeal.Desktop.Features.Workspace;

internal enum EntryKind { File = 1, Folder, Link }

internal sealed record FileEntry(string Name, string Path, ulong Bytes, EntryKind Kind)
{
    public string Type => Kind switch { EntryKind.Folder => "Folder", EntryKind.Link => "Link", _ => "File" };
    public string Size => Kind == EntryKind.File ? FormatBytes(Bytes) : "—";

    public static string FormatBytes(ulong bytes) => bytes switch
    {
        >= 1073741824 => $"{bytes / 1073741824d:0.##} GiB",
        >= 1048576 => $"{bytes / 1048576d:0.##} MiB",
        >= 1024 => $"{bytes / 1024d:0.##} KiB",
        _ => $"{bytes:N0} B"
    };
}
