using Avalonia.Controls;
using Avalonia.Interactivity;
using Avalonia.Threading;

using ParaSeal.Desktop.Features.Activity;
using ParaSeal.Desktop.Features.Workspace;
using ParaSeal.Desktop.Features.Archives;
using ParaSeal.Desktop.Interop;

namespace ParaSeal.Desktop.Shell;

public sealed partial class MainWindow
{
    private readonly DispatcherTimer _activityTimer = new() { Interval = TimeSpan.FromSeconds(1) };
    private readonly List<HistoryPoint>[] _history = [[], [], [], []];
    private readonly string[] _details = ["", "", "", ""];
    private ActivitySample? _previousActivity;
    private nint _coreQuery;
    private ulong _previousCuda;
    private long _lastSample;
    private long _lastCpuSample;
    private double _systemCpuPercent;
    private bool _coreQueryStarted, _readingActivity, _closingMonitor;
    private bool _cudaAvailable, _mpiAvailable;
    private int _mpiRanksRequested, _mpiRanksReporting;
    private readonly System.Diagnostics.Stopwatch _jobClock = new();

    private async void InitializeMonitoring()
    {
        if (!_ready) return;
        _activityTimer.Tick += ReadActivity;
        Closed += (_, _) =>
        {
            _activityTimer.Stop();
            _closingMonitor = true;
            if (!_readingActivity) ActivityBridge.ps_core_activity_close(_coreQuery);
        };
        _cudaAvailable = await Task.Run(ActivityBridge.HasCudaDevice);
        _mpiAvailable = MpiZipJob.Available;
        if (!_closingMonitor) { UpdateActions(); _activityTimer.Start(); }
    }

    private async void ReadActivity(object? sender, EventArgs args)
    {
        if (_jobClock.IsRunning) UpdateElapsedTime();
        if (_readingActivity) return;
        _readingActivity = true;
        try
        {
            var readings = await Task.Run(() =>
            {
                if (!_coreQueryStarted)
                {
                    _coreQueryStarted = true;
                    _coreQuery = ActivityBridge.ps_core_activity_open();
                }

                var system = ActivityBridge.Read();
                var processors = new double[Math.Clamp((int)(system?.LogicalProcessors ?? 1), 1, 1024)];
                var count = ActivityBridge.ps_core_activity_read(_coreQuery, processors, (uint)processors.Length);
                var memory = ActivityBridge.ps_memory_activity(out ulong total, out ulong available);
                return (system, processors: processors[..(int)count], memory, total, available,
                        cuda: ActivityBridge.ps_cuda_completed_blocks(),
                        cudaRle: ActivityBridge.ps_cuda_rle_completed_blocks(),
                        cudaZip: ActivityBridge.ps_cuda_deflate_completed_chunks(),
                        cudaRestore: ActivityBridge.ps_cuda_inflate_completed_chunks(),
                        upload: ActivityBridge.ps_cuda_uploaded_bytes(), download: ActivityBridge.ps_cuda_downloaded_bytes(),
                        time: Environment.TickCount64);
            });
            if (_closingMonitor || readings.system is not { } current) return;
            if (_previousActivity is { } previous && current.SystemTotal > previous.SystemTotal)
            {
                double elapsed = current.SystemTotal - previous.SystemTotal;
                double cpu = Math.Clamp(100 * (1 - (current.SystemIdle - previous.SystemIdle) / elapsed), 0, 100);
                _systemCpuPercent = cpu;
                _lastCpuSample = readings.time;
                double app = Math.Clamp(100 * (current.ProcessCpu - previous.ProcessCpu) / elapsed, 0, 100);
                AddPoint(0, cpu, readings.time);
                SystemCpuText.Text = $"System CPU · {cpu:0.0}%";
                DashboardCpu.Text = $"{cpu:0.0}%";
                DashboardCpuBar.Value = cpu;
                RailCpu.Text = $"{cpu:0}%";
                RailCpuBar.Value = cpu;
                string cores = readings.processors.Length == 0 ? "Per-processor sample unavailable."
                    : string.Join("  ·  ", readings.processors.Select((value, index) => $"CPU {index}: {value:0}%"));
                _details[0] = $"ParaSeal CPU · {app:0.0}%   |   Logical processors · {current.LogicalProcessors}\n{cores}";
            }

            if (readings.memory == 0 && readings.total > 0 && readings.available <= readings.total)
            {
                ulong used = readings.total - readings.available;
                UsedMemoryBar.Value = 100d * used / readings.total;
                RailMemoryBar.Value = UsedMemoryBar.Value;
                RailMemory.Text = $"{UsedMemoryBar.Value:0}%";
                AddPoint(1, UsedMemoryBar.Value, readings.time);
                MemoryText.Text = $"{FileEntry.FormatBytes(used)} of {FileEntry.FormatBytes(readings.total)}";
                _details[1] = $"In use · {FileEntry.FormatBytes(used)}   |   Available · {FileEntry.FormatBytes(readings.available)}   |   Installed usable memory · {FileEntry.FormatBytes(readings.total)}";
            }
            if (_cudaAvailable)
            {
                if (_archiveCancellation is not null)
                    UpdateJobGpuCounters(readings.cuda, readings.cudaRle, readings.cudaZip, readings.cudaRestore, readings.upload, readings.download);
                if (_lastSample > 0 && readings.time > _lastSample)
                    AddPoint(2, 1000d * (readings.cuda - _previousCuda) / (readings.time - _lastSample), readings.time);
                CudaRateText.Text = _history[2].Count == 0 ? "Sampling" : $"{_history[2][^1].Value:0.0} blocks/s";
                _details[2] = $"CUDA Delta · {readings.cuda} blocks; CUDA RLE · {readings.cudaRle} blocks this session. These are completed blocks, not GPU utilization.";
                DashboardCuda.Text = $"GPU · {readings.cudaZip} ZIP / {readings.cudaRestore} restore chunks";
            }
            else
            {
                CudaRateText.Text = "Device unavailable";
                _details[2] = DashboardCuda.Text = "CUDA device unavailable.";
            }

            AddPoint(3, current.ActiveWorkers, readings.time);
            WorkerRateText.Text = $"{current.ActiveWorkers} active";
            _details[3] = $"ParaSeal process threads · {current.ProcessThreads}   |   Active archive workers · {current.ActiveWorkers}   |   Session peak · {current.PeakWorkers}";
            DashboardWorkers.Text = WorkerRateText.Text;
            DashboardThreads.Text = $"{current.ProcessThreads} process threads · peak {current.PeakWorkers} workers";
            DashboardLogical.Text = $"{current.LogicalProcessors}";
            RailCores.Text = $"Logical processors · {current.LogicalProcessors}";
            RailWorkers.Text = _mpiRanksRequested > 0 ? $"MPI · {_mpiRanksReporting}/{_mpiRanksRequested} ranks reporting"
                : $"{current.ActiveWorkers} active · {current.ProcessThreads} threads";
            RailCuda.Text = _cudaAvailable ? $"GPU · {readings.cudaZip} ZIP / {readings.cudaRestore} restore chunks" : "CUDA · unavailable";
            _previousActivity = current;
            _previousCuda = readings.cuda;
            _lastSample = readings.time;
            RefreshCharts();
        }
        finally
        {
            _readingActivity = false;
            if (_closingMonitor) ActivityBridge.ps_core_activity_close(_coreQuery);
        }
    }

    private void UpdateElapsedTime()
    {
        var elapsed = _jobClock.Elapsed;
        ElapsedTime.Text = $"Elapsed · {(int)elapsed.TotalHours:00}:{elapsed.Minutes:00}:{elapsed.Seconds:00}";
    }

    private void AddPoint(int metric, double value, long time)
    {
        var samples = _history[metric];
        samples.RemoveAll(point => point.Time < time - 60000);
        samples.Add(new HistoryPoint(time, value));
    }

    private void OnMetricChanged(object? sender, SelectionChangedEventArgs e)
    {
        if (_ready) RefreshCharts();
    }

    private void RefreshCharts()
    {
        int index = Math.Max(0, MetricRail.SelectedIndex);
        double cudaScale = Math.Max(1, Math.Ceiling(_history[2].Select(point => point.Value).DefaultIfEmpty().Max()));
        double workerScale = Math.Max(4, _history[3].Select(point => point.Value).DefaultIfEmpty().Max());
        double[] scales = [100, 100, cudaScale, workerScale];
        CpuMini.Update(_history[0], scales[0], _lastSample);
        MemoryMini.Update(_history[1], scales[1], _lastSample);
        CudaMini.Update(_history[2], scales[2], _lastSample);
        WorkerMini.Update(_history[3], scales[3], _lastSample);
        DashboardActivityChart.Update(_history[0], 100, _lastSample);
        ActivityHistory.Update(_history[index], scales[index], _lastSample);
        string[] titles = ["CPU activity", "Memory activity", "CUDA Delta activity", "Archive worker activity"];
        string[] captions = ["System utilization", "Physical memory in use", "Completed GPU blocks per second", "Concurrent CPU archive workers"];
        string[] values = [SystemCpuText.Text ?? "", MemoryText.Text ?? "", CudaRateText.Text ?? "", WorkerRateText.Text ?? ""];
        MemoryComposition.IsVisible = index == 1;
        MetricTitle.Text = titles[index];
        MetricCaption.Text = $"{captions[index]} over the last 60 seconds";
        MetricValue.Text = values[index];
        MetricScale.Text = index < 2 ? "100%" : $"{scales[index]:0}";
        MetricDetails.Text = string.IsNullOrEmpty(_details[index]) ? "Waiting for live samples…" : _details[index];
    }

    private void OnNavigate(object? sender, RoutedEventArgs e)
    {
        if (sender is not Button { Tag: string page }) return;
        Navigate(page);
    }

    private void Navigate(string page)
    {
        foreach (var item in SidebarNavigation.Children.OfType<Button>())
            item.Classes.Set("selected", Equals(item.Tag, page));

        PageTitle.Text = page;
        MonitorPage.IsVisible = page == "Activity monitor";
        DashboardPage.IsVisible = page == "Dashboard";
        JobActivityPage.IsVisible = page == "Job activity";
        ProfilePage.IsVisible = page == "Profile";
        SettingsPage.IsVisible = page == "Settings";
        WorkspacePage.IsVisible = !MonitorPage.IsVisible && !DashboardPage.IsVisible &&
                                  !JobActivityPage.IsVisible && !ProfilePage.IsVisible && !SettingsPage.IsVisible;
        AddArea.IsVisible = WorkspacePage.IsVisible;
        DropArea.IsVisible = WorkspacePage.IsVisible;
        CompressFile.IsVisible = page == "Compress";
        RestoreFile.IsVisible = page == "Decompress";
        EncryptFile.IsVisible = page == "Encrypt";
        DecryptFile.IsVisible = page == "Decrypt";
        CompressionEffortPanel.IsVisible = page is "Compress" or "Encrypt";
        EncryptionFormatPanel.IsVisible = page == "Encrypt";
        OperationBar.IsVisible = CompressFile.IsVisible || RestoreFile.IsVisible || EncryptFile.IsVisible || DecryptFile.IsVisible;
        UpdateActions();
        PageSubtitle.Text = page switch
        {
            "Dashboard" => "Archive operations and live system activity.",
            "Compress" => "Create a ZIP that keeps original file names and formats. Savings depend on the contents.",
            "Decompress" => "Choose a ZIP archive to restore its file or folder.",
            "Encrypt" => "Choose a local file or folder to create a password-protected archive.",
            "Decrypt" => "Choose an encrypted archive to authenticate and restore its contents.",
            "Profile" => "Manage the optional lock for this workspace.",
            "Settings" => "Choose how the desktop app starts archive jobs.",
            "Job activity" => "Follow the actual stages, results, and output path of each archive job.",
            "Activity monitor" => "Measures what the computer is doing. Open Job Activity to see what ParaSeal is doing.",
            _ => "Add and browse the files used by archive jobs."
        };
    }
}

