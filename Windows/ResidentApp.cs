using System.Diagnostics;
using System.Net.Http;
using Drawing = System.Drawing;
using Forms = System.Windows.Forms;

namespace Luqri;

internal sealed class ResidentApp : Forms.ApplicationContext
{
    private sealed class Frontend(Process process, WindowSession link)
    {
        public Process Process { get; } = process;
        public WindowSession Link { get; } = link;
        public int Sequence { get; set; }
        public Dictionary<Guid, CancellationTokenSource> Requests { get; } = new();
    }

    private readonly Forms.WindowsFormsSynchronizationContext dispatcher = new();
    private readonly HttpClient http = new() { Timeout = TimeSpan.FromSeconds(20) };
    private readonly CancellationTokenSource lifetime = new();
    private readonly Preferences preferences = Preferences.Load();
    private readonly SelectionReader selection = new();
    private readonly CloudServices cloud;
    private readonly GlobalShortcuts shortcuts;
    private readonly Forms.NotifyIcon tray;
    private readonly Forms.ContextMenuStrip menu = new();
    private readonly Drawing.Icon icon;
    private readonly Dictionary<Command, Forms.ToolStripMenuItem> trayCommands = new();
    private readonly RegisteredWaitHandle settingsListener;
    private Drawing.Bitmap? textMenuIcon;
    private Drawing.Bitmap? ocrMenuIcon;
    private Frontend? frontend;
    private CancellationTokenSource? selectionWork;
    private nint trayForeground;

    public ResidentApp(EventWaitHandle requestSettings, bool showSettings)
    {
        cloud = new(http);
        shortcuts = new(preferences);
        shortcuts.Invoked += command => Run(command, Native.GetForegroundWindow());
        using var stream = typeof(ResidentApp).Assembly.GetManifestResourceStream("Luqri.Luqri.ico")!;
        using var resource = new Drawing.Icon(stream);
        icon = (Drawing.Icon)resource.Clone();
        tray = new Forms.NotifyIcon { Icon = icon, ContextMenuStrip = menu, Text = "Luqri", Visible = true };
        foreach (var command in CommandInfo.All)
        {
            var item = new Forms.ToolStripMenuItem(command.Title);
            item.Click += (_, _) =>
            {
                if (trayForeground != 0) Native.SetForegroundWindow(trayForeground);
                Run(command.Id, trayForeground);
            };
            trayCommands.Add(command.Id, item);
            menu.Items.Add(item);
        }
        menu.Opening += (_, _) => LoadMenuIcons();
        menu.Items.Add(new Forms.ToolStripSeparator());
        menu.Items.Add("设置…", null, (_, _) => ShowSettings());
        menu.Items.Add("退出 Luqri", null, (_, _) => ExitThread());
        tray.MouseDown += (_, e) => { if (e.Button == Forms.MouseButtons.Right) trayForeground = Native.GetForegroundWindow(); };
        tray.MouseClick += (_, e) => { if (e.Button == Forms.MouseButtons.Left) ShowSettings(); };
        RefreshTray();
        settingsListener = ThreadPool.RegisterWaitForSingleObject(requestSettings,
            (_, _) => dispatcher.Post(_ => ShowSettings(), null), null, Timeout.Infinite, false);
        var token = lifetime.Token;
        _ = Task.Run(() => TrackOcrUsageAsync(token), token);
        if (showSettings) dispatcher.Post(_ => ShowSettings(), null);
    }

    private void LoadMenuIcons()
    {
        if (textMenuIcon is not null) return;
        using var small = new Drawing.Icon(icon, 16, 16);
        textMenuIcon = small.ToBitmap();
        ocrMenuIcon = new(16, 16);
        using var graphics = Drawing.Graphics.FromImage(ocrMenuIcon);
        graphics.SmoothingMode = Drawing.Drawing2D.SmoothingMode.AntiAlias;
        graphics.ScaleTransform(0.65f, 0.65f);
        using var pen = new Drawing.Pen(Drawing.Color.DimGray, 1.8f)
        {
            StartCap = Drawing.Drawing2D.LineCap.Round, EndCap = Drawing.Drawing2D.LineCap.Round,
            LineJoin = Drawing.Drawing2D.LineJoin.Round
        };
        graphics.DrawLines(pen, new Drawing.Point[] { new(3, 7), new(3, 4), new(4, 3), new(7, 3) });
        graphics.DrawLines(pen, new Drawing.Point[] { new(17, 3), new(20, 3), new(21, 4), new(21, 7) });
        graphics.DrawLines(pen, new Drawing.Point[] { new(21, 17), new(21, 20), new(20, 21), new(17, 21) });
        graphics.DrawLines(pen, new Drawing.Point[] { new(7, 21), new(4, 21), new(3, 20), new(3, 17) });
        graphics.DrawLine(pen, 7, 8, 15, 8);
        graphics.DrawLine(pen, 7, 12, 17, 12);
        graphics.DrawLine(pen, 7, 16, 13, 16);
        foreach (var (command, item) in trayCommands) item.Image = command == Command.Recognize ? ocrMenuIcon : textMenuIcon;
    }

    private void RefreshTray()
    {
        foreach (var command in CommandInfo.All)
            trayCommands[command.Id].ShortcutKeyDisplayString = shortcuts.IsUnavailable(command.Id)
                ? "" : preferences.Binding(command).ToString();
    }

    private void Run(Command command, nint window)
    {
        selectionWork?.Cancel();
        var message = new WindowMessage(WindowAction.Command) { Command = command };
        Native.GetWindowThreadProcessId(window, out var owner);
        if (command != Command.Translate || owner == 0 || frontend?.Process.Id == owner)
        {
            Show(message);
            return;
        }
        var pending = selectionWork = CancellationTokenSource.CreateLinkedTokenSource(lifetime.Token);
        _ = TranslateSelectionAsync(window, message, Forms.Cursor.Position, pending);
    }

    private async Task TranslateSelectionAsync(nint window, WindowMessage message, Drawing.Point anchor,
        CancellationTokenSource pending)
    {
        try
        {
            string? text = null;
            try { text = await selection.ReadAsync(window, pending.Token); }
            catch (Exception error) when (!pending.IsCancellationRequested) { Debug.WriteLine(error.Message); }
            if (!pending.IsCancellationRequested)
                Show(message with { Text = Native.GetForegroundWindow() == window ? text : null }, anchor);
        }
        catch (OperationCanceledException) when (pending.IsCancellationRequested) { }
        finally
        {
            if (selectionWork == pending) selectionWork = null;
            pending.Dispose();
        }
    }

    private void ShowSettings()
    {
        selectionWork?.Cancel();
        Show(new(WindowAction.Settings));
    }

    private void Show(WindowMessage message, Drawing.Point? anchor = null)
    {
        try
        {
            if (frontend?.Process.HasExited == true) Disconnect(frontend);
            var session = frontend ??= StartFrontend();
            Native.AllowSetForegroundWindow(session.Process.Id);
            var cursor = anchor ?? Forms.Cursor.Position;
            _ = session.Link.TrySendAsync(message with
            {
                X = cursor.X, Y = cursor.Y, Sequence = ++session.Sequence, Unavailable = shortcuts.Unavailable
            });
        }
        catch (Exception error)
        {
            tray.ShowBalloonTip(4000, "Luqri", $"无法打开窗口。{error.Message}", Forms.ToolTipIcon.Warning);
        }
    }

    private Frontend StartFrontend()
    {
        var executable = Environment.ProcessPath ?? throw new InvalidOperationException("找不到 Luqri 程序路径。");
        var start = new ProcessStartInfo(executable)
        {
            UseShellExecute = false, RedirectStandardInput = true, RedirectStandardOutput = true, CreateNoWindow = true
        };
        if (Path.GetFileNameWithoutExtension(executable).Equals("dotnet", StringComparison.OrdinalIgnoreCase))
            start.ArgumentList.Add(typeof(ResidentApp).Assembly.Location);
        start.ArgumentList.Add("--window-session");
        var process = Process.Start(start) ?? throw new InvalidOperationException("无法启动 Luqri 窗口。");
        var link = new WindowSession(process.StandardOutput.BaseStream, process.StandardInput.BaseStream);
        var session = new Frontend(process, link);
        _ = link.ListenAsync(message => dispatcher.Post(_ => Receive(session, message), null),
            () => dispatcher.Post(_ => Disconnect(session), null));
        return session;
    }

    private async void Receive(Frontend session, WindowMessage message)
    {
        if (frontend != session) return;
        switch (message.Action)
        {
            case WindowAction.Idle:
                if (message.Sequence == session.Sequence) Disconnect(session);
                return;
            case WindowAction.Quit:
                ExitThread();
                return;
            case WindowAction.Cancel:
                if (session.Requests.TryGetValue(message.Id, out var pending)) pending.Cancel();
                return;
        }
        if (message.Id == Guid.Empty) return;
        using var current = CancellationTokenSource.CreateLinkedTokenSource(lifetime.Token);
        if (!session.Requests.TryAdd(message.Id, current)) return;
        var reply = new WindowMessage(WindowAction.Reply) { Id = message.Id };
        try
        {
            if (message.Action is WindowAction.ChangeShortcut or WindowAction.RestoreShortcuts)
            {
                if (message.Action == WindowAction.RestoreShortcuts) shortcuts.RestoreDefaults();
                else if (message.Binding is { } binding && CommandInfo.All.FirstOrDefault(item => item.Id == message.Command) is { } command)
                    reply = reply with { Error = shortcuts.Change(command, binding) };
                RefreshTray();
                _ = session.Link.TrySendAsync(new(WindowAction.Shortcuts) { Unavailable = shortcuts.Unavailable });
            }
            else reply = await Task.Run(() => RunCloudAsync(message, reply, current.Token), current.Token);
        }
        catch (OperationCanceledException) when (current.IsCancellationRequested) { return; }
        catch (Exception error) { reply = reply with { Error = CloudServices.DescribeError(message.Provider, error) }; }
        finally { session.Requests.Remove(message.Id); }
        if (!current.IsCancellationRequested) _ = session.Link.TrySendAsync(reply);
    }

    private async Task<WindowMessage> RunCloudAsync(WindowMessage message, WindowMessage reply, CancellationToken token)
    {
        var credentials = Preferences.RequireCredentials(message.Provider);
        var service = cloud[message.Provider];
        switch (message.Action)
        {
            case WindowAction.Translate when message.Text is { } input && TranslationLanguage.Find(message.Target) is { } target:
                var translated = await service.TranslateAsync(input, TranslationLanguage.Find(message.Source), target, credentials, token);
                return reply with { Text = translated };
            case WindowAction.Recognize when message.Payload is { Length: > 0 } pixels:
                return reply with { Text = await service.RecognizeAsync(pixels, credentials, token) };
            case WindowAction.ReadUsage:
                var usage = await service.ReadUsageAsync(message.Ocr, message.Cached, credentials, token);
                return reply with { Used = usage?.Used, CheckedAt = usage?.CheckedAt, Note = usage?.Note };
            default:
                return reply with { Error = "Luqri 收到无效的窗口请求。" };
        }
    }

    private async Task TrackOcrUsageAsync(CancellationToken token)
    {
        using var timer = new PeriodicTimer(TimeSpan.FromHours(1));
        try
        {
            do
            {
                try
                {
                    if (Preferences.ReadCredentials(CloudProvider.Volcengine) is { } credentials)
                        await cloud[CloudProvider.Volcengine].ReadUsageAsync(ocr: true, cached: false, credentials, token);
                }
                catch (Exception error) when (!token.IsCancellationRequested) { Debug.WriteLine(error.Message); }
            } while (await timer.WaitForNextTickAsync(token));
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
    }

    private void Disconnect(Frontend session)
    {
        if (frontend != session) return;
        frontend = null;
        foreach (var operation in session.Requests.Values.ToArray()) operation.Cancel();
        session.Link.Dispose();
        session.Process.Dispose();
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing)
        {
            lifetime.Cancel();
            if (frontend is { } session) Disconnect(session);
            settingsListener.Unregister(null);
            shortcuts.Dispose();
            tray.Dispose();
            menu.Dispose();
            ocrMenuIcon?.Dispose();
            textMenuIcon?.Dispose();
            icon.Dispose();
            http.Dispose();
            lifetime.Dispose();
            dispatcher.Dispose();
        }
        base.Dispose(disposing);
    }
}
