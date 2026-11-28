using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Navigation;

namespace Luqri;

public partial class SettingsWindow : Window
{
    private sealed record ProviderChoice(CloudProvider Value, string Title)
    {
        public override string ToString() => Title;
    }

    private static readonly ProviderChoice[] Providers = CloudServices.Providers
        .Select(provider => new ProviderChoice(provider, CloudServices.Name(provider))).ToArray();

    private readonly Preferences preferences;
    private readonly WindowSession session;
    private readonly Func<Command, bool> isUnavailable;
    private readonly Action preferencesChanged;
    private readonly Action lightweightChanged;
    private readonly Dictionary<Command, (Button Button, TextBlock Warning)> shortcutWidgets = new();
    private readonly Dictionary<CloudProvider, Credentials> credentialDrafts = new();
    private CommandInfo? recording;
    private bool changingShortcuts;
    private bool updatingStartup;
    private readonly Dictionary<ContentControl, (CloudProvider Provider, CancellationTokenSource Cancellation)> usageRequests = new();
    private readonly Dictionary<(CloudProvider, bool), (decimal? Used, string Tooltip)> usageCache = new();
    private readonly HashSet<(CloudProvider, bool)> usageAttempted = new();
    private string billingMonth = "";
    private CloudProvider editingProvider;
    private bool initialized;

    internal SettingsWindow(Preferences preferences, WindowSession session, Func<Command, bool> isUnavailable,
        Action preferencesChanged, Action lightweightChanged)
    {
        this.preferences = preferences;
        this.session = session;
        this.isUnavailable = isUnavailable;
        this.preferencesChanged = preferencesChanged;
        this.lightweightChanged = lightweightChanged;
        InitializeComponent();
        using (var icon = typeof(App).Assembly.GetManifestResourceStream("Luqri.Luqri.ico"))
            if (icon is not null) Icon = System.Windows.Media.Imaging.BitmapFrame.Create(
                icon, System.Windows.Media.Imaging.BitmapCreateOptions.None, System.Windows.Media.Imaging.BitmapCacheOption.OnLoad);

        PopulateLanguage(SourceLanguage, "自动检测", preferences.Source);
        PopulateLanguage(TargetLanguage, "自动选择", preferences.Target);
        PopulateProvider(OcrProvider, preferences.OcrProvider);
        VolcengineCredentials.IsChecked = true;
        LightweightMode.IsChecked = preferences.LightweightMode;
        ReadStartupSetting();
        UpdateBillingLinks();
        EnableVolcengine.IsChecked = preferences.UsesTranslation(CloudProvider.Volcengine);
        EnableAliyun.IsChecked = preferences.UsesTranslation(CloudProvider.Aliyun);
        BuildShortcutRows();
        LoadCredentials();
        initialized = true;
        UpdateCredentialControls();
        UpdateShortcuts();
        void LoadUsage()
        {
            foreach (var provider in CloudServices.Providers) _ = RefreshUsageAsync(provider);
            _ = RefreshUsageAsync(preferences.OcrProvider, ocr: true);
        }
        Loaded += (_, _) => LoadUsage();
        Activated += (_, _) =>
        {
            ReadStartupSetting();
            LoadUsage();
        };
    }

    private void ReadStartupSetting()
    {
        updatingStartup = true;
        try { LaunchAtStartup.IsChecked = StartupRegistration.IsConfigured(); }
        catch (Exception error) { SetStartupStatus($"无法读取开机自启设置。{error.Message}"); }
        finally { updatingStartup = false; }
    }

    private void StartupChanged(object sender, RoutedEventArgs e)
    {
        if (!initialized || updatingStartup) return;
        var enabled = LaunchAtStartup.IsChecked == true;
        try
        {
            StartupRegistration.SetConfigured(enabled);
            SetStartupStatus(null);
        }
        catch (Exception error)
        {
            updatingStartup = true;
            LaunchAtStartup.IsChecked = !enabled;
            updatingStartup = false;
            SetStartupStatus($"无法更新开机自启设置。{error.Message}");
        }
    }

    private void OpenStartupSettings(object sender, RoutedEventArgs e)
    {
        try { Process.Start(new ProcessStartInfo("ms-settings:startupapps") { UseShellExecute = true }); }
        catch (Exception error) { SetStartupStatus($"无法打开 Windows 启动应用设置。{error.Message}"); }
    }

    private void SetStartupStatus(string? message)
    {
        StartupStatus.Text = message ?? "";
        StartupStatus.Visibility = message is null ? Visibility.Collapsed : Visibility.Visible;
    }

    private void LightweightModeChanged(object sender, RoutedEventArgs e)
    {
        if (!initialized) return;
        var previous = preferences.LightweightMode;
        preferences.LightweightMode = LightweightMode.IsChecked == true;
        if (SavePreferences(notifyTranslation: false)) lightweightChanged();
        else
        {
            preferences.LightweightMode = previous;
            initialized = false;
            LightweightMode.IsChecked = previous;
            initialized = true;
        }
    }

    private static void PopulateProvider(ComboBox box, CloudProvider value)
    {
        box.ItemsSource = Providers;
        SelectProvider(box, value);
    }

    private static void SelectProvider(ComboBox box, CloudProvider value) =>
        box.SelectedItem = Providers.First(choice => choice.Value == value);

    private void UpdateBillingLinks()
    {
        OcrActivation.NavigateUri = new(preferences.OcrProvider == CloudProvider.Aliyun
            ? "https://ocr.console.aliyun.com/overview"
            : "https://console.volcengine.com/ai/ability/info/78");
        OcrBilling.NavigateUri = new(preferences.OcrProvider == CloudProvider.Aliyun
            ? "https://help.aliyun.com/zh/ocr/product-overview/pay-as-you-go"
            : "https://docs.volcengine.com/docs/large-model-of-image-generation/ability-to-introduce-1");
    }

    private static void PopulateLanguage(ComboBox box, string automatic, string? code)
    {
        var languages = new[] { new TranslationLanguage("", automatic) }.Concat(TranslationLanguage.All).ToArray();
        box.ItemsSource = languages;
        box.SelectedItem = languages.FirstOrDefault(language => language.Code == code) ?? languages[0];
    }

    private void BuildShortcutRows()
    {
        var index = 0;
        foreach (var command in CommandInfo.All)
        {
            var button = new Button
            {
                Style = (Style)FindResource("FlatButton"), FontFamily = new FontFamily("Consolas"),
                MinWidth = 72, VerticalAlignment = VerticalAlignment.Center, ToolTip = "点击录制快捷键，按 Esc 取消"
            };
            button.Click += (_, _) =>
            {
                recording = command;
                ShortcutStatus.Text = "按 Esc 取消录制";
                button.Focus();
                UpdateShortcuts();
            };
            var warning = new TextBlock { Text = "不可用", Margin = new(0, 0, 7, 0) };
            warning.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            var row = new DockPanel { Style = (Style)FindResource("Row") };
            DockPanel.SetDock(button, Dock.Right);
            DockPanel.SetDock(warning, Dock.Right);
            row.Children.Add(button);
            row.Children.Add(warning);
            row.Children.Add(new TextBlock { Text = command.Title });
            ShortcutRows.Children.Insert(index++, row);
            ShortcutRows.Children.Insert(index++, new Border { Style = (Style)FindResource("Divider") });
            shortcutWidgets.Add(command.Id, (button, warning));
        }
    }

    internal void UpdateShortcuts()
    {
        foreach (var command in CommandInfo.All)
        {
            var (button, warning) = shortcutWidgets[command.Id];
            button.Content = recording?.Id == command.Id ? "请按键…" : preferences.Binding(command).ToString();
            AutomationProperties.SetName(button, $"{command.Title} {button.Content}");
            warning.Visibility = isUnavailable(command.Id) ? Visibility.Visible : Visibility.Collapsed;
        }
    }

    internal bool HandleRegisteredShortcut(Command id)
    {
        if (changingShortcuts) return true;
        if (recording is null) return false;
        var binding = preferences.Binding(CommandInfo.All.Single(command => command.Id == id));
        _ = RecordShortcutAsync(binding);
        return true;
    }

    private async Task RecordShortcutAsync(Shortcut binding)
    {
        if (recording is not { } command || changingShortcuts) return;
        changingShortcuts = true;
        IsEnabled = false;
        try
        {
            await session.RequestAsync(new(WindowAction.ChangeShortcut) { Command = command.Id, Binding = binding }, CancellationToken.None);
            preferences.Bindings[command.Id] = binding;
            StopRecording();
        }
        catch (Exception error) { ShortcutStatus.Text = error.Message; }
        finally
        {
            IsEnabled = true;
            changingShortcuts = false;
            UpdateShortcuts();
        }
    }

    private void OnKeyDown(object sender, KeyEventArgs e)
    {
        var key = e.Key == Key.System ? e.SystemKey : e.Key;
        var modifiers = Keyboard.Modifiers;
        if (recording is not null)
        {
            e.Handled = true;
            if (e.IsRepeat || key is Key.None or Key.LeftCtrl or Key.RightCtrl or Key.LeftAlt or Key.RightAlt or
                Key.LeftShift or Key.RightShift or Key.LWin or Key.RWin) return;
            if (key == Key.Escape) StopRecording();
            else _ = RecordShortcutAsync(new(modifiers, key));
            return;
        }

        if (key == Key.Escape || (modifiers == ModifierKeys.Control && key == Key.W))
        {
            e.Handled = true;
            Close();
        }
        else if (modifiers == ModifierKeys.Control && key == Key.M)
        {
            e.Handled = true;
            WindowState = WindowState.Minimized;
        }
        else if (modifiers == ModifierKeys.Control && key == Key.H)
        {
            e.Handled = true;
            ((App)Application.Current).HideWindows();
        }
        else if (modifiers == ModifierKeys.Control && key == Key.Q)
        {
            e.Handled = true;
            ((App)Application.Current).Quit();
        }
    }

    private void StopRecording()
    {
        if (recording is null) return;
        recording = null;
        ShortcutStatus.Text = "";
        UpdateShortcuts();
    }

    private void OnDeactivated(object? sender, EventArgs e) => StopRecording();

    private async void RestoreDefaults(object sender, RoutedEventArgs e)
    {
        if (changingShortcuts) return;
        StopRecording();
        changingShortcuts = true;
        IsEnabled = false;
        try
        {
            await session.RequestAsync(new(WindowAction.RestoreShortcuts), CancellationToken.None);
            preferences.Bindings.Clear();
            UpdateShortcuts();
        }
        catch (Exception error) { ShortcutStatus.Text = error.Message; }
        finally { IsEnabled = true; changingShortcuts = false; }
    }

    private void LanguageChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!initialized) return;
        var previousSource = preferences.Source;
        var previousTarget = preferences.Target;
        preferences.Source = TranslationLanguage.Find((SourceLanguage.SelectedItem as TranslationLanguage)?.Code)?.Code;
        preferences.Target = TranslationLanguage.Find((TargetLanguage.SelectedItem as TranslationLanguage)?.Code)?.Code;
        if (SavePreferences()) return;
        preferences.Source = previousSource;
        preferences.Target = previousTarget;
        initialized = false;
        PopulateLanguage(SourceLanguage, "自动检测", previousSource);
        PopulateLanguage(TargetLanguage, "自动选择", previousTarget);
        initialized = true;
    }

    private void TranslationChanged(object sender, RoutedEventArgs e)
    {
        if (!initialized) return;
        var provider = sender == EnableAliyun ? CloudProvider.Aliyun : CloudProvider.Volcengine;
        var previous = preferences.TranslationProviders;
        preferences.TranslationProviders = CloudServices.Providers.Where(item =>
            (item == CloudProvider.Aliyun ? EnableAliyun : EnableVolcengine).IsChecked == true).ToArray();
        if (SavePreferences()) _ = RefreshUsageAsync(provider);
        else
        {
            preferences.TranslationProviders = previous;
            initialized = false;
            ((CheckBox)sender).IsChecked = preferences.UsesTranslation(provider);
            initialized = true;
        }
    }

    private void OcrProviderChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!initialized || OcrProvider.SelectedItem is not ProviderChoice choice) return;
        var previous = preferences.OcrProvider;
        preferences.OcrProvider = choice.Value;
        if (SavePreferences())
        {
            UpdateBillingLinks();
            _ = RefreshUsageAsync(choice.Value, ocr: true);
            return;
        }

        preferences.OcrProvider = previous;
        initialized = false;
        SelectProvider(OcrProvider, previous);
        initialized = true;
    }

    private bool SavePreferences(bool notifyTranslation = true)
    {
        try { preferences.Save(); }
        catch (Exception error)
        {
            MessageBox.Show(this, $"无法保存设置。{error.Message}", Title, MessageBoxButton.OK, MessageBoxImage.Error);
            return false;
        }
        if (notifyTranslation) preferencesChanged();
        return true;
    }

    private void LoadCredentials()
    {
        var secretTitle = editingProvider == CloudProvider.Aliyun ? "AccessKey Secret" : "Secret Access Key";
        SecretLabel.Content = secretTitle;
        AutomationProperties.SetName(SecretKey, secretTitle);
        CopySecretKey.ToolTip = $"复制 {secretTitle}";
        PasteSecretKey.ToolTip = $"粘贴 {secretTitle}";
        AutomationProperties.SetName(CopySecretKey, $"复制 {secretTitle}");
        AutomationProperties.SetName(PasteSecretKey, $"粘贴 {secretTitle}");
        CredentialStatus.Text = "";
        try
        {
            var credentials = Preferences.ReadCredentials(editingProvider);
            var fields = credentialDrafts.GetValueOrDefault(editingProvider) ?? credentials;
            AccessKey.Password = fields?.AccessKey ?? "";
            SecretKey.Password = fields?.SecretKey ?? "";
            RemoveKeys.Visibility = credentials is null ? Visibility.Collapsed : Visibility.Visible;
        }
        catch (Exception error)
        {
            AccessKey.Clear();
            SecretKey.Clear();
            RemoveKeys.Visibility = Visibility.Visible;
            CredentialStatus.Text = $"无法读取密钥。{error.Message}";
        }
    }

    private void CredentialProviderChanged(object sender, RoutedEventArgs e)
    {
        if (!initialized) return;
        var provider = sender == AliyunCredentials ? CloudProvider.Aliyun : CloudProvider.Volcengine;
        if (provider == editingProvider) return;
        credentialDrafts[editingProvider] = new(AccessKey.Password, SecretKey.Password);
        editingProvider = provider;
        LoadCredentials();
    }

    private void UpdateCredentialControls()
    {
        CopyAccessKey.IsEnabled = !string.IsNullOrWhiteSpace(AccessKey.Password);
        CopySecretKey.IsEnabled = !string.IsNullOrWhiteSpace(SecretKey.Password);
        SaveKeys.IsEnabled = CopyAccessKey.IsEnabled && CopySecretKey.IsEnabled;
    }

    private void CredentialChanged(object sender, RoutedEventArgs e)
    {
        if (initialized) UpdateCredentialControls();
    }

    private void PasteAccess(object sender, RoutedEventArgs e) => PasteKey(AccessKey);
    private void PasteSecret(object sender, RoutedEventArgs e) => PasteKey(SecretKey);
    private void CopyAccess(object sender, RoutedEventArgs e) => CopyKey(AccessKey);
    private void CopySecret(object sender, RoutedEventArgs e) => CopyKey(SecretKey);

    private void CopyKey(PasswordBox field)
    {
        try
        {
            Clipboard.SetText(field.Password);
            CredentialStatus.Text = "已复制密钥";
        }
        catch (ExternalException) { CredentialStatus.Text = "无法写入剪贴板，请重试。"; }
    }

    private void PasteKey(PasswordBox field)
    {
        try
        {
            var value = Clipboard.GetText().Trim();
            if (value.Length == 0)
            {
                CredentialStatus.Text = "剪贴板中没有可粘贴的文字。";
                return;
            }
            field.Password = value;
            CredentialStatus.Text = "";
        }
        catch (ExternalException) { CredentialStatus.Text = "无法读取剪贴板，请重试。"; }
    }

    private void SaveCredentials(object sender, RoutedEventArgs e)
    {
        try
        {
            var credentials = new Credentials(AccessKey.Password.Trim(), SecretKey.Password.Trim());
            if (credentials.AccessKey.Length == 0 || credentials.SecretKey.Length == 0) return;
            Preferences.SaveCredentials(editingProvider, credentials);
            AccessKey.Password = credentials.AccessKey;
            SecretKey.Password = credentials.SecretKey;
            RemoveKeys.Visibility = Visibility.Visible;
            CredentialStatus.Text = "密钥已保存";
            CredentialsChanged();
        }
        catch (Exception error) { CredentialStatus.Text = error.Message; }
    }

    private void RemoveCredentials(object sender, RoutedEventArgs e)
    {
        try
        {
            Preferences.RemoveCredentials(editingProvider);
            AccessKey.Clear();
            SecretKey.Clear();
            RemoveKeys.Visibility = Visibility.Collapsed;
            CredentialStatus.Text = "密钥已移除";
            CredentialsChanged();
        }
        catch (Exception error) { CredentialStatus.Text = error.Message; }
    }

    private void CredentialsChanged()
    {
        credentialDrafts.Remove(editingProvider);
        foreach (var key in new[] { (editingProvider, false), (editingProvider, true) })
        {
            usageCache.Remove(key);
            usageAttempted.Remove(key);
        }
        preferencesChanged();
        if (preferences.UsesTranslation(editingProvider)) _ = RefreshUsageAsync(editingProvider, restart: true);
        if (editingProvider == preferences.OcrProvider) _ = RefreshUsageAsync(editingProvider, ocr: true, restart: true);
    }

    private void UsageHovered(object sender, System.Windows.Input.MouseEventArgs e) => RequestUsage(sender);
    private void UsageClicked(object sender, RoutedEventArgs e) => RequestUsage(sender);

    private void RequestUsage(object sender)
    {
        var ocr = sender == OcrUsageRing;
        var provider = ocr ? preferences.OcrProvider : sender == AliyunUsageRing ? CloudProvider.Aliyun : CloudProvider.Volcengine;
        _ = RefreshUsageAsync(provider, ocr, requested: true);
    }

    private async Task RefreshUsageAsync(CloudProvider provider, bool ocr = false, bool restart = false, bool requested = false)
    {
        var ring = ocr ? OcrUsageRing : provider == CloudProvider.Aliyun ? AliyunUsageRing : VolcengineUsageRing;
        var enabled = ocr || preferences.UsesTranslation(provider);
        ring.Visibility = enabled ? Visibility.Visible : Visibility.Hidden;
        if (usageRequests.TryGetValue(ring, out var previous))
        {
            if (enabled && !restart && previous.Provider == provider) return;
            usageRequests.Remove(ring);
            previous.Cancellation.Cancel();
        }
        if (!enabled) return;
        var key = (provider, ocr);
        var quota = ocr
            ? (provider == CloudProvider.Volcengine ? VolcengineOcrUsage.Limit : Aliyun.FreeOcrCalls)
            : (provider == CloudProvider.Aliyun ? Aliyun.FreeCharacters : Volcengine.FreeCharacters);
        var now = DateTimeOffset.UtcNow;
        var month = CloudServices.BillingMonth(now);
        if (month != billingMonth)
        {
            foreach (var old in usageCache.Keys.Where(item => item != (CloudProvider.Volcengine, true)).ToArray())
            {
                usageCache.Remove(old);
                usageAttempted.Remove(old);
            }
            billingMonth = month;
        }

        var loaded = usageCache.TryGetValue(key, out var view);
        if (loaded && (!requested || usageAttempted.Contains(key)))
        {
            DisplayUsage(ring, view.Used, quota, view.Tooltip);
            return;
        }

        using var current = new CancellationTokenSource();
        usageRequests[ring] = (provider, current);
        var cached = view.Used;
        DisplayUsage(ring, null, quota, "正在查询用量...");
        try
        {
            if (!loaded)
            {
                var snapshot = await session.RequestAsync(new(WindowAction.ReadUsage) { Provider = provider, Ocr = ocr, Cached = true }, current.Token);
                cached = snapshot.Used;
                if (!requested && snapshot.CheckedAt is { } checkedAt && now >= checkedAt && now - checkedAt < TimeSpan.FromHours(12))
                {
                    SetUsage(cached, snapshot.Note);
                    return;
                }
            }
            usageAttempted.Add(key);
            var result = await session.RequestAsync(new(WindowAction.ReadUsage) { Provider = provider, Ocr = ocr }, current.Token);
            SetUsage(result.Used ?? cached, result.Note);
        }
        catch (Exception error)
        {
            SetUsage(cached, CloudServices.DescribeError(provider, error));
        }
        finally
        {
            if (usageRequests.GetValueOrDefault(ring).Cancellation == current) usageRequests.Remove(ring);
        }

        void SetUsage(decimal? used, string? status)
        {
            if (current.IsCancellationRequested) return;
            var count = used is not { } total ? null : ocr
                ? FormattableString.Invariant($"{total:0}/{quota:0}次")
                : FormattableString.Invariant($"{total / 10000:0.00}/{quota / 10000:0.00}万字符");
            var tooltip = count is not null && status is not null ? count + "\n" + status
                : count ?? status ?? "悬停或按下以查询用量。";
            usageCache[key] = (used, tooltip);
            DisplayUsage(ring, used, quota, tooltip);
        }
    }

    private static void DisplayUsage(ContentControl ring, decimal? used, decimal quota, string tooltip)
    {
        ring.ToolTip = tooltip;
        AutomationProperties.SetName(ring, tooltip);
        var fraction = (double)Math.Clamp((used ?? 0) / quota, 0, 1);
        if (fraction == 0) { ring.Content = Geometry.Empty; return; }
        if (fraction >= 1) { ring.Content = new EllipseGeometry(new Point(8, 8), 6.5, 6.5); return; }
        var angle = fraction * Math.Tau;
        var end = new Point(8 + 6.5 * Math.Sin(angle), 8 - 6.5 * Math.Cos(angle));
        var path = new PathFigure { StartPoint = new(8, 1.5), IsFilled = false };
        path.Segments.Add(new ArcSegment(end, new Size(6.5, 6.5), 0, fraction > 0.5, SweepDirection.Clockwise, true));
        ring.Content = new PathGeometry([path]);
    }

    private void OnClosed(object? sender, EventArgs e)
    {
        foreach (var request in usageRequests.Values.ToArray()) request.Cancellation.Cancel();
    }

    private void OpenLink(object sender, RequestNavigateEventArgs e)
    {
        e.Handled = true;
        try { Process.Start(new ProcessStartInfo(e.Uri.AbsoluteUri) { UseShellExecute = true }); }
        catch (Exception error) { MessageBox.Show(this, error.Message, Title); }
    }
}
