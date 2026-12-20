# Crops a (likely portrait) cover image to a centered square and scales it to
# the 256x256 JPEG that elf2nro/nx_create_nro wants for the NRO icon, writing
# to assets/fear2-icon.jpg (see platform/switch/switch.cmake's FEAR2_ICON).
# Cropping instead of stretching keeps faces/logos recognizable.
#
#   pwsh tools/scripts/make_switch_icon.ps1 -Source "path\to\cover.jpg"
param(
    [Parameter(Mandatory = $true)][string]$Source,
    [string]$Dest = "$PSScriptRoot/../../assets/fear2-icon.jpg"
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

$Dest = [System.IO.Path]::GetFullPath($Dest)
New-Item -ItemType Directory -Force -Path (Split-Path $Dest) | Out-Null

$img = [System.Drawing.Image]::FromFile((Resolve-Path $Source))
$side = [Math]::Min($img.Width, $img.Height)
$cropX = [Math]::Floor(($img.Width - $side) / 2)
$cropY = [Math]::Floor(($img.Height - $side) / 2)

$square = New-Object System.Drawing.Bitmap $side, $side
$gSquare = [System.Drawing.Graphics]::FromImage($square)
$gSquare.DrawImage($img, (New-Object System.Drawing.Rectangle 0, 0, $side, $side),
    (New-Object System.Drawing.Rectangle $cropX, $cropY, $side, $side), [System.Drawing.GraphicsUnit]::Pixel)

$final = New-Object System.Drawing.Bitmap 256, 256
$gFinal = [System.Drawing.Graphics]::FromImage($final)
$gFinal.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
$gFinal.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
$gFinal.DrawImage($square, 0, 0, 256, 256)

$jpegCodec = [System.Drawing.Imaging.ImageCodecInfo]::GetImageEncoders() | Where-Object { $_.MimeType -eq 'image/jpeg' }
$encParams = New-Object System.Drawing.Imaging.EncoderParameters 1
$encParams.Param[0] = New-Object System.Drawing.Imaging.EncoderParameter ([System.Drawing.Imaging.Encoder]::Quality, [int64]92)
$final.Save($Dest, $jpegCodec, $encParams)

$gFinal.Dispose(); $final.Dispose(); $gSquare.Dispose(); $square.Dispose(); $img.Dispose()
Write-Output "wrote $Dest (256x256)"
