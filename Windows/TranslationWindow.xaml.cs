using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Speech.Synthesis;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace Luqri;

public partial class TranslationWindow : Window
{
    private readonly Preferences preferences;
    private readonly WindowSession session;
    private readonly Action openSettings;
    private readonly Dictionary<CloudProvider, TranslationResultCard> results = new();
    private CancellationTokenSource? work;
    private SpeechSynthesizer? speech;
    private TranslationResultCard? speakingResult;
    private bool tookFocus;
    private bool destroying;
    private int presentation;
    private bool loadingInput;
    private bool initialized;
    private bool hasText;
    private bool hasCharacters;
    private TranslationLanguage? resultLanguage;
    private string? inputError;
    private double screenHeight = double.PositiveInfinity;

    internal TranslationWindow(Preferences preferences, WindowSession session, Action openSettings)
    {
        this.preferences = preferences;
        this.session = session;
        this.openSettings = openSettings;
        InitializeComponent();
        initialized = true;
        Editor.SizeChanged += (_, _) => UpdateContentHeights();
        Loaded += (_, _) => Editor.Focus();
        Activated += (_, _) => tookFocus = true;
        UpdateControls();
    }

    internal void PreferencesChanged()
    {
        if (!loadingInput) CancelWork();
        ClearResult();
        StopSpeech();
        UpdateControls();
    }

    internal void PrepareToShow() => presentation++;

    internal void FocusEditor() => Editor.Focus();

    internal void SetScreenHeight(double height)
    {
        if (screenHeight == height) return;
        screenHeight = height;
        UpdateContentHeights();
    }

    internal void Dismiss()
    {
        if (!IsVisible) return;
        if (preferences.LightweightMode) { Destroy(); return; }
        Hide();
        tookFocus = false;
        SetPinned(false);
        CancelWork();
        StopSpeech();
        ClearResult();
        foreach (var card in results.Values) card.RestoreExpansion();
        inputError = null;
        Editor.IsUndoEnabled = false;
        Editor.Clear();
        Editor.IsUndoEnabled = true;
        SourceCopyIcon.Glyph = "copy";
        ClipboardHint.Visibility = Visibility.Collapsed;
        SetNotice(null);
        WindowScroll.ScrollToTop();
        UpdateControls();
    }

    internal void Destroy()
    {
        destroying = true;
        Close();
    }

    internal async Task LoadAsync(string? text, BitmapSource? image, CloudProvider ocrProvider)
    {
        if (image is not null)
        {
            CancelWork();
            var current = work = new CancellationTokenSource();
            loadingInput = true;
            inputError = null;
            UpdateControls();
            try { text = await FrontendOcr.RecognizeAsync(session, ocrProvider, image, current.Token); }
            catch (OperationCanceledException) when (current.IsCancellationRequested) { return; }
            catch (Exception error)
            {
                if (current.IsCancellationRequested) return;
                inputError = CloudServices.DescribeError(ocrProvider, error);
            }
            finally
            {
                if (work == current)
                {
                    work = null;
                    loadingInput = false;
                    UpdateControls();
                }
                current.Dispose();
            }
            if (current.IsCancellationRequested) return;
        }
        if (string.IsNullOrWhiteSpace(text)) return;
        Editor.Text = text;
        Editor.CaretIndex = Editor.Text.Length;
        await TranslateAsync();
    }

    private async Task TranslateAsync()
    {
        var input = Editor.Text.Trim();
        if (input.Length == 0 || loadingInput || work is not null) return;
        var providers = CloudServices.Providers.Where(preferences.UsesTranslation).ToArray();
        if (providers.Length == 0) return;

        ClearResult();
        StopSpeech();
        SetNotice(null);
        var current = work = new CancellationTokenSource();
        var source = TranslationLanguage.Find(preferences.Source);
        var target = TranslationLanguage.Find(preferences.Target) ?? TranslationLanguage.TargetFor(input, source);
        resultLanguage = target;
        foreach (var provider in providers) GetResultCard(provider).BeginTranslation();
        UpdateControls();
        try
        {
            await Task.WhenAll(providers.Select(TranslateProviderAsync));
        }
        finally
        {
            if (work == current)
            {
                work = null;
                UpdateControls();
            }
            current.Dispose();
        }

        async Task TranslateProviderAsync(CloudProvider provider)
        {
            var card = results[provider];
            try
            {
                var result = await session.RequestAsync(new(WindowAction.Translate)
                {
                    Provider = provider, Text = input, Source = source?.Code, Target = target.Code
                }, current.Token);
                if (!current.IsCancellationRequested) card.FinishTranslation(result.Text);
            }
            catch (OperationCanceledException) when (current.IsCancellationRequested) { }
            catch (Exception error)
            {
                if (!current.IsCancellationRequested) card.FinishTranslation(null, CloudServices.DescribeError(provider, error));
            }
            if (!current.IsCancellationRequested) card.UpdateLayoutState(hasText: true);
        }
    }

    private void CancelWork()
    {
        var pending = work;
        work = null;
        loadingInput = false;
        pending?.Cancel();
    }

    private void ClearResult()
    {
        resultLanguage = null;
        foreach (var card in results.Values) card.Reset();
    }

    private void OnEdited(object sender, System.Windows.Controls.TextChangedEventArgs e)
    {
        if (!initialized) return;
        var text = Editor.Text;
        var newHasText = !string.IsNullOrWhiteSpace(text);
        var newHasCharacters = text.Length != 0;
        var refresh = newHasText != hasText || newHasCharacters != hasCharacters ||
            work is not null || inputError is not null || resultLanguage is not null;
        hasText = newHasText;
        hasCharacters = newHasCharacters;
        CancelWork();
        inputError = null;
        StopSpeech();
        if (resultLanguage is not null) ClearResult();
        SourceCopyIcon.Glyph = "copy";
        SetNotice(null);
        if (refresh) UpdateControls();
    }

    private void UpdateControls()
    {
        Editor.IsReadOnly = loadingInput;
        Placeholder.Visibility = hasCharacters ? Visibility.Collapsed : Visibility.Visible;
        Placeholder.Text = loadingInput ? "正在识别文字" : inputError ?? "输入或粘贴文字";
        Placeholder.IsSweeping = loadingInput;
        SourceSpeak.IsEnabled = SourceCopy.IsEnabled = hasText;
        PasteButton.IsEnabled = !loadingInput;
        var hasProvider = false;
        foreach (var provider in CloudServices.Providers)
        {
            if (preferences.UsesTranslation(provider))
            {
                hasProvider = true;
                var card = GetResultCard(provider);
                card.Visibility = Visibility.Visible;
                card.UpdateLayoutState(hasText);
            }
            else if (results.TryGetValue(provider, out var card)) card.Visibility = Visibility.Collapsed;
        }
        TranslateButton.IsEnabled = !loadingInput && work is null && hasProvider;
        DisabledCard.Visibility = hasProvider ? Visibility.Collapsed : Visibility.Visible;
        if (hasText) ClipboardHint.Visibility = Visibility.Collapsed;
        UpdateContentHeights();
    }

    private void UpdateContentHeights()
    {
        var providers = 0;
        var expanded = 0;
        foreach (var card in results.Values)
        {
            if (card.Visibility != Visibility.Visible) continue;
            providers++;
            if (hasText && card.IsExpanded) expanded++;
        }

        var visibleResults = Math.Max(1, expanded);
        // Reserve the shadow gutter, card controls and scrollable output on short displays.
        var contentHeight = screenHeight - 48 - 110 - 42 * providers - 50 * visibleResults;
        if (Notice.Visibility == Visibility.Visible) contentHeight -= 32;
        var editorLimit = contentHeight - 48 * visibleResults;
        Editor.MaxHeight = Math.Max(Editor.MinHeight, Math.Min(176, Math.Min((screenHeight - 48) * 0.3, editorLimit)));
        var editorHeight = Math.Clamp(Editor.ActualHeight, Editor.MinHeight, Editor.MaxHeight);
        var resultHeight = Math.Clamp((contentHeight - editorHeight) / visibleResults, 24, expanded > 1 ? 160 : 220);
        foreach (var card in results.Values) card.Result.MaxHeight = resultHeight;
    }

    private TranslationResultCard GetResultCard(CloudProvider provider)
    {
        if (results.TryGetValue(provider, out var existing)) return existing;
        var card = new TranslationResultCard(provider);
        card.ExpansionChanged += result =>
        {
            if (!result.IsExpanded && speakingResult == result) StopSpeech();
            UpdateContentHeights();
        };
        card.CopyRequested += result => Copy(result.Result.Text, result.ResultCopyIcon);
        card.SpeakRequested += result => Speak(result.Result.Text, resultLanguage, result);
        results.Add(provider, card);
        var index = provider == CloudProvider.Volcengine ? 0 : ServiceCards.Children.Count;
        ServiceCards.Children.Insert(index, card);
        return card;
    }

    private void OnKeyDown(object sender, KeyEventArgs e)
    {
        var modifiers = Keyboard.Modifiers;
        if (e.Key == Key.Escape || (modifiers == ModifierKeys.Control && e.Key == Key.W))
        {
            e.Handled = true;
            Dismiss();
        }
        else if ((modifiers == ModifierKeys.Control && e.Key == Key.OemComma))
        {
            e.Handled = true;
            ShowSettings();
        }
        else if (modifiers == ModifierKeys.Control && e.Key == Key.H)
        {
            e.Handled = true;
            ((App)Application.Current).HideWindows();
        }
        else if (modifiers == ModifierKeys.Control && e.Key == Key.Q)
        {
            e.Handled = true;
            ((App)Application.Current).Quit();
        }
        else if (e.Key == Key.Enter && (modifiers == ModifierKeys.Control ||
            (modifiers == ModifierKeys.None && Editor.IsKeyboardFocused && !string.IsNullOrWhiteSpace(Editor.Text))))
        {
            e.Handled = true;
            _ = TranslateAsync();
        }
    }

    private void OnPreviewScroll(object sender, MouseWheelEventArgs e)
    {
        if (WindowScroll.ScrollableHeight <= 0 || e.OriginalSource is not Visual source) return;
        for (DependencyObject? view = source; view is Visual && view != WindowScroll; view = VisualTreeHelper.GetParent(view))
        {
            if (view is not ScrollViewer inner) continue;
            var canScroll = e.Delta > 0 ? inner.VerticalOffset > 0 : inner.VerticalOffset < inner.ScrollableHeight;
            if (canScroll) return;
            WindowScroll.ScrollToVerticalOffset(WindowScroll.VerticalOffset - e.Delta * 0.4);
            e.Handled = true;
            return;
        }
    }

    private void TogglePin(object sender, RoutedEventArgs e)
        => SetPinned(PinButton.IsChecked == true);

    private void SetPinned(bool enabled)
    {
        PinButton.IsChecked = enabled;
        Topmost = enabled;
        var label = enabled ? "取消置顶" : "置顶浮窗";
        PinButton.ToolTip = label;
        System.Windows.Automation.AutomationProperties.SetName(PinButton, label);
    }

    private void OnDeactivated(object? sender, EventArgs e)
    {
        if (PinButton.IsChecked == true || !tookFocus) return;
        var current = presentation;
        Dispatcher.BeginInvoke(DispatcherPriority.Normal, () =>
        {
            if (current == presentation && IsVisible && !IsActive && PinButton.IsChecked != true) Dismiss();
        });
    }

    private void OnClosing(object? sender, CancelEventArgs e)
    {
        if (destroying || preferences.LightweightMode) return;
        e.Cancel = true;
        var current = presentation;
        Dispatcher.BeginInvoke(() => { if (current == presentation) Dismiss(); });
    }

    private void OnClosed(object? sender, EventArgs e)
    {
        CancelWork();
        StopSpeech();
    }

    private void DragHeader(object sender, MouseButtonEventArgs e)
    {
        if (e.LeftButton == MouseButtonState.Pressed) DragMove();
    }

    private void ShowSettings()
    {
        openSettings();
        Dismiss();
    }

    private void OpenSettings(object sender, RoutedEventArgs e) => ShowSettings();
    private void CloseWindow(object sender, RoutedEventArgs e) => Dismiss();
    private async void OnTranslate(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(Editor.Text)) await TranslateClipboardAsync();
        else await TranslateAsync();
    }

    private async void PasteAndTranslate(object sender, RoutedEventArgs e) => await TranslateClipboardAsync();

    private async Task TranslateClipboardAsync()
    {
        try
        {
            var text = Clipboard.GetText();
            if (string.IsNullOrWhiteSpace(text))
            {
                if (string.IsNullOrWhiteSpace(Editor.Text)) ClipboardHint.Visibility = Visibility.Visible;
                Editor.Focus();
                return;
            }
            CancelWork();
            Editor.Text = text;
            Editor.CaretIndex = Editor.Text.Length;
            await TranslateAsync();
        }
        catch (ExternalException) { SetNotice("无法读取剪贴板，请重试。"); }
    }

    private void CopySource(object sender, RoutedEventArgs e) => Copy(Editor.Text, SourceCopyIcon);

    private void Copy(string text, Icon icon)
    {
        try
        {
            Clipboard.SetText(text);
            icon.Glyph = "check";
            SetNotice(null);
        }
        catch (ExternalException) { SetNotice("无法写入剪贴板，请重试。"); }
    }

    private void SpeakSource(object sender, RoutedEventArgs e) => Speak(Editor.Text, TranslationLanguage.Find(preferences.Source), null);

    private void Speak(string text, TranslationLanguage? language, TranslationResultCard? result)
    {
        var toggleOff = speech is not null && speakingResult == result;
        StopSpeech();
        SetNotice(null);
        if (toggleOff) return;

        language ??= TranslationLanguage.Detect(text);
        if (language is null || (!language.IsChinese && language.Code != "en"))
        {
            SetNotice("离线朗读支持中文和英语。");
            return;
        }
        try
        {
            var engine = speech = new SpeechSynthesizer();
            var voices = engine.GetInstalledVoices().Where(item => item.Enabled)
                .Select(item => item.VoiceInfo)
                .Where(voice => voice.Culture.TwoLetterISOLanguageName == (language.IsChinese ? "zh" : "en")).ToArray();
            var voice = voices.FirstOrDefault(voice => voice.Culture.Name == language.VoiceLocale) ?? voices.FirstOrDefault();
            if (voice is null) throw new InvalidOperationException();
            engine.SelectVoice(voice.Name);
            engine.SpeakCompleted += (_, _) => Dispatcher.BeginInvoke(DispatcherPriority.Normal, () =>
            {
                if (speech == engine) StopSpeech();
            });
            speakingResult = result;
            (result?.ResultSpeaker ?? SourceSpeaker).Glyph = "square";
            engine.SpeakAsync(text);
        }
        catch (Exception error) when (error is InvalidOperationException or ArgumentException or COMException or NotSupportedException)
        {
            StopSpeech();
            SetNotice($"未找到可用的本机{language.Title}语音，请在 Windows 语音设置中检查。");
        }
    }

    private void StopSpeech()
    {
        var engine = speech;
        speech = null;
        if (engine is null) return;
        engine.Dispose();
        (speakingResult?.ResultSpeaker ?? SourceSpeaker).Glyph = "volume-2";
        speakingResult = null;
    }

    private void SetNotice(string? text)
    {
        var visibility = text is null ? Visibility.Collapsed : Visibility.Visible;
        Notice.Text = text ?? "";
        if (Notice.Visibility == visibility) return;
        Notice.Visibility = visibility;
        UpdateContentHeights();
    }
}
