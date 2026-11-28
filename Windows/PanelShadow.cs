using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Effects;
using System.Windows.Media.Imaging;

namespace Luqri;

public sealed class PanelShadow : FrameworkElement
{
    private const int Padding = 16;
    private const int Corner = 48;
    private const int Scale = 2;
    private static readonly Lazy<BitmapSource[]> Tiles = new(CreateTiles);

    protected override void OnRender(DrawingContext drawing)
    {
        var width = RenderSize.Width;
        var height = RenderSize.Height;
        if (width < Corner * 2 || height < Corner * 2) return;

        var middleWidth = width - Corner * 2;
        var middleHeight = height - Corner * 2;
        var tiles = Tiles.Value;
        drawing.DrawImage(tiles[0], new Rect(0, 0, Corner, Corner));
        drawing.DrawImage(tiles[1], new Rect(Corner, 0, middleWidth, Corner));
        drawing.DrawImage(tiles[2], new Rect(width - Corner, 0, Corner, Corner));
        drawing.DrawImage(tiles[3], new Rect(0, Corner, Corner, middleHeight));
        drawing.DrawImage(tiles[4], new Rect(width - Corner, Corner, Corner, middleHeight));
        drawing.DrawImage(tiles[5], new Rect(0, height - Corner, Corner, Corner));
        drawing.DrawImage(tiles[6], new Rect(Corner, height - Corner, middleWidth, Corner));
        drawing.DrawImage(tiles[7], new Rect(width - Corner, height - Corner, Corner, Corner));
    }

    private static BitmapSource[] CreateTiles()
    {
        const int size = Corner * 2 + 1;
        const int plate = size - Padding * 2;
        var visual = new DrawingVisual
        {
            Effect = new DropShadowEffect
            {
                BlurRadius = 18, ShadowDepth = 4, Direction = 270, Opacity = 0.32,
                RenderingBias = RenderingBias.Performance
            }
        };
        using (var drawing = visual.RenderOpen())
            drawing.DrawRoundedRectangle(Brushes.Black, null, new Rect(Padding, Padding, plate, plate), 13, 13);

        // Render the blur once. Only the straight edges stretch as the window changes height.
        var bitmap = new RenderTargetBitmap(size * Scale, size * Scale, 96 * Scale, 96 * Scale, PixelFormats.Pbgra32);
        bitmap.Render(visual);
        bitmap.Freeze();
        return [
            Crop(0, 0, Corner, Corner), Crop(Corner, 0, 1, Corner), Crop(Corner + 1, 0, Corner, Corner),
            Crop(0, Corner, Corner, 1), Crop(Corner + 1, Corner, Corner, 1),
            Crop(0, Corner + 1, Corner, Corner), Crop(Corner, Corner + 1, 1, Corner), Crop(Corner + 1, Corner + 1, Corner, Corner)
        ];

        BitmapSource Crop(int x, int y, int width, int height)
        {
            var tile = new CroppedBitmap(bitmap, new Int32Rect(x * Scale, y * Scale, width * Scale, height * Scale));
            tile.Freeze();
            return tile;
        }
    }
}
