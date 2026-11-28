using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace Luqri;

public partial class TranslationResultCard : UserControl
{
    private bool expanded = true;
    private bool sourceHasText;
    private bool hasTranslation;

    internal bool IsExpanded => expanded;
    internal event Action<TranslationResultCard>? ExpansionChanged;
    internal event Action<TranslationResultCard>? CopyRequested;
    internal event Action<TranslationResultCard>? SpeakRequested;

    internal TranslationResultCard(CloudProvider provider)
    {
        InitializeComponent();
        ServiceName.Text = CloudServices.Name(provider);
        ServiceIcon.Glyph = provider == CloudProvider.Aliyun ? "languages" : "flame";
        AutomationProperties.SetName(ServiceHeader, ServiceName.Text);
        Reset();
    }

    internal void Reset()
    {
        hasTranslation = false;
        Result.Text = "";
        ResultCopyIcon.Glyph = "copy";
        ResultStatus.IsSweeping = false;
        ResultStatus.Text = "按 Enter 翻译";
    }

    internal void RestoreExpansion() => expanded = true;

    internal void BeginTranslation()
    {
        expanded = true;
        ResultStatus.Text = "正在翻译";
        ResultStatus.IsSweeping = true;
    }

    internal void FinishTranslation(string? text, string? error = null)
    {
        ResultStatus.IsSweeping = false;
        hasTranslation = !string.IsNullOrEmpty(text);
        Result.Text = hasTranslation ? text! : error ?? "服务未返回译文。";
        AutomationProperties.SetName(Result, hasTranslation ? "译文" : "翻译失败");
    }

    internal void UpdateLayoutState(bool hasText)
    {
        sourceHasText = hasText;
        var showsOutput = expanded && hasText;
        ResultPanel.Visibility = showsOutput ? Visibility.Visible : Visibility.Collapsed;
        Chevron.Glyph = showsOutput ? "chevron-down" : "chevron-right";
        AutomationProperties.SetItemStatus(ServiceHeader, showsOutput ? "已展开" : "已折叠");
        var hasOutput = Result.Text.Length != 0;
        ResultStatus.Visibility = hasOutput ? Visibility.Collapsed : Visibility.Visible;
        Result.Visibility = hasOutput ? Visibility.Visible : Visibility.Collapsed;
        ResultActions.Visibility = hasTranslation ? Visibility.Visible : Visibility.Collapsed;
    }

    private void ToggleResult(object sender, RoutedEventArgs e)
    {
        if (!sourceHasText) return;
        expanded = !expanded;
        UpdateLayoutState(hasText: true);
        ExpansionChanged?.Invoke(this);
    }

    private void CopyResult(object sender, RoutedEventArgs e) => CopyRequested?.Invoke(this);
    private void SpeakResult(object sender, RoutedEventArgs e) => SpeakRequested?.Invoke(this);
}
