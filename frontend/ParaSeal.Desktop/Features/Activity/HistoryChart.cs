using Avalonia;
using Avalonia.Controls;
using Avalonia.Media;

namespace ParaSeal.Desktop.Features.Activity;

internal readonly record struct HistoryPoint(long Time, double Value);

public sealed class HistoryChart : Control
{
    private static readonly IBrush Shade = new SolidColorBrush(Color.Parse("#9AD8C4"));
    private static readonly IPen Line = new Pen(new SolidColorBrush(Color.Parse("#16866C")), 2);
    private static readonly IPen GridLine = new Pen(new SolidColorBrush(Color.Parse("#C8E1D8")));
    private IReadOnlyList<HistoryPoint> _samples = [];
    private long _now;
    private double _ceiling = 100;

    internal void Update(IReadOnlyList<HistoryPoint> samples, double ceiling, long now)
    {
        _samples = samples;
        _now = now;
        _ceiling = Math.Max(1, ceiling);
        InvalidateVisual();
    }

    public override void Render(DrawingContext context)
    {
        base.Render(context);
        double width = Bounds.Width, height = Bounds.Height;
        if (width <= 0 || height <= 0) return;
        for (int i = 0; i <= 12; i++)
            context.DrawLine(GridLine, new Point(width * i / 12, 0), new Point(width * i / 12, height));
        for (int i = 0; i <= 5; i++)
            context.DrawLine(GridLine, new Point(0, height * i / 5), new Point(width, height * i / 5));
        if (_samples.Count < 2) return;

        Point SamplePoint(int index) => new(width * Math.Clamp(1 - (_now - _samples[index].Time) / 60000d, 0, 1),
            height * (1 - Math.Clamp(_samples[index].Value / _ceiling, 0, 1)));

        var area = new StreamGeometry();
        using (var writer = area.Open())
        {
            writer.BeginFigure(new Point(SamplePoint(0).X, height), true);
            for (int i = 0; i < _samples.Count; i++) writer.LineTo(SamplePoint(i));
            writer.LineTo(new Point(width, height));
            writer.EndFigure(true);
        }
        context.DrawGeometry(Shade, null, area);
        for (int i = 1; i < _samples.Count; i++)
            context.DrawLine(Line, SamplePoint(i - 1), SamplePoint(i));
    }
}

