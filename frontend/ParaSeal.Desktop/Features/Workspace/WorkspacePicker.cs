using Avalonia.Platform.Storage;

namespace ParaSeal.Desktop.Features.Workspace;

internal sealed class WorkspacePicker(IStorageProvider storage)
{
    public async Task<IReadOnlyList<IStorageItem>> PickFiles() =>
        await storage.OpenFilePickerAsync(new() { Title = "Add files to ParaSeal", AllowMultiple = true });

    public async Task<IReadOnlyList<IStorageItem>> PickFolders() =>
        await storage.OpenFolderPickerAsync(new() { Title = "Add folders to ParaSeal", AllowMultiple = true });
}
