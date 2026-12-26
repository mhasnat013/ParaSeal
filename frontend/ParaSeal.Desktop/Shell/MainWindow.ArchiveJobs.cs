using System.Collections.ObjectModel;
using Avalonia.Controls;
using ParaSeal.Desktop.Features.Archives;
using ParaSeal.Desktop.Features.Workspace;
using ParaSeal.Desktop.Interop;

namespace ParaSeal.Desktop.Shell;

public sealed partial class MainWindow
{
    private readonly ObservableCollection<string> _jobEvents = [];
    private string? _schedulerDetails;
    private ulong _jobCudaLast, _jobCudaRleLast, _jobCudaTotal, _jobCudaRleTotal;
    private ulong _jobCudaZipLast, _jobCudaZipTotal;
    private ulong _jobCudaRestoreLast, _jobCudaRestoreTotal;
    private ulong _jobUploadStart, _jobDownloadStart;

    private void SetFlow(bool input, bool cpu, bool output, string message)
    {
        FlowInput.Classes.Set("active", input);
        FlowCpu.Classes.Set("active", cpu);
        FlowOutput.Classes.Set("active", output);
        foreach (var node in new[] { FlowInput, FlowCpu, FlowGpu, FlowOutput })
            node.Classes.Set("motion", _preferences.AnimateJobs);
        FlowStatus.Text = message;
    }

    private void UpdateJobGpuCounters(ulong cuda, ulong cudaRle, ulong cudaZip, ulong cudaRestore, ulong upload, ulong download)
    {
        ulong delta = cuda >= _jobCudaLast ? cuda - _jobCudaLast : 0;
        ulong rle = cudaRle >= _jobCudaRleLast ? cudaRle - _jobCudaRleLast : 0;
        ulong zip = cudaZip >= _jobCudaZipLast ? cudaZip - _jobCudaZipLast : 0;
        ulong restore = cudaRestore >= _jobCudaRestoreLast ? cudaRestore - _jobCudaRestoreLast : 0;
        _jobCudaTotal += delta;
        _jobCudaRleTotal += rle;
        _jobCudaZipTotal += zip;
        _jobCudaRestoreTotal += restore;
        _jobCudaLast = Math.Max(_jobCudaLast, cuda);
        _jobCudaRleLast = Math.Max(_jobCudaRleLast, cudaRle);
        _jobCudaZipLast = Math.Max(_jobCudaZipLast, cudaZip);
        _jobCudaRestoreLast = Math.Max(_jobCudaRestoreLast, cudaRestore);
        FlowGpu.Classes.Set("active", delta > 0 || rle > 0 || zip > 0 || restore > 0);
        ulong uploaded = upload >= _jobUploadStart ? upload - _jobUploadStart : 0;
        ulong downloaded = download >= _jobDownloadStart ? download - _jobDownloadStart : 0;
        FlowGpuDetail.Text = $"This job · {_jobCudaZipTotal} ZIP / {_jobCudaRestoreTotal} restore chunks · {_jobCudaTotal} Delta / {_jobCudaRleTotal} RLE blocks · CPU → GPU {FileEntry.FormatBytes(uploaded)} · GPU → CPU {FileEntry.FormatBytes(downloaded)}.";
    }

    private void RecordJobActivity(string message)
    {
        JobEvents.ItemsSource ??= _jobEvents;
        CurrentStage.Text = message;
        DashboardJobState.Text = message;
        RailJob.Text = message;
        _jobEvents.Insert(0, $"{DateTime.Now:HH:mm:ss}  {message}");
        if (_jobEvents.Count > 120) _jobEvents.RemoveAt(_jobEvents.Count - 1);
    }

    private async Task RunJob(ArchiveOperation operation)
    {
        if (!_ready || _picking || _archiveCancellation is not null || Selection is not { } input) return;
        if (input.Kind == EntryKind.Folder && operation is not (ArchiveOperation.Compress or ArchiveOperation.Encrypt))
        {
            StatusText.Text = "Folder jobs are being prepared for the recursive archive engine. Select a file for the current native file pipeline.";
            RecordJobActivity($"Folder selected: {input.Path}. Recursive folder archive support is not enabled in this build yet.");
            return;
        }

        _picking = true;
        UpdateActions();
        string? destination;
        string? password = null;
        try
        {
            destination = await new DestinationPicker(StorageProvider).PickOutput(input, operation);
            if (destination is null) return;
            if (operation == ArchiveOperation.Compress && ProviderBox.SelectedIndex == 4 &&
                !MpiZipJob.SupportsPath(destination))
            {
                StatusText.Text = "MPI ZIP currently requires ASCII paths. Choose automatic or sequential mode for Unicode paths.";
                return;
            }
            if (operation is ArchiveOperation.Encrypt or ArchiveOperation.Decrypt)
            {
                password = await new PasswordWindow(operation == ArchiveOperation.Encrypt).ShowDialog<string?>(this);
                if (password is null) return;
            }
        }
        catch (Exception error)
        {
            StatusText.Text = error.Message;
            return;
        }
        finally
        {
            _picking = false;
            UpdateActions();
        }
        await ExecuteJob(operation, input, destination, password);
    }

    private async Task ExecuteJob(ArchiveOperation operation, FileEntry input, string destination, string? password)
    {
        bool usePskV1 = operation == ArchiveOperation.Encrypt ? EncryptionFormatBox.SelectedIndex == 0
            : operation == ArchiveOperation.Decrypt && NativeBridge.IsPskV1(input.Path);
        bool planFolder = operation == ArchiveOperation.Compress && input.Kind == EntryKind.Folder &&
                          ProviderBox.SelectedIndex == 0 && MpiProviderItem.IsEnabled && MpiZipJob.SupportsPath(destination);
        _schedulerDetails = null;
        var provider = usePskV1 ? ExecutionProvider.Sequential : ResolveProvider(operation, input, destination);
        if (planFolder) _schedulerDetails = null;
        using var cancellation = new CancellationTokenSource();
        _archiveCancellation = cancellation;
        _jobCudaLast = ActivityBridge.ps_cuda_completed_blocks();
        _jobCudaRleLast = ActivityBridge.ps_cuda_rle_completed_blocks();
        _jobCudaZipLast = ActivityBridge.ps_cuda_deflate_completed_chunks();
        _jobCudaRestoreLast = ActivityBridge.ps_cuda_inflate_completed_chunks();
        _jobUploadStart = ActivityBridge.ps_cuda_uploaded_bytes();
        _jobDownloadStart = ActivityBridge.ps_cuda_downloaded_bytes();
        _jobCudaTotal = _jobCudaRleTotal = _jobCudaZipTotal = _jobCudaRestoreTotal = 0;
        FlowGpu.Classes.Remove("active");
        FlowGpuDetail.Text = "No GPU blocks observed for this job yet.";
        SetFlow(true, false, false, "Preparing input; waiting for a processing stage.");
        _jobClock.Restart();
        UpdateElapsedTime();
        CancelJob.IsVisible = CancelJob.IsEnabled = true;
        JobProgress.Value = 0;
        JobProgress.IsIndeterminate = true;
        JobSizeLine.Text = "Measuring source and output sizes…";
        if (_preferences.AnimateJobs) ProcessingRobot.Classes.Add("active");
        string verb = operation switch
        {
            ArchiveOperation.Compress => "Compressing",
            ArchiveOperation.Decompress => "Decompressing",
            ArchiveOperation.Encrypt => "Encrypting",
            _ => "Decrypting"
        };
        JobLine.Text = $"{verb} {input.Name}";
        StatusText.Text = $"Execution mode · {ProviderLabel(provider, operation)} · {input.Name}";
        DashboardProvider.Text = ProviderLabel(provider, operation);
        RailProvider.Text = ProviderLabel(provider, operation);
        DashboardJobState.Text = $"{verb} · preparing pipeline";
        RailJob.Text = $"{verb} · {input.Name}";
        RailProgress.Value = 0;
        if (provider == ExecutionProvider.MPI)
        {
            _mpiRanksRequested = MpiZipJob.RankCount;
            _mpiRanksReporting = 0;
        }
        RecordJobActivity(planFolder ? $"Analyzing {input.Name} before choosing an execution mode."
            : usePskV1 ? $"{verb} {input.Name} using PSK v1 on the CPU."
            : provider == ExecutionProvider.MPI ? $"{verb} {input.Name} with {_mpiRanksRequested} local MPI ranks" +
                (ProviderBox.SelectedIndex == 0 ? " (automatic resource heuristic)." : " (manual selection).")
            : operation == ArchiveOperation.Compress && provider == ExecutionProvider.CUDA
            ? $"{verb} {input.Name} with experimental GPU Deflate and CPU verification. The fixed strategy may increase the file size."
            : operation == ArchiveOperation.Decompress && provider == ExecutionProvider.CUDA
            ? $"{verb} {input.Name} with experimental GPU Inflate and CPU checksum verification."
            : operation is ArchiveOperation.Compress or ArchiveOperation.Decompress
            ? $"{verb} {input.Name} using the standard ZIP Deflate path. ZIP writing and extraction are currently serial."
            : operation == ArchiveOperation.Decrypt && ProviderBox.SelectedIndex == 3
                ? $"{verb} {input.Name} using the CPU; CUDA decryption is unavailable."
            : ProviderBox.SelectedIndex == 0
                ? $"{verb} {input.Name} using {ProviderLabel(provider, operation)}. CPU hardware and workload selected this provider automatically."
                : $"{verb} {input.Name} using your selected provider {ProviderLabel(provider, operation)}.");
        if (_schedulerDetails is not null) RecordJobActivity(_schedulerDetails);
        var stageProgress = new Progress<ArchiveStage>(stage =>
        {
            if (_archiveCancellation != cancellation) return;
            string message = stage switch
            {
            ArchiveStage.Zip => "Compressing the selected file or folder into a ZIP stream.",
            ArchiveStage.Extract => "Restoring the authenticated ZIP contents.",
            ArchiveStage.Keys => "Deriving archive keys with Argon2id and HKDF.",
            ArchiveStage.Read => "Reading the source in blocks.",
            ArchiveStage.Authenticate => "Checking ChaCha20-Poly1305 and AES-256-GCM tags.",
            ArchiveStage.Transform when operation == ArchiveOperation.Compress && provider == ExecutionProvider.CUDA => "Compressing ZIP chunks using CUDA Deflate.",
            ArchiveStage.Transform when operation == ArchiveOperation.Compress => "Compressing the file using CPU ZIP Deflate.",
            ArchiveStage.Transform when operation == ArchiveOperation.Decompress && provider == ExecutionProvider.CUDA => "Restoring ZIP chunks using CUDA Inflate.",
            ArchiveStage.Transform when operation == ArchiveOperation.Decompress => "Restoring the file from ZIP data.",
            ArchiveStage.Transform when operation is ArchiveOperation.Decompress or ArchiveOperation.Decrypt =>
                "Restoring original bytes with inverse RLE and Delta.",
            ArchiveStage.Transform when provider == ExecutionProvider.CUDA => "Running Delta on the GPU; RLE uses the GPU when supported.",
            ArchiveStage.Transform => "Applying Delta and run-length encoding on the CPU.",
            ArchiveStage.Seal => "Encrypting archive data with AES-256-GCM and ChaCha20-Poly1305.",
            ArchiveStage.Write when operation == ArchiveOperation.Compress && provider == ExecutionProvider.CUDA => "Streaming ZIP: reading input, compressing chunks on the GPU, and writing output.",
            ArchiveStage.Write when operation == ArchiveOperation.Compress => "Streaming ZIP: reading input, compressing on the CPU, and writing output.",
            ArchiveStage.Write when operation == ArchiveOperation.Decompress && provider == ExecutionProvider.CUDA => "Streaming ZIP: reading input, restoring chunks on the GPU, and writing output.",
            ArchiveStage.Write when operation == ArchiveOperation.Decompress => "Streaming ZIP: reading input, decompressing on the CPU, and writing output.",
            ArchiveStage.Write => "Writing the result into a temporary output file.",
            ArchiveStage.Verify when operation == ArchiveOperation.Compress => "Recording the ZIP data checksum.",
            ArchiveStage.Verify when operation == ArchiveOperation.Decompress => "Checking the ZIP data checksum.",
            ArchiveStage.Verify when operation == ArchiveOperation.Decrypt =>
                "Checking the restored content against the archive's SHA-256 digest.",
            ArchiveStage.Verify when usePskV1 => "Recording the ZIP payload's SHA-256 digest.",
            ArchiveStage.Verify => "Writing the original content's SHA-256 digest to the archive.",
            ArchiveStage.Publish => "Publishing the output to the selected destination.",
            _ => "Processing the archive."
            };
            bool streamingZip = stage == ArchiveStage.Write && operation is (ArchiveOperation.Compress or ArchiveOperation.Decompress);
            SetFlow(stage == ArchiveStage.Read || streamingZip,
                streamingZip || stage is not (ArchiveStage.Read or ArchiveStage.Write or ArchiveStage.Publish),
                stage is ArchiveStage.Write or ArchiveStage.Publish, message);
            RecordJobActivity(message);
        });
        var progress = new Progress<(ulong Done, ulong Total)>(state =>
        {
            if (_archiveCancellation != cancellation || cancellation.IsCancellationRequested) return;
            if (state.Done == NativeBridge.Publishing)
            {
                CancelJob.IsEnabled = false;
                JobLine.Text = "Publishing output…";
                return;
            }

            if (state.Total > 0)
            {
                JobProgress.IsIndeterminate = false;
                JobProgress.Value = 100d * state.Done / state.Total;
                RailProgress.Value = JobProgress.Value;
            }
            JobLine.Text = $"{verb} · {FileEntry.FormatBytes(state.Done)} / {FileEntry.FormatBytes(state.Total)}";
        });
        UpdateActions();
        try
        {
            if (planFolder)
            {
                JobLine.Text = "Analyzing folder…";
                SetFlow(true, true, false, "Analyzing folder size and names for automatic scheduling.");
                try
                {
                    var workload = await Task.Run(() => NativeBridge.MeasureFolder(input.Path, cancellation.Token));
                    cancellation.Token.ThrowIfCancellationRequested();
                    if (workload.AsciiPaths)
                        provider = RecommendZip(workload.Bytes, destination);
                    else
                    {
                        provider = ExecutionProvider.Sequential;
                        _schedulerDetails = "Automatic ZIP check · a folder path contains Unicode; CPU selected.";
                    }
                    RecordJobActivity($"Folder analysis · {workload.Files:N0} files · {FileEntry.FormatBytes(workload.Bytes)}.");
                }
                catch (IOException)
                {
                    cancellation.Token.ThrowIfCancellationRequested();
                    provider = ExecutionProvider.Sequential;
                    _schedulerDetails = "Folder analysis was unavailable; CPU selected.";
                }
                if (_schedulerDetails is not null) RecordJobActivity(_schedulerDetails);
                StatusText.Text = $"Execution mode · {ProviderLabel(provider, operation)} · {input.Name}";
                DashboardProvider.Text = RailProvider.Text = ProviderLabel(provider, operation);
                if (provider == ExecutionProvider.MPI)
                {
                    _mpiRanksRequested = MpiZipJob.RankCount;
                    _mpiRanksReporting = 0;
                    RecordJobActivity($"Compressing {input.Name} with {_mpiRanksRequested} local MPI ranks (automatic resource heuristic).");
                }
                else RecordJobActivity($"Compressing {input.Name} with the CPU ZIP path.");
            }
            int level = CompressionEffortBox.SelectedIndex switch { 0 => 3, 2 => 9, _ => 6 };
            if (provider == ExecutionProvider.MPI)
            {
                var mpiProgress = new Progress<MpiProgress>(state =>
                {
                    if (_archiveCancellation != cancellation || cancellation.IsCancellationRequested) return;
                    _mpiRanksRequested = state.Ranks;
                    _mpiRanksReporting = state.ReportingRanks;
                    SetFlow(false, state.Stage != "publishing", state.Stage == "publishing",
                        state.Stage == "compressing" ? $"MPI compression · {state.ReportingRanks}/{state.Ranks} ranks reporting"
                            : state.Stage == "assembling" ? "MPI ranks are assembling the ZIP archive." : "Publishing the ZIP archive.");
                    if (state.Stage == "publishing")
                    {
                        CancelJob.IsEnabled = false;
                        JobLine.Text = "MPI · publishing ZIP archive…";
                        return;
                    }
                    bool assembling = state.Stage == "assembling";
                    JobProgress.IsIndeterminate = RailProgress.IsIndeterminate = assembling || state.Total == 0;
                    if (!assembling && state.Total > 0)
                        JobProgress.Value = RailProgress.Value = 100d * state.Done / state.Total;
                    JobLine.Text = assembling ? "MPI · assembling ZIP archive…"
                        : $"MPI · {FileEntry.FormatBytes(state.Done)} / {FileEntry.FormatBytes(state.Total)} compressed";
                });
                var mpiActivity = new Progress<string>(message =>
                {
                    if (_archiveCancellation == cancellation) RecordJobActivity(message);
                });
                await MpiZipJob.Run(input.Path, destination, input.Bytes, level, mpiProgress, mpiActivity, cancellation.Token,
                                    folder: input.Kind == EntryKind.Folder);
            }
            else
                await Task.Run(() => NativeBridge.Run(operation, provider, level, input.Path, destination, password, progress, stageProgress, cancellation.Token, usePskV1));
            JobProgress.Value = 100;
            RailProgress.Value = 100;
            JobLine.Text = operation switch
            {
                ArchiveOperation.Compress => "Compressed archive saved",
                ArchiveOperation.Encrypt => "Encrypted archive saved",
                ArchiveOperation.Decrypt => "Decrypted · authenticated and verified",
                _ => "Decompressed · ZIP checksum verified"
            };
            StatusText.Text = $"Saved {destination}";
            RecordJobActivity($"Completed. Saved to {destination}");
            if (File.Exists(destination) && File.Exists(input.Path))
            {
                long sourceBytes = new FileInfo(input.Path).Length;
                long outputBytes = new FileInfo(destination).Length;
                if (operation is ArchiveOperation.Compress or ArchiveOperation.Encrypt)
                {
                    double change = sourceBytes == 0 ? 0 : 100d * (sourceBytes - outputBytes) / sourceBytes;
                    string difference = sourceBytes == 0 ? "empty source" : change >= 0
                        ? $"{change:0.0}% smaller" : $"{-change:0.0}% larger";
                    string report = $"Source {FileEntry.FormatBytes((ulong)sourceBytes)} → archive {FileEntry.FormatBytes((ulong)outputBytes)} · {difference}";
                    JobSizeLine.Text = DashboardSize.Text = report;
                    RecordJobActivity($"Size report · {report}.");
                }
                else
                {
                    double ratio = outputBytes == 0 ? 0 : sourceBytes * 100d / outputBytes;
                    string report = $"Archive {FileEntry.FormatBytes((ulong)sourceBytes)} → restored {FileEntry.FormatBytes((ulong)outputBytes)} · restored size {ratio:0.0}%";
                    JobSizeLine.Text = DashboardSize.Text = report;
                    RecordJobActivity($"Restore report · {report}.");
                }
            }
        }
        catch (OperationCanceledException)
        {
            JobLine.Text = "Cancelled";
            RailJob.Text = "Cancelled";
            StatusText.Text = "Cancelled. The destination was left untouched.";
            RecordJobActivity($"Cancelled {input.Name}. The destination was left untouched.");
        }
        catch (Exception error)
        {
            JobLine.Text = "Failed";
            RailJob.Text = "Job failed";
            StatusText.Text = error.Message;
            RecordJobActivity($"Failed for {input.Name}. {error.Message}");
        }
        finally
        {
            UpdateJobGpuCounters(ActivityBridge.ps_cuda_completed_blocks(), ActivityBridge.ps_cuda_rle_completed_blocks(), ActivityBridge.ps_cuda_deflate_completed_chunks(), ActivityBridge.ps_cuda_inflate_completed_chunks(),
                ActivityBridge.ps_cuda_uploaded_bytes(), ActivityBridge.ps_cuda_downloaded_bytes());
            _jobClock.Stop();
            UpdateElapsedTime();
            _mpiRanksRequested = _mpiRanksReporting = 0;
            JobProgress.IsIndeterminate = false;
            RailProgress.IsIndeterminate = false;
            ProcessingRobot.Classes.Remove("active");
            SetFlow(false, false, false, JobLine.Text ?? "Job finished.");
            FlowGpu.Classes.Remove("active");
            _archiveCancellation = null;
            CancelJob.IsVisible = false;
            UpdateActions();
        }
    }

    private ExecutionProvider ResolveProvider(ArchiveOperation operation, FileEntry input, string destination)
    {
        // MPI is restricted to supported local files and paths; folders use serial ZIP.
        if (operation == ArchiveOperation.Compress && ProviderBox.SelectedIndex == 4 &&
            MpiProviderItem.IsEnabled) return ExecutionProvider.MPI;
        if (operation == ArchiveOperation.Compress && ProviderBox.SelectedIndex == 3 &&
            CudaProviderItem.IsEnabled) return ExecutionProvider.CUDA;
        if (operation == ArchiveOperation.Decompress && ProviderBox.SelectedIndex == 3 &&
            CudaProviderItem.IsEnabled) return ExecutionProvider.CUDA;
        if (operation == ArchiveOperation.Compress && input.Kind == EntryKind.File && ProviderBox.SelectedIndex == 0 &&
            MpiProviderItem.IsEnabled && MpiZipJob.SupportsPath(destination))
            return RecommendZip(input.Bytes, destination);
        else if (operation == ArchiveOperation.Compress && ProviderBox.SelectedIndex == 0)
            _schedulerDetails = input.Kind == EntryKind.Folder
                ? "Automatic ZIP check · folder size has not been estimated; CPU selected. MPI is available as a manual option when supported."
                : "Automatic ZIP check · MPI is unavailable for this selection or path; CPU selected.";
        if (operation is ArchiveOperation.Compress or ArchiveOperation.Decompress) return ExecutionProvider.Sequential;
        if (operation == ArchiveOperation.Decrypt && ProviderBox.SelectedIndex == 3) return ExecutionProvider.Sequential;
        if (ProviderBox.SelectedIndex != 0) return ProviderBox.SelectedIndex switch
        {
            1 => ExecutionProvider.Sequential,
            2 => ExecutionProvider.OpenMP,
            _ => ExecutionProvider.CUDA
        };
        ulong available = ActivityBridge.ps_memory_activity(out _, out ulong memory) == 0 ? memory : 0;
        int selected = ActivityBridge.ps_recommend_provider(operation, input.Bytes,
            (uint)Math.Max(1, Environment.ProcessorCount), available, CudaProviderItem.IsEnabled ? 1 : 0);
        return Enum.IsDefined(typeof(ExecutionProvider), selected) ? (ExecutionProvider)selected : ExecutionProvider.Sequential;
    }

    private ExecutionProvider RecommendZip(ulong inputBytes, string destination)
    {
        ulong availableMemory = ActivityBridge.ps_memory_activity(out _, out ulong zipMemory) == 0 ? zipMemory : 0;
        ulong availableStorage = MpiZipJob.AvailableStorage(destination);
        long age = Environment.TickCount64 - _lastCpuSample;
        uint cpuLoad = _lastCpuSample > 0 && age >= 0 && age <= 3000
            ? (uint)Math.Round(_systemCpuPercent * 100) : uint.MaxValue;
        int recommendation = ActivityBridge.ps_recommend_zip_provider_with_load(inputBytes,
            (uint)Math.Max(1, Environment.ProcessorCount), availableMemory, availableStorage, 1, cpuLoad);
        string load = cpuLoad == uint.MaxValue ? "unavailable" : $"{cpuLoad / 100.0:0.0}%";
        _schedulerDetails = $"Automatic ZIP check · {Environment.ProcessorCount} logical processors · CPU {load} · " +
            $"available memory {FileEntry.FormatBytes(availableMemory)} · destination free {FileEntry.FormatBytes(availableStorage)} · " +
            (recommendation == (int)ExecutionProvider.MPI ? "MPI selected." : "CPU selected.");
        return recommendation == (int)ExecutionProvider.MPI ? ExecutionProvider.MPI : ExecutionProvider.Sequential;
    }

    private static string ProviderLabel(ExecutionProvider provider, ArchiveOperation operation) => provider switch
    {
        ExecutionProvider.CUDA when operation == ArchiveOperation.Compress => "CUDA · ZIP",
        ExecutionProvider.CUDA when operation == ArchiveOperation.Decompress => "CUDA · restore",
        ExecutionProvider.CUDA => "CUDA · Delta",
        ExecutionProvider.OpenMP => "OpenMP",
        ExecutionProvider.Pthreads => "Pthreads",
        ExecutionProvider.MPI => "MPI · ZIP",
        _ => "Sequential"
    };
}
