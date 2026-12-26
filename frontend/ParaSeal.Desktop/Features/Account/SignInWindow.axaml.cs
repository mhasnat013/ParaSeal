using System.Text;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Interactivity;
using ParaSeal.Desktop.Shell;

namespace ParaSeal.Desktop.Features.Account;

public sealed partial class SignInWindow : Window
{
    public SignInWindow()
    {
        InitializeComponent();
        RefreshProfile();
        Opened += (_, _) => AccessPassword.Focus();
    }

    private void RefreshProfile()
    {
        bool create = !File.Exists(WorkspacePreferences.ProfilePath);
        SignInHeading.Text = create ? "Set up local access" : "Sign in to ParaSeal";
        SignInHint.Text = create ? "Create a password for opening this workspace." : "Enter your workspace access password.";
        ConfirmGroup.IsVisible = create;
        SubmitAccess.Content = create ? "Create local profile" : "Sign in";
    }

    private async void OnSubmit(object? sender, RoutedEventArgs e)
    {
        if (!SubmitAccess.IsEnabled) return;
        bool create = ConfirmGroup.IsVisible;
        string password = AccessPassword.Text ?? "";
        if (password.Length == 0 || Encoding.UTF8.GetByteCount(password) > 1024)
        {
            SignInStatus.Text = "Enter a password between 1 and 1,024 UTF-8 bytes.";
            return;
        }
        if (create && password != ConfirmAccess.Text)
        {
            SignInStatus.Text = "The two passwords differ.";
            return;
        }

        SubmitAccess.IsEnabled = false;
        AccessPassword.Text = ConfirmAccess.Text = "";
        SignInStatus.Text = "Checking local access…";
        try
        {
            int status = await Task.Run(() => create ? WorkspacePreferences.ChangePassword(password)
                                                     : WorkspacePreferences.Verify(password));
            if (status == 0)
            {
                if (!IsVisible) return;
                var shell = new MainWindow();
                if (Application.Current?.ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
                    desktop.MainWindow = shell;
                shell.Show();
                Close();
                return;
            }
            SignInStatus.Text = status == 8 ? "That password did not match."
                : status == 3 ? "A local profile already exists. Sign in to continue."
                : "ParaSeal could not open the local profile.";
            RefreshProfile();
        }
        catch (Exception error)
        {
            SignInStatus.Text = error.Message;
        }
        finally
        {
            SubmitAccess.IsEnabled = true;
        }
    }
}
