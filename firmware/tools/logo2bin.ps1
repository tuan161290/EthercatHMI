# Start-up logo: PNG -> raw RGB565 (little endian) on white, for components/hmi/hmi_splash.c.
#   powershell -ExecutionPolicy Bypass -File tools\logo2bin.ps1
# Width and height must match LOGO_W and LOGO_H in hmi_splash.c.
param([int]$Width = 320, [int]$Height = 284)
Add-Type -AssemblyName System.Drawing
$dir = Join-Path $PSScriptRoot '..\components\hmi\images' | Resolve-Path
$src = [System.Drawing.Image]::FromFile((Join-Path $dir 'hoyeon_logo.png'))
$bmp = New-Object System.Drawing.Bitmap $Width, $Height, ([System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.Clear([System.Drawing.Color]::White)
$g.InterpolationMode = 'HighQualityBicubic'
$g.PixelOffsetMode = 'HighQuality'
$g.DrawImage($src, 0, 0, $Width, $Height)
$out = New-Object byte[] ($Width * $Height * 2)
$i = 0
for ($y = 0; $y -lt $Height; $y++) {
    for ($x = 0; $x -lt $Width; $x++) {
        $p = $bmp.GetPixel($x, $y)
        $v = (([int]$p.R -shr 3) -shl 11) -bor (([int]$p.G -shr 2) -shl 5) -bor ([int]$p.B -shr 3)
        $out[$i++] = $v -band 0xFF
        $out[$i++] = $v -shr 8
    }
}
[System.IO.File]::WriteAllBytes((Join-Path $dir 'hoyeon_logo.bin'), $out)
$g.Dispose(); $bmp.Dispose(); $src.Dispose()
"hoyeon_logo.bin: $Width x $Height, $($out.Length) bytes"
