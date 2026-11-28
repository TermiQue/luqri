using Microsoft.Win32;

namespace Luqri;

internal static class StartupRegistration
{
    internal const string Argument = "--startup";
    private const string KeyPath = @"Software\Microsoft\Windows\CurrentVersion\Run";
    private const string ValueName = "Luqri";

    public static bool IsConfigured()
    {
        using var key = Registry.CurrentUser.OpenSubKey(KeyPath);
        return key?.GetValue(ValueName) is string entry && !string.IsNullOrWhiteSpace(entry);
    }

    public static void SetConfigured(bool enabled)
    {
        if (!enabled)
        {
            using var existing = Registry.CurrentUser.OpenSubKey(KeyPath, writable: true);
            existing?.DeleteValue(ValueName, throwOnMissingValue: false);
            return;
        }

        var executable = Path.Combine(AppContext.BaseDirectory, "Luqri.exe");
        if (!File.Exists(executable)) throw new InvalidOperationException("找不到 Luqri.exe，无法设置开机自启。");
        var command = $"\"{executable}\" {Argument}";
        if (command.Length > 260) throw new InvalidOperationException("Luqri 的路径过长，无法设置开机自启。");
        using var key = Registry.CurrentUser.CreateSubKey(KeyPath)
            ?? throw new InvalidOperationException("无法访问 Windows 启动应用设置。");
        key.SetValue(ValueName, command, RegistryValueKind.String);
    }
}
