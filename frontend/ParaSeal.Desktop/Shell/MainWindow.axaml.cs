using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Platform.Storage;
using ParaSeal.Desktop.Features.Workspace;
using ParaSeal.Desktop.Features.Archives;
using ParaSeal.Desktop.Interop;

namespace ParaSeal.Desktop.Shell;

public sealed partial class MainWindow : Window
{
    private readonly Dictionary<string, FileEntry> _workspace = new(StringComparer.OrdinalIgnoreCase);
    private readonly Stack<string> _parents = new();
    private IReadOnlyList<FileEntry> _entries = [];
    private string? _folder;
    private CancellationTokenSource? _archiveCancellation;
    private CancellationTokenSource? _browseCancellation;
    private bool _ready;
    private bool _picking;

    private void OnWindowSizeChanged(object? sender, SizeChangedEventArgs e)
    {
        bool compact = e.NewSize.Width < 1120;
        ResourceRail.IsVisible = !compact;
        RootShell.ColumnDefinitions[2].Width = compact ? new GridLength(0) : new GridLength(252);

        bool compactCards = e.NewSize.Width < 1240;
        DashboardStatsGrid.ColumnDefinitions.Clear();
        for (int i = 0; i < (compactCards ? 2 : 3); i++)
            DashboardStatsGrid.ColumnDefinitions.Add(new ColumnDefinition(GridLength.Star));
        Grid.SetColumn(DashboardLogicalCard, compactCards ? 1 : 1);
        Grid.SetRow(DashboardWorkersCard, compactCards ? 1 : 0);
        Grid.SetColumn(DashboardWorkersCard, compactCards ? 0 : 2);
    }

    private FileEntry? Selection => FileList.SelectedItem as FileEntry;

    public MainWindow()
    {
        InitializeComponent();
        _ready = true;
        SortBox.SelectedIndex = 0;
        try
        {
            NativeBridge.VerifyAbi();
        }
        catch (Exception error)
        {
            _ready = false;
            StatusText.Text = error.Message;
            AddFiles.IsEnabled = AddFolders.IsEnabled = false;
        }
        InitializePreferences();
        InitializeMonitoring();
    }

    private void Refresh()
    {
        if (!_ready) return;
        var selected = Selection;
        var search = SearchBox.Text?.Trim() ?? "";
        IEnumerable<FileEntry> visible = _entries.Where(item => item.Name.Contains(search, StringComparison.OrdinalIgnoreCase));
        visible = SortBox.SelectedIndex switch
        {
            1 => visible.OrderByDescending(item => item.Name, StringComparer.OrdinalIgnoreCase),
            2 => visible.OrderByDescending(item => item.Bytes).ThenBy(item => item.Name, StringComparer.OrdinalIgnoreCase),
            _ => visible.OrderBy(item => item.Name, StringComparer.OrdinalIgnoreCase)
        };
        var rows = visible.ToList();
        FileList.ItemsSource = rows;
        FileList.SelectedItem = selected is not null && rows.Contains(selected) ? selected : null;
        EmptyList.Text = search.Length == 0 ? "No items in this location." : "No items match your search.";
        EmptyList.IsVisible = rows.Count == 0;
        ItemCount.Text = rows.Count == 1 ? "1 item" : $"{rows.Count:N0} items";
        UpdateActions();
    }

    private void UpdateActions()
    {
        if (!_ready) return;
        var item = Selection;
        bool idle = _archiveCancellation is null && !_picking;
        bool encryptV1 = PageTitle.Text == "Encrypt" && EncryptionFormatBox.SelectedIndex == 0;
        bool cpuRecords = PageTitle.Text is "Encrypt" or "Decrypt";
        OpenMpProviderItem.IsEnabled = cpuRecords && !encryptV1;
        CudaProviderItem.Content = PageTitle.Text switch { "Compress" => "CUDA · ZIP (experimental)",
            "Decompress" => "CUDA · restore (experimental)", _ => "CUDA · Encrypt" };
        CudaProviderItem.IsEnabled = _cudaAvailable && ((PageTitle.Text == "Encrypt" && !encryptV1) ||
                                     ((PageTitle.Text is "Compress" or "Decompress") && item?.Kind == EntryKind.File));
        MpiProviderItem.IsEnabled = PageTitle.Text == "Compress" && item is not null && MpiZipJob.SupportsPath(item.Path) &&
                                    ((item.Kind == EntryKind.File && _mpiAvailable) ||
                                     (item.Kind == EntryKind.Folder && MpiZipJob.FolderAvailable));
        if ((ProviderBox.SelectedIndex == 2 && !OpenMpProviderItem.IsEnabled && !encryptV1) ||
            (ProviderBox.SelectedIndex == 3 && !CudaProviderItem.IsEnabled && !encryptV1) ||
            (ProviderBox.SelectedIndex == 4 && !MpiProviderItem.IsEnabled)) ProviderBox.SelectedIndex = 0;
        ProviderBox.IsEnabled = idle && (((PageTitle.Text is "Compress" or "Decompress") && (MpiProviderItem.IsEnabled || CudaProviderItem.IsEnabled)) ||
                                         (cpuRecords && !encryptV1));
        bool gpuZip = PageTitle.Text == "Compress" && ProviderBox.SelectedIndex == 3 && CudaProviderItem.IsEnabled;
        CompressionEffortBox.IsEnabled = idle && !gpuZip;
        GpuZipWarning.IsVisible = gpuZip;
        GpuRestoreWarning.IsVisible = PageTitle.Text == "Decompress" && ProviderBox.SelectedIndex == 3 && CudaProviderItem.IsEnabled;
        EncryptionFormatBox.IsEnabled = idle;
        SelectionLabel.Text = item?.Name ?? "Select an item to continue.";
        InputTypeLabel.Text = item is null ? "Detected type · none" : item.Kind == EntryKind.Folder
            ? "Detected type · folder tree" : $"Detected type · {DetectInputType(item.Path)}";
        OpenFolder.IsEnabled = item?.Kind == EntryKind.Folder;
        CompressFile.IsEnabled = idle && item?.Kind is EntryKind.File or EntryKind.Folder;
        RestoreFile.IsEnabled = idle && item?.Kind == EntryKind.File &&
                                Path.GetExtension(item.Name).Equals(".zip", StringComparison.OrdinalIgnoreCase);
        EncryptFile.IsEnabled = idle && item?.Kind is EntryKind.File or EntryKind.Folder;
        DecryptFile.IsEnabled = idle && item?.Kind == EntryKind.File &&
                                (Path.GetExtension(item.Name).Equals(".psk", StringComparison.OrdinalIgnoreCase) ||
                                 Path.GetExtension(item.Name).Equals(".pse", StringComparison.OrdinalIgnoreCase));
        RemoveItem.IsEnabled = _folder is null && item is not null;
    }

    private void OnProviderChanged(object? sender, SelectionChangedEventArgs e)
    {
        if (_ready) UpdateActions();
    }

    private static string DetectInputType(string path)
    {
        string extension = Path.GetExtension(path);
        return string.IsNullOrEmpty(extension) ? "file" : $"{extension.TrimStart('.').ToUpperInvariant()} file";
    }

    private void ShowWorkspace()
    {
        _browseCancellation?.Cancel();
        _parents.Clear();
        _folder = null;
        _entries = _workspace.Values.ToArray();
        LocationTitle.Text = "Workspace items";
        LocationPath.Text = "Files and folders you add appear here.";
        UpFolder.IsVisible = false;
        SearchBox.Text = "";
        Refresh();
    }

    private async Task Browse(string path, bool pushCurrent)
    {
        _browseCancellation?.Cancel();
        using var cancellation = new CancellationTokenSource();
        _browseCancellation = cancellation;
        StatusText.Text = "Reading folder…";
        try
        {
            var entries = await Task.Run(() => NativeBridge.ListDirectory(path, cancellation.Token));
            if (cancellation.IsCancellationRequested) return;
            if (pushCurrent && _folder is not null) _parents.Push(_folder);
            if (!pushCurrent) _parents.Pop();
            _folder = path;
            _entries = entries;
            var name = Path.GetFileName(Path.TrimEndingDirectorySeparator(path));
            LocationTitle.Text = string.IsNullOrEmpty(name) ? path : name;
            LocationPath.Text = path;
            UpFolder.IsVisible = true;
            SearchBox.Text = "";
            Refresh();
            StatusText.Text = "Folder loaded.";
        }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested) { }
        catch (Exception error)
        {
            if (!cancellation.IsCancellationRequested) StatusText.Text = error.Message;
        }
        finally
        {
            if (_browseCancellation == cancellation) _browseCancellation = null;
        }
    }

    private async Task AddItems(IReadOnlyList<IStorageItem> items)
    {
        if (items.Count == 0) return;
        var paths = new List<string>();
        foreach (var item in items)
        {
            using (item)
            {
                if (item.TryGetLocalPath() is { } path) paths.Add(path);
            }
        }

        var (entries, errors) = await Task.Run(() =>
        {
            List<FileEntry> found = [];
            List<string> failures = [];
            foreach (var path in paths)
            {
                try { found.Add(NativeBridge.Inspect(path)); }
                catch (IOException error) { failures.Add(error.Message); }
            }
            return (found, failures);
        });
        int added = 0;
        foreach (var entry in entries)
            if (_workspace.TryAdd(entry.Path, entry)) added++;

        ShowWorkspace();
        if (DashboardPage.IsVisible) Navigate("Workspace");
        string status = added == 1 ? "Added 1 item." : $"Added {added} items.";
        if (errors.Count > 0) status += $" {errors[0]}";
        if (paths.Count < items.Count) status += " Some selections did not provide local paths.";
        StatusText.Text = status;
    }

    private async Task Pick(bool folders)
    {
        if (!_ready || _picking) return;
        _picking = true;
        UpdateActions();
        try
        {
            var picker = new WorkspacePicker(StorageProvider);
            await AddItems(folders ? await picker.PickFolders() : await picker.PickFiles());
        }
        catch (Exception error) { StatusText.Text = error.Message; }
        finally
        {
            _picking = false;
            UpdateActions();
        }
    }

    protected override void OnClosing(WindowClosingEventArgs e)
    {
        if (_archiveCancellation is not null)
        {
            e.Cancel = true;
            StatusText.Text = "Wait for the current job to finish or cancel it before closing.";
        }
        else _browseCancellation?.Cancel();
        base.OnClosing(e);
    }

    private async void OnAddFiles(object? sender, RoutedEventArgs e) => await Pick(false);
    private async void OnAddFolders(object? sender, RoutedEventArgs e) => await Pick(true);
    private async void OnCompress(object? sender, RoutedEventArgs e) => await RunJob(ArchiveOperation.Compress);
    private async void OnDecompress(object? sender, RoutedEventArgs e) => await RunJob(ArchiveOperation.Decompress);
    private async void OnEncrypt(object? sender, RoutedEventArgs e) => await RunJob(ArchiveOperation.Encrypt);
    private async void OnDecrypt(object? sender, RoutedEventArgs e) => await RunJob(ArchiveOperation.Decrypt);
    private async void OnOpenFolder(object? sender, RoutedEventArgs e) => await OpenSelected();
    private async void OnOpen(object? sender, TappedEventArgs e) => await OpenSelected();
    private async void OnListKeyDown(object? sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter && Selection?.Kind == EntryKind.Folder)
        {
            e.Handled = true;
            await OpenSelected();
        }
    }

    private Task OpenSelected() => Selection is { Kind: EntryKind.Folder } item
        ? Browse(item.Path, true)
        : Task.CompletedTask;

    private async void OnUp(object? sender, RoutedEventArgs e)
    {
        if (_parents.TryPeek(out var path)) await Browse(path, false);
        else ShowWorkspace();
    }

    private void OnSearchChanged(object? sender, TextChangedEventArgs e) => Refresh();
    private void OnSortChanged(object? sender, SelectionChangedEventArgs e) => Refresh();
    private void OnEncryptionFormatChanged(object? sender, SelectionChangedEventArgs e) => UpdateActions();
    private void OnSelectionChanged(object? sender, SelectionChangedEventArgs e) => UpdateActions();
    private void OnWorkspace(object? sender, RoutedEventArgs e) => ShowWorkspace();

    private void OnRemove(object? sender, RoutedEventArgs e)
    {
        if (_folder is not null || Selection is not { } item) return;
        _workspace.Remove(item.Path);
        ShowWorkspace();
        StatusText.Text = "Removed from the workspace.";
    }

    private void OnCancel(object? sender, RoutedEventArgs e)
    {
        _archiveCancellation?.Cancel();
        CancelJob.IsEnabled = false;
        JobLine.Text = "Cancelling…";
    }

    private void OnDragOver(object? sender, DragEventArgs e) =>
        e.DragEffects = _ready && e.DataTransfer.Contains(DataFormat.File) ? DragDropEffects.Copy : DragDropEffects.None;

    private async void OnDrop(object? sender, DragEventArgs e)
    {
        if (!_ready || e.DataTransfer.TryGetFiles() is not { } files) return;
        try { await AddItems(files); }
        catch (Exception error) { StatusText.Text = error.Message; }
    }
}
