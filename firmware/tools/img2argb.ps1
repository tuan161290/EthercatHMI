# Picture for the HMI: PNG -> raw ARGB8888 (B, G, R, A per pixel, LVGL's LV_COLOR_FORMAT_ARGB8888),
# white margins cropped, scaled to -Width (height keeps the aspect, or -Height), and white made
# transparent ("colour to alpha", as GIMP's): a pixel of colour c becomes the colour that, drawn with
# alpha a over white, gives c again; pure white becomes fully transparent. So a line drawing on white
# keeps its anti-aliased edges on any background.
#   powershell -ExecutionPolicy Bypass -File tools\img2argb.ps1 -Src apps\rotary\main\images\jig.png -Width 220
# Writes <Src without .png>.bin next to the PNG and prints its size; put that size in the C code.
param(
    [Parameter(Mandatory = $true)][string]$Src,
    [Parameter(Mandatory = $true)][int]$Width,
    [int]$Height = 0,
    [int]$WhiteBelow = 250 # a pixel with all channels at or above this is margin when cropping
)
Add-Type -AssemblyName System.Drawing
$path = (Resolve-Path $Src).Path
$img = [System.Drawing.Bitmap]::FromFile($path)

# Crop to the pixels that are not white.
$x1 = $img.Width; $y1 = $img.Height; $x2 = -1; $y2 = -1
for ($y = 0; $y -lt $img.Height; $y++) {
    for ($x = 0; $x -lt $img.Width; $x++) {
        $p = $img.GetPixel($x, $y)
        if ($p.R -lt $WhiteBelow -or $p.G -lt $WhiteBelow -or $p.B -lt $WhiteBelow) {
            if ($x -lt $x1) { $x1 = $x }; if ($x -gt $x2) { $x2 = $x }
            if ($y -lt $y1) { $y1 = $y }; if ($y -gt $y2) { $y2 = $y }
        }
    }
}
if ($x2 -lt 0) { throw "$Src is all white" }
$cw = $x2 - $x1 + 1; $ch = $y2 - $y1 + 1
if ($Height -le 0) { $Height = [int][math]::Round($Width * $ch / $cw) }

$bmp = New-Object System.Drawing.Bitmap $Width, $Height, ([System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.Clear([System.Drawing.Color]::White)
$g.InterpolationMode = 'HighQualityBicubic'
$g.PixelOffsetMode = 'HighQuality'
$dst = New-Object System.Drawing.Rectangle 0, 0, $Width, $Height
$g.DrawImage($img, $dst, $x1, $y1, $cw, $ch, [System.Drawing.GraphicsUnit]::Pixel)

$out = New-Object byte[] ($Width * $Height * 4)
$i = 0
for ($y = 0; $y -lt $Height; $y++) {
    for ($x = 0; $x -lt $Width; $x++) {
        $p = $bmp.GetPixel($x, $y)
        $a = [math]::Max(255 - $p.R, [math]::Max(255 - $p.G, 255 - $p.B))
        if ($a -eq 0) {
            $out[$i++] = 0; $out[$i++] = 0; $out[$i++] = 0; $out[$i++] = 0
            continue
        }
        foreach ($c in @($p.B, $p.G, $p.R)) {
            $out[$i++] = [byte][math]::Max(0, [math]::Min(255, [math]::Round(255 - (255 - $c) * 255.0 / $a)))
        }
        $out[$i++] = [byte]$a
    }
}
$bin = [System.IO.Path]::ChangeExtension($path, '.bin')
[System.IO.File]::WriteAllBytes($bin, $out)
$g.Dispose(); $bmp.Dispose(); $img.Dispose()
"$([System.IO.Path]::GetFileName($bin)): $Width x $Height ARGB8888, $($out.Length) bytes (crop $cw x $ch at $x1,$y1)"
