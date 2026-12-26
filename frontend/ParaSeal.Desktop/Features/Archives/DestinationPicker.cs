using Avalonia.Platform.Storage;
using ParaSeal.Desktop.Features.Workspace;
using ParaSeal.Desktop.Interop;

namespace ParaSeal.Desktop.Features.Archives;

internal sealed class DestinationPicker(IStorageProvider storage)
{
    public async Task<string?> PickOutput(FileEntry input, ArchiveOperation operation)
    {
        string? extension = operation switch
        {
            ArchiveOperation.Compress => "zip",
            ArchiveOperation.Encrypt => "psk",
            _ => null
        };
        string? proposed = extension is null ? Path.GetFileNameWithoutExtension(input.Name) : $"{input.Name}.{extension}";
        using var selection = await storage.SaveFilePickerAsync(new()
        {
            Title = operation switch
            {
                ArchiveOperation.Compress => "Save compressed ZIP archive",
                ArchiveOperation.Encrypt => "Save authenticated PSK archive",
                ArchiveOperation.Decrypt => "Choose restored file or folder path",
                _ => "Choose restored file or folder path"
            },
            SuggestedFileName = string.IsNullOrWhiteSpace(proposed) ? "restored-file" : proposed,
            DefaultExtension = extension,
            FileTypeChoices = extension is null
                ? [FilePickerFileTypes.All]
                : [new("ParaSeal archive") { Patterns = [$"*.{extension}"] }],
            ShowOverwritePrompt = false
        });
        return selection is null ? null : selection.TryGetLocalPath()
            ?? throw new IOException("Choose a destination on the local filesystem.");
    }
}
