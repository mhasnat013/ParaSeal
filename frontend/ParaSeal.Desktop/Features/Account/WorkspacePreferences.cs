using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace ParaSeal.Desktop.Features.Account;

internal sealed record WorkspacePreferences(bool LockOnStart = false, int DefaultProvider = 0, bool AnimateJobs = true)
{
    private static readonly string DirectoryPath = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "ParaSeal");
    internal static string ProfilePath => Path.Combine(DirectoryPath, "local-profile.bin");
    private static string SettingsPath => Path.Combine(DirectoryPath, "workspace-settings.json");

    public static WorkspacePreferences Load()
    {
        try
        {
            return File.Exists(SettingsPath)
                ? JsonSerializer.Deserialize<WorkspacePreferences>(File.ReadAllText(SettingsPath)) ?? new()
                : new();
        }
        catch (IOException) { return new(); }
        catch (UnauthorizedAccessException) { return new(); }
        catch (JsonException) { return new(); }
    }

    public void Save()
    {
        Directory.CreateDirectory(DirectoryPath);
        string temporary = Path.Combine(DirectoryPath, $"settings-{Guid.NewGuid():N}.tmp");
        try
        {
            File.WriteAllText(temporary, JsonSerializer.Serialize(this));
            File.Move(temporary, SettingsPath, overwrite: true);
        }
        finally
        {
            if (File.Exists(temporary)) File.Delete(temporary);
        }
    }

    [DllImport("paraseal_native", CallingConvention = CallingConvention.Cdecl)]
    private static extern int ps_local_profile([MarshalAs(UnmanagedType.LPUTF8Str)] string path,
        [In] byte[] password, uint length, int create);

    public static int Verify(string password) => CheckProfile(ProfilePath, password, false);

    public static int ChangePassword(string password)
    {
        Directory.CreateDirectory(DirectoryPath);
        string temporary = Path.Combine(DirectoryPath, $"profile-{Guid.NewGuid():N}.tmp");
        try
        {
            int result = CheckProfile(temporary, password, true);
            if (result == 0) File.Move(temporary, ProfilePath, overwrite: true);
            return result;
        }
        finally
        {
            if (File.Exists(temporary)) File.Delete(temporary);
        }
    }

    private static int CheckProfile(string path, string password, bool create)
    {
        byte[] bytes = Encoding.UTF8.GetBytes(password);
        try { return ps_local_profile(path, bytes, (uint)bytes.Length, create ? 1 : 0); }
        finally { CryptographicOperations.ZeroMemory(bytes); }
    }
}
