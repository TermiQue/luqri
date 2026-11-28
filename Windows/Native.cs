using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Input;
using System.Windows.Interop;
using Drawing = System.Drawing;
using Forms = System.Windows.Forms;

namespace Luqri;

internal static class Native
{
    [DllImport("user32", SetLastError = true)] internal static extern bool RegisterHotKey(nint window, int id, uint modifiers, uint key);
    [DllImport("user32")] internal static extern bool UnregisterHotKey(nint window, int id);
    [DllImport("user32")] internal static extern nint GetForegroundWindow();
    [DllImport("user32")] internal static extern bool SetForegroundWindow(nint window);
    [DllImport("user32")] internal static extern bool AllowSetForegroundWindow(int processId);
    [DllImport("user32")] internal static extern uint GetWindowThreadProcessId(nint window, out uint processId);
    [DllImport("user32")] internal static extern uint GetClipboardSequenceNumber();
    [DllImport("user32")] internal static extern nint GetClipboardOwner();
    [DllImport("user32")] internal static extern short GetAsyncKeyState(int key);
    [DllImport("user32")] private static extern uint SendInput(uint count, Input[] inputs, int size);
    [DllImport("user32")] private static extern uint GetDpiForWindow(nint window);
    [DllImport("user32")] private static extern bool SetWindowPos(nint window, nint after, int x, int y, int width, int height, uint flags);
    [DllImport("user32")] private static extern bool GetWindowRect(nint window, out WindowRect rect);
    [DllImport("dwmapi")] internal static extern int DwmFlush();
    [DllImport("dwmapi")] private static extern int DwmSetWindowAttribute(nint window, uint attribute, ref int value, uint size);

    private const uint DontSize = 0x0001;
    private const uint DontChangeZOrder = 0x0004;
    private const uint DontActivate = 0x0010;
    private const uint CloakWindow = 13;

    [StructLayout(LayoutKind.Sequential)]
    private struct WindowRect { public int Left, Top, Right, Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    private struct Input { public uint Type; public InputData Data; }

    [StructLayout(LayoutKind.Explicit)]
    private struct InputData
    {
        [FieldOffset(0)] public KeyboardInput Keyboard;
        [FieldOffset(0)] public MouseInput Mouse;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct KeyboardInput
    {
        public ushort Key, ScanCode;
        public uint Flags, Time;
        public nuint ExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct MouseInput
    {
        public int X, Y;
        public uint MouseData, Flags, Time;
        public nuint ExtraInfo;
    }

    internal static bool CopyKeystroke()
    {
        var inputs = new[] { KeyInput(0x11), KeyInput(0x43), KeyInput(0x43, true), KeyInput(0x11, true) };
        return SendInput((uint)inputs.Length, inputs, Marshal.SizeOf<Input>()) == inputs.Length;
    }

    private static Input KeyInput(ushort key, bool up = false) => new()
    {
        Type = 1, Data = new() { Keyboard = new() { Key = key, Flags = up ? 2u : 0u } }
    };

    internal static bool IsDown(int key) => GetAsyncKeyState(key) < 0;

    internal static nint WindowHandle(Window window) => new WindowInteropHelper(window).EnsureHandle();

    internal static double KeepTranslationOnScreen(Window window)
    {
        var handle = WindowHandle(window);
        var work = Forms.Screen.FromHandle(handle).WorkingArea;
        const int margin = 8;
        var scale = Math.Max(96, GetDpiForWindow(handle)) / 96.0;
        if (!GetWindowRect(handle, out var rect)) return work.Height / scale;
        var x = Math.Clamp(rect.Left, work.Left + margin, Math.Max(work.Left + margin, work.Right - margin - (rect.Right - rect.Left)));
        var minimumVisibleHeight = (int)Math.Ceiling(140 * scale);
        var y = Math.Clamp(rect.Top, work.Top + margin, Math.Max(work.Top + margin, work.Bottom - margin - minimumVisibleHeight));
        window.MaxHeight = Math.Max(1, (work.Bottom - margin - y) / scale);
        if (x != rect.Left || y != rect.Top) SetWindowPos(handle, 0, x, y, 0, 0, DontChangeZOrder | DontActivate | DontSize);
        return work.Height / scale;
    }

    internal static void FitOverlay(Window window, Drawing.Rectangle bounds)
    {
        var hwnd = WindowHandle(window);
        SetWindowPos(hwnd, 0, bounds.X, bounds.Y, bounds.Width, bounds.Height, DontChangeZOrder | DontActivate);
        var scale = Math.Max(96, GetDpiForWindow(hwnd)) / 96.0;
        window.Width = bounds.Width / scale;
        window.Height = bounds.Height / scale;
        SetWindowPos(hwnd, 0, bounds.X, bounds.Y, bounds.Width, bounds.Height, DontChangeZOrder | DontActivate);
    }

    internal static void ShowPositioned(Window window, Drawing.Point anchor, bool aboveCenter = false, bool byCursor = false,
        Action<double>? setScreenHeight = null)
    {
        window.WindowStartupLocation = WindowStartupLocation.Manual;
        var hwnd = WindowHandle(window);
        var screen = Forms.Screen.FromPoint(anchor);
        var work = screen.WorkingArea;
        const uint moveOnly = DontChangeZOrder | DontActivate | DontSize;
        var margin = aboveCenter ? 8 : 4;
        var cloak = 1;
        // Hide the whole HWND, including the title bar, while WPF attaches and measures its content.
        var cloaked = DwmSetWindowAttribute(hwnd, CloakWindow, ref cloak, sizeof(int)) >= 0;
        var hideLayer = !cloaked && window.AllowsTransparency;
        var opacity = window.Opacity;
        var activate = window.ShowActivated;
        if (hideLayer) window.SetCurrentValue(UIElement.OpacityProperty, 0.0);

        try
        {
            SetWindowPos(hwnd, 0, work.Left + work.Width / 2, work.Top + work.Height / 2, 0, 0, moveOnly);
            var scale = Math.Max(96, GetDpiForWindow(hwnd)) / 96.0;
            window.MaxWidth = Math.Max(1, work.Width / scale - 16);
            window.MaxHeight = Math.Max(1, work.Height / scale - 16);
            setScreenHeight?.Invoke(work.Height / scale);
            Position(scale);
            window.ShowActivated = false;
            window.Show();
            window.UpdateLayout();
            Position();
            if (aboveCenter)
            {
                KeepTranslationOnScreen(window);
                window.UpdateLayout();
            }
        }
        finally
        {
            window.ShowActivated = activate;
            if (hideLayer) window.SetCurrentValue(UIElement.OpacityProperty, opacity);
            if (cloaked)
            {
                cloak = 0;
                DwmSetWindowAttribute(hwnd, CloakWindow, ref cloak, sizeof(int));
            }
        }
        if (activate && window.IsVisible) window.Activate();

        void Position(double? initialScale = null)
        {
            if (!GetWindowRect(hwnd, out var rect)) return;
            var width = rect.Right - rect.Left;
            var height = rect.Bottom - rect.Top;
            var x = byCursor ? anchor.X + 12 : work.Left + (work.Width - width) / 2;
            var y = byCursor ? anchor.Y + 12 : work.Top + (work.Height - height) / 2;
            if (aboveCenter) y -= (int)(screen.Bounds.Height * 0.12);
            x = Math.Clamp(x, work.Left + margin, Math.Max(work.Left + margin, work.Right - width - margin));
            y = Math.Clamp(y, work.Top + margin, Math.Max(work.Top + margin, work.Bottom - height - margin));
            if (initialScale is { } scale)
            {
                window.Left = x / scale;
                window.Top = y / scale;
            }
            SetWindowPos(hwnd, 0, x, y, 0, 0, moveOnly);
        }
    }
}

internal sealed class GlobalShortcuts : IDisposable
{
    private sealed class ShortcutWindow(Action<Command> invoked) : Forms.NativeWindow
    {
        protected override void WndProc(ref Forms.Message message)
        {
            if (message.Msg == 0x0312) invoked((Command)message.WParam);
            else base.WndProc(ref message);
        }
    }

    private readonly ShortcutWindow source;
    private readonly Preferences preferences;
    private readonly HashSet<Command> unavailable = new();
    public event Action<Command>? Invoked;

    public GlobalShortcuts(Preferences preferences)
    {
        this.preferences = preferences;
        source = new ShortcutWindow(command => Invoked?.Invoke(command));
        source.CreateHandle(new Forms.CreateParams { Caption = "Luqri hotkeys", Parent = new nint(-3) });
        RegisterAll();
    }

    public bool IsUnavailable(Command command) => unavailable.Contains(command);
    public Command[] Unavailable => unavailable.ToArray();

    public string? Change(CommandInfo command, Shortcut shortcut)
    {
        if (!shortcut.IsValid) return "请同时按下 Ctrl、Alt 或 Win 与其他按键，并避开应用快捷键。";
        if (CommandInfo.All.Any(other => other.Id != command.Id && preferences.Binding(other) == shortcut))
            return "该组合已用于 Luqri 中的其他操作。";
        var previous = preferences.Binding(command);
        if (previous == shortcut && !IsUnavailable(command.Id)) return null;

        Native.UnregisterHotKey(source.Handle, (int)command.Id);
        if (!Register(command.Id, shortcut))
        {
            Register(command.Id, previous);
            return "Windows 未能注册该组合，可能已被系统或其他应用占用。";
        }

        var hadBinding = preferences.Bindings.TryGetValue(command.Id, out var oldBinding);
        preferences.Bindings[command.Id] = shortcut;
        try { SaveBindings(); }
        catch (Exception error)
        {
            if (hadBinding) preferences.Bindings[command.Id] = oldBinding!;
            else preferences.Bindings.Remove(command.Id);
            Native.UnregisterHotKey(source.Handle, (int)command.Id);
            Register(command.Id, previous);
            return $"无法保存快捷键。{error.Message}";
        }
        return null;
    }

    public void RestoreDefaults()
    {
        var previous = preferences.Bindings.ToArray();
        preferences.Bindings.Clear();
        try { SaveBindings(); }
        catch
        {
            foreach (var (command, shortcut) in previous) preferences.Bindings.Add(command, shortcut);
            throw;
        }
        UnregisterAll();
        RegisterAll();
    }

    private void RegisterAll()
    {
        foreach (var command in CommandInfo.All) Register(command.Id, preferences.Binding(command));
    }

    private bool Register(Command command, Shortcut shortcut)
    {
        // ModifierKeys uses the same bit values as RegisterHotKey.
        var success = Native.RegisterHotKey(source.Handle, (int)command, (uint)shortcut.Modifiers | 0x4000,
            (uint)KeyInterop.VirtualKeyFromKey(shortcut.Key));
        if (success) unavailable.Remove(command);
        else unavailable.Add(command);
        return success;
    }

    private void SaveBindings()
    {
        var latest = Preferences.Load();
        latest.Bindings.Clear();
        foreach (var (command, shortcut) in preferences.Bindings) latest.Bindings.Add(command, shortcut);
        latest.Save();
    }

    private void UnregisterAll()
    {
        foreach (var command in CommandInfo.All) Native.UnregisterHotKey(source.Handle, (int)command.Id);
    }

    public void Dispose()
    {
        UnregisterAll();
        source.DestroyHandle();
    }
}
