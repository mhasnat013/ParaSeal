using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Markup.Xaml;
using ParaSeal.Desktop.Features.Account;
using ParaSeal.Desktop.Shell;

namespace ParaSeal.Desktop;

public sealed partial class App : Application
{
    public override void Initialize() => AvaloniaXamlLoader.Load(this);

    public override void OnFrameworkInitializationCompleted()
    {
        if (ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
            desktop.MainWindow = WorkspacePreferences.Load().LockOnStart ? new SignInWindow() : new MainWindow();

        base.OnFrameworkInitializationCompleted();
    }
}
