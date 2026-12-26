using System.Text;
using Avalonia.Interactivity;
using ParaSeal.Desktop.Features.Account;

namespace ParaSeal.Desktop.Shell;

public sealed partial class MainWindow
{
    private WorkspacePreferences _preferences = WorkspacePreferences.Load();
    private bool _savingProfile;

    private void InitializePreferences()
    {
        ProviderBox.SelectedIndex = 0;
        AnimateJobsToggle.IsChecked = _preferences.AnimateJobs;
        RefreshProfile();
    }

    private void RefreshProfile()
    {
        bool hasProfile = File.Exists(WorkspacePreferences.ProfilePath);
        CurrentPasswordRow.IsVisible = hasProfile;
        ProfileChangePassword.Content = hasProfile ? "Change password" : "Set local password";
        ProfileLockButton.Content = _preferences.LockOnStart ? "Turn off app lock" : "Turn on app lock";
        ProfileLockButton.IsEnabled = hasProfile && !_savingProfile;
        ProfileLockState.Text = _preferences.LockOnStart ? "App lock is on" : "App lock is off";
    }

    private void OnSaveSettings(object? sender, RoutedEventArgs e)
    {
        try
        {
            var preferences = _preferences with
            {
                AnimateJobs = AnimateJobsToggle.IsChecked == true
            };
            preferences.Save();
            _preferences = preferences;
            if (!preferences.AnimateJobs) ProcessingRobot.Classes.Remove("active");
            SettingsFeedback.Text = "Settings saved.";
        }
        catch (Exception error) { SettingsFeedback.Text = error.Message; }
    }

    private async void OnLockToggle(object? sender, RoutedEventArgs e)
    {
        if (_savingProfile) return;
        string password = CurrentProfilePassword.Text ?? "";
        await SaveProfile(async () =>
        {
            if (await Task.Run(() => WorkspacePreferences.Verify(password)) != 0)
                return "Enter your current workspace password.";
            var preferences = _preferences with { LockOnStart = !_preferences.LockOnStart };
            preferences.Save();
            _preferences = preferences;
            return preferences.LockOnStart ? "App lock enabled for future launches." : "App lock disabled.";
        });
    }

    private async void OnChangeProfilePassword(object? sender, RoutedEventArgs e)
    {
        if (_savingProfile) return;
        string previous = CurrentProfilePassword.Text ?? "";
        string password = NewProfilePassword.Text ?? "";
        if (password.Length < 8 || Encoding.UTF8.GetByteCount(password) > 1024)
        {
            ProfileFeedback.Text = "Use at least eight characters and no more than 1,024 UTF-8 bytes.";
            return;
        }
        if (password != ConfirmProfilePassword.Text)
        {
            ProfileFeedback.Text = "The new passwords differ.";
            return;
        }

        bool hasProfile = File.Exists(WorkspacePreferences.ProfilePath);
        await SaveProfile(async () =>
        {
            int result = await Task.Run(() =>
            {
                if (hasProfile && WorkspacePreferences.Verify(previous) != 0) return 8;
                return WorkspacePreferences.ChangePassword(password);
            });
            return result switch
            {
                0 => "Workspace password saved.",
                8 => "The current workspace password did not match.",
                _ => "ParaSeal could not save the workspace password."
            };
        });
    }

    private async Task SaveProfile(Func<Task<string>> action)
    {
        _savingProfile = true;
        RefreshProfile();
        ProfileChangePassword.IsEnabled = false;
        try { ProfileFeedback.Text = await action(); }
        catch (Exception error) { ProfileFeedback.Text = error.Message; }
        finally
        {
            CurrentProfilePassword.Text = NewProfilePassword.Text = ConfirmProfilePassword.Text = "";
            _savingProfile = false;
            ProfileChangePassword.IsEnabled = true;
            RefreshProfile();
        }
    }
}
