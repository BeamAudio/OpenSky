param(
    [string]$FontPath = (Join-Path $PSScriptRoot "../game/assets/ui/LeagueSpartan[wght].ttf"),
    [string]$UiAtlasPath = (Join-Path $PSScriptRoot "../game/assets/ui/frontend_font.png"),
    [string]$HudAtlasPath = (Join-Path $PSScriptRoot "../game/assets/pbr/hud_font.png"),
    [string]$MetricsPath = (Join-Path $PSScriptRoot "../sim_engine/src/frontend_font_metrics.hpp")
)

$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
$fontCollection = [System.Drawing.Text.PrivateFontCollection]::new()
$fontCollection.AddFontFile((Resolve-Path -LiteralPath $FontPath).Path)
$fontFamily = $fontCollection.Families | Where-Object Name -Match "SemiBold" | Select-Object -First 1
if (-not $fontFamily) { throw "League Spartan SemiBold face was not found in the font file." }
$textFormat = [System.Drawing.StringFormat]::GenericTypographic
$textFormat.FormatFlags = $textFormat.FormatFlags -bor [System.Drawing.StringFormatFlags]::MeasureTrailingSpaces

function Get-GlyphSize([System.Drawing.Graphics]$graphics, [string]$glyph, [System.Drawing.Font]$font) {
    return $graphics.MeasureString($glyph, $font, [System.Drawing.PointF]::new(0, 0), $textFormat)
}

function Draw-GlyphCell(
    [System.Drawing.Graphics]$graphics,
    [string]$glyph,
    [System.Drawing.Font]$font,
    [int]$x,
    [int]$y,
    [int]$w,
    [int]$h,
    [System.Drawing.Brush]$brush,
    [float]$xScale = 1.0,
    [float]$yOffset = 0.0
) {
    $size = Get-GlyphSize $graphics $glyph $font
    $state = $graphics.Save()
    $graphics.SetClip([System.Drawing.Rectangle]::new($x, $y, $w, $h))
    $graphics.TranslateTransform($x + ($w - $size.Width * $xScale) * 0.5, $y + ($h - $size.Height) * 0.5 + $yOffset)
    $graphics.ScaleTransform($xScale, 1.0)
    $graphics.DrawString($glyph, $font, $brush, [System.Drawing.PointF]::new(0, 0), $textFormat)
    $graphics.Restore($state)
}

$uiFont = [System.Drawing.Font]::new($fontFamily, 52.0, [System.Drawing.FontStyle]::Regular, [System.Drawing.GraphicsUnit]::Pixel)
$uiBitmap = [System.Drawing.Bitmap]::new(1024, 720, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$uiGraphics = [System.Drawing.Graphics]::FromImage($uiBitmap)
$uiBrush = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::White)
$uiGraphics.Clear([System.Drawing.Color]::Transparent)
$uiGraphics.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
$uiGraphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
$advances = [System.Collections.Generic.List[int]]::new()

for ($i = 0; $i -lt 159; $i++) {
    $codepoint = if ($i -lt 95) { $i + 32 } else { $i - 95 + 192 }
    $glyph = [char]$codepoint
    $size = Get-GlyphSize $uiGraphics ([string]$glyph) $uiFont
    $advances.Add([int][Math]::Max(1, [Math]::Min(255, [Math]::Round($size.Width, [MidpointRounding]::AwayFromZero))))
    if ($codepoint -ne 32) {
        Draw-GlyphCell $uiGraphics ([string]$glyph) $uiFont (($i % 16) * 64) ([Math]::Floor($i / 16) * 72) 64 72 $uiBrush 1.0 -1.0
    }
}
$uiBitmap.Save([IO.Path]::GetFullPath($UiAtlasPath), [System.Drawing.Imaging.ImageFormat]::Png)
$rows = for ($i = 0; $i -lt $advances.Count; $i += 16) {
    $end = [Math]::Min($i + 15, $advances.Count - 1)
    "    " + (($i..$end | ForEach-Object { $advances[$_] }) -join ", ") + ","
}
$rows[-1] = $rows[-1].TrimEnd(',')
$header = "#pragma once`n`n// League Spartan SemiBold advances at 52 px, matching the bundled frontend atlas.`nnamespace nsim {`ninline constexpr unsigned char frontend_glyph_advance[] = {`n" + ($rows -join "`n") + "`n};`n}`n"
[IO.File]::WriteAllText([IO.Path]::GetFullPath($MetricsPath), $header, [Text.UTF8Encoding]::new($false))

$hudFont = [System.Drawing.Font]::new($fontFamily, 68.0, [System.Drawing.FontStyle]::Regular, [System.Drawing.GraphicsUnit]::Pixel)
$hudBitmap = [System.Drawing.Bitmap]::new(1024, 576, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$hudGraphics = [System.Drawing.Graphics]::FromImage($hudBitmap)
$shadowBrush = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(190, 0, 0, 0))
$hudBrush = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::White)
$hudGraphics.Clear([System.Drawing.Color]::Transparent)
$hudGraphics.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
$hudGraphics.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias

for ($i = 1; $i -lt 95; $i++) {
    $glyph = [string][char]($i + 32)
    $size = Get-GlyphSize $hudGraphics $glyph $hudFont
    $xScale = [Math]::Min(1.0, 60.0 / [Math]::Max(1.0, $size.Width))
    $x = ($i % 16) * 64
    $y = [Math]::Floor($i / 16) * 96
    Draw-GlyphCell $hudGraphics $glyph $hudFont $x $y 64 96 $shadowBrush $xScale 1.5
    Draw-GlyphCell $hudGraphics $glyph $hudFont $x $y 64 96 $hudBrush $xScale 0.0
}
$hudBitmap.Save([IO.Path]::GetFullPath($HudAtlasPath), [System.Drawing.Imaging.ImageFormat]::Png)

$uiBrush.Dispose(); $shadowBrush.Dispose(); $hudBrush.Dispose()
$uiGraphics.Dispose(); $hudGraphics.Dispose(); $uiBitmap.Dispose(); $hudBitmap.Dispose()
$uiFont.Dispose(); $hudFont.Dispose(); $fontCollection.Dispose()
Write-Output "Generated League Spartan SemiBold UI/HUD atlases and frontend advances."
