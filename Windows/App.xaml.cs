using System.Windows;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Microsoft.Win32;
using Drawing = System.Drawing;

namespace Luqri;

public partial class App : Application
{
    private readonly WindowSession session;
    private readonly ScreenCapture capture = new();
    private readonly DispatcherTimer idle = new(DispatcherPriority.Background) { Interval = TimeSpan.FromMilliseconds(500) };
    private Preferences preferences = null!;
    private SettingsWindow? settings;
    private TranslationWindow? translation;
    private Window? feedback;
    private CancellationTokenSource? work;
    private Command[] unavailable = [];
    private int sequence;

    internal App(WindowSession session)
    {
        this.session = session;
        ShutdownMode = ShutdownMode.OnExplicitShutdown;
    }

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        ApplyTheme();
        preferences = Preferences.Load();
        idle.Tick += (_, _) =>
        {
            idle.Stop();
            if (IsIdle) _ = session.TrySendAsync(new(WindowAction.Idle) { Sequence = sequence });
        };
        _ = session.ListenAsync(message => Dispatcher.BeginInvoke(() => Receive(message)),
            () => Dispatcher.BeginInvoke(ShutdownFrontend));
    }

    private void Receive(WindowMessage message)
    {
        if (message.Unavailable is { } shortcuts)
        {
            unavailable = shortcuts;
            settings?.UpdateShortcuts();
        }
        if (message.Action is not (WindowAction.Settings or WindowAction.Command)) return;
        sequence = message.Sequence;
        idle.Stop();
        var anchor = new Drawing.Point(message.X, message.Y);
        if (message.Action == WindowAction.Settings) ShowSettings(anchor);
        else if (settings?.HandleRegisteredShortcut(message.Command) != true)
            _ = RunAsync(message.Command, message.Text, anchor);
    }

    private bool IsIdle => settings is null && translation is null && feedback is null && work is null;

    private void ScheduleIdle()
    {
        if (IsIdle && !Dispatcher.HasShutdownStarted) idle.Start();
    }

    private void ApplyTheme()
    {
        if (SystemParameters.HighContrast) return;
        var light = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize",
            "AppsUseLightTheme", 1);
        if (light is not 0) return;
        var colors = new Dictionary<string, string>
        {
            ["Surface"] = "#232323", ["SettingsCard"] = "#292929",
            ["Ink"] = "#F4F4F4", ["Muted"] = "#B8B8B8", ["Line"] = "#494949",
            ["Hover"] = "#454545", ["ButtonFill"] = "#434343", ["FocusRing"] = "#659DFC",
            ["Danger"] = "#FF9D97",
            ["TranslationSurface"] = "#1E1E1E", ["TranslationCard"] = "#2A2A2A",
            ["TranslationOutline"] = "#454545", ["TranslationAccent"] = "#0A84FF", ["TranslationFocus"] = "#800A84FF"
        };
        foreach (var (name, hex) in colors)
            Resources[name] = new System.Windows.Media.SolidColorBrush((System.Windows.Media.Color)
                System.Windows.Media.ColorConverter.ConvertFromString(hex));
    }

    private void ShowSettings(Drawing.Point anchor)
    {
        if (settings is null)
        {
            var window = new SettingsWindow(preferences, session, command => unavailable.Contains(command),
                () => translation?.PreferencesChanged(), ApplyLightweightMode);
            settings = window;
            window.Closed += (_, _) => { settings = null; ScheduleIdle(); };
            Native.ShowPositioned(window, anchor);
        }
        else
        {
            if (settings.WindowState == WindowState.Minimized) settings.WindowState = WindowState.Normal;
            if (!settings.IsVisible) settings.Show();
            settings.Activate();
        }
    }

    internal void HideWindows()
    {
        work?.Cancel();
        capture.Cancel();
        feedback?.Close();
        translation?.Dismiss();
        settings?.Close();
        ScheduleIdle();
    }

    internal void Quit() => _ = session.TrySendAsync(new(WindowAction.Quit));

    private void ApplyLightweightMode()
    {
        if (preferences.LightweightMode && translation is { IsVisible: false } cached) cached.Destroy();
    }

    private void ShutdownFrontend()
    {
        translation?.Destroy();
        Shutdown();
    }

    private async Task RunAsync(Command command, string? input, Drawing.Point anchor)
    {
        work?.Cancel();
        capture.Cancel();
        feedback?.Close();
        var current = work = new CancellationTokenSource();
        var ocrProvider = preferences.OcrProvider;
        try
        {
            if (command == Command.Translate)
            {
                await ShowTranslationAsync(anchor, input);
                return;
            }

            translation?.Dismiss();
            var translate = command == Command.ScreenshotTranslate;
            var region = await capture.SelectAsync(restoreFocus: !translate);
            current.Token.ThrowIfCancellationRequested();
            if (region is null) return;
            anchor = region.Anchor;
            var pixels = await Task.Run(() => ScreenCapture.Capture(region), current.Token);
            current.Token.ThrowIfCancellationRequested();
            if (translate) await ShowTranslationAsync(anchor, image: pixels, ocrProvider: ocrProvider);
            else
            {
                var text = await FrontendOcr.RecognizeAsync(session, ocrProvider, pixels, current.Token);
                current.Token.ThrowIfCancellationRequested();
                Clipboard.SetText(text);
            }
        }
        catch (OperationCanceledException) when (current.IsCancellationRequested) { }
        catch (Exception error)
        {
            if (!current.IsCancellationRequested)
            {
                if (command == Command.Translate) await ShowTranslationAsync(anchor);
                else ShowOcrError(CloudServices.DescribeError(ocrProvider, error), anchor);
            }
        }
        finally
        {
            if (work == current) work = null;
            current.Dispose();
            ScheduleIdle();
        }
    }

    private Task ShowTranslationAsync(Drawing.Point anchor, string? text = null,
        BitmapSource? image = null, CloudProvider ocrProvider = CloudProvider.Volcengine)
    {
        translation?.Dismiss();
        var window = translation ?? CreateTranslationWindow();
        window.PrepareToShow();
        var loading = window.LoadAsync(text, image, ocrProvider);
        Native.ShowPositioned(window, anchor, aboveCenter: true, setScreenHeight: window.SetScreenHeight);
        window.FocusEditor();
        return loading;
    }

    private TranslationWindow CreateTranslationWindow()
    {
        var window = new TranslationWindow(preferences, session, () => ShowSettings(System.Windows.Forms.Cursor.Position));
        translation = window;
        window.Closed += (_, _) => { translation = null; ScheduleIdle(); };
        DispatcherOperation? positionUpdate = null;
        void SchedulePositionUpdate()
        {
            if (positionUpdate is { Status: DispatcherOperationStatus.Pending }) return;
            positionUpdate = window.Dispatcher.BeginInvoke(DispatcherPriority.Loaded, () =>
            {
                if (window.IsVisible) window.SetScreenHeight(Native.KeepTranslationOnScreen(window));
            });
        }
        window.SizeChanged += (_, _) => SchedulePositionUpdate();
        window.LocationChanged += (_, _) => SchedulePositionUpdate();
        return window;
    }

    private void ShowOcrError(string text, Drawing.Point anchor)
    {
        feedback?.Close();
        var label = new System.Windows.Controls.TextBlock { Text = text, TextWrapping = TextWrapping.Wrap, MaxWidth = 316 };
        label.SetResourceReference(System.Windows.Controls.TextBlock.ForegroundProperty, "Ink");
        var card = new System.Windows.Controls.Border
        {
            Padding = new(12, 9, 12, 9), CornerRadius = new(9), BorderThickness = new(1), Child = label
        };
        card.SetResourceReference(System.Windows.Controls.Border.BackgroundProperty, "Surface");
        card.SetResourceReference(System.Windows.Controls.Border.BorderBrushProperty, "Line");
        var window = new Window
        {
            Title = "OCR 识别失败", SizeToContent = SizeToContent.WidthAndHeight, Topmost = true,
            AllowsTransparency = true, WindowStyle = WindowStyle.None, ResizeMode = ResizeMode.NoResize,
            Background = System.Windows.Media.Brushes.Transparent, Content = card,
            ShowInTaskbar = false, ShowActivated = false, FontSize = 13
        };
        var timer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(4) };
        timer.Tick += (_, _) => window.Close();
        window.MouseLeftButtonDown += (_, _) => window.Close();
        window.Closed += (_, _) => { timer.Stop(); feedback = null; ScheduleIdle(); };
        feedback = window;
        Native.ShowPositioned(window, anchor, byCursor: true);
        timer.Start();
    }

    protected override void OnExit(ExitEventArgs e)
    {
        idle.Stop();
        work?.Cancel();
        capture.Cancel();
        session.Dispose();
        base.OnExit(e);
    }
}

internal static class FrontendOcr
{
    private static readonly SemaphoreSlim encoding = new(1, 1);

    public static async Task<string> RecognizeAsync(WindowSession session, CloudProvider provider, BitmapSource image,
        CancellationToken token)
    {
        await encoding.WaitAsync(token).ConfigureAwait(false);
        byte[] payload;
        try
        {
            payload = await Task.Run(() => provider == CloudProvider.Aliyun
                ? OcrImage.EncodeAliyun(image, token) : OcrImage.Encode(image, token), token).ConfigureAwait(false);
        }
        finally { encoding.Release(); }
        var result = await session.RequestAsync(new(WindowAction.Recognize) { Provider = provider, Payload = payload }, token)
            .ConfigureAwait(false);
        return result.Text ?? throw new InvalidOperationException("OCR 未返回文字。");
    }
}
