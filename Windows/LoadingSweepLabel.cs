using System.ComponentModel;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Animation;

namespace Luqri;

public sealed class LoadingSweepLabel : TextBlock
{
    public static readonly DependencyProperty IsSweepingProperty = DependencyProperty.Register(
        nameof(IsSweeping), typeof(bool), typeof(LoadingSweepLabel),
        new PropertyMetadata(false, (owner, _) => ((LoadingSweepLabel)owner).UpdateSweep()));

    private TranslateTransform? motion;
    private Brush? restingBrush;

    public bool IsSweeping
    {
        get => (bool)GetValue(IsSweepingProperty);
        set => SetValue(IsSweepingProperty, value);
    }

    public LoadingSweepLabel()
    {
        Loaded += (_, _) =>
        {
            SystemParameters.StaticPropertyChanged += SystemMotionChanged;
            UpdateSweep();
        };
        Unloaded += (_, _) =>
        {
            SystemParameters.StaticPropertyChanged -= SystemMotionChanged;
            StopSweep();
        };
        IsVisibleChanged += (_, _) => UpdateSweep();
    }

    private void SystemMotionChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName is not (nameof(SystemParameters.ClientAreaAnimation) or nameof(SystemParameters.HighContrast))) return;
        if (Dispatcher.CheckAccess()) UpdateSweep();
        else Dispatcher.InvokeAsync(UpdateSweep);
    }

    private void UpdateSweep()
    {
        if (!IsLoaded || !IsVisible || !IsSweeping || !SystemParameters.ClientAreaAnimation || SystemParameters.HighContrast)
        {
            StopSweep();
            return;
        }
        if (motion is not null) return;

        restingBrush = Foreground;
        var muted = (restingBrush as SolidColorBrush)?.Color ?? Colors.Gray;
        var translate = motion = new TranslateTransform(-0.5, 0);
        var brush = new LinearGradientBrush
        {
            StartPoint = new(0, 0), EndPoint = new(0.5, 0), RelativeTransform = translate,
            GradientStops = new() { new(muted, 0), new(Colors.White, 0.5), new(muted, 1) }
        };
        SetCurrentValue(ForegroundProperty, brush);
        translate.BeginAnimation(TranslateTransform.XProperty, new DoubleAnimation(-0.5, 1, TimeSpan.FromSeconds(1.25))
        {
            RepeatBehavior = RepeatBehavior.Forever
        });
    }

    private void StopSweep()
    {
        if (motion is null) return;
        motion.BeginAnimation(TranslateTransform.XProperty, null);
        motion = null;
        SetCurrentValue(ForegroundProperty, restingBrush);
        restingBrush = null;
    }
}
