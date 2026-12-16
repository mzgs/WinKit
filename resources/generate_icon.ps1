<#
.SYNOPSIS
    Regenerate resources\app.ico from a square PNG (default: resources\app.png).
.EXAMPLE
    .\resources\generate_icon.ps1
    .\resources\generate_icon.ps1 -Source path\to\icon.png
#>
param(
    [string]$Source = (Join-Path $PSScriptRoot "app.png"),
    [string]$Output = (Join-Path $PSScriptRoot "app.ico")
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

if (-not (Test-Path $Source)) {
    throw "Source icon not found: $Source"
}

Add-Type -AssemblyName System.Drawing

function New-ResizedBitmap {
    param(
        [System.Drawing.Image]$Image,
        [int]$Size
    )
    $bmp = New-Object System.Drawing.Bitmap($Size, $Size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    try {
        $g.CompositingMode = [System.Drawing.Drawing2D.CompositingMode]::SourceCopy
        $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
        $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
        $g.Clear([System.Drawing.Color]::Transparent)
        $g.DrawImage($Image, 0, 0, $Size, $Size)
    } finally {
        $g.Dispose()
    }
    return $bmp
}

function ConvertTo-IcoDib {
    param([System.Drawing.Bitmap]$Bitmap)
    $w = $Bitmap.Width
    $h = $Bitmap.Height
    $andRowBytes = [int]([Math]::Floor(($w + 31) / 32) * 4)
    $xorSize = $w * $h * 4
    $andSize = $andRowBytes * $h

    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    try {
        # BITMAPINFOHEADER (40 bytes); height is 2*h for XOR + AND masks
        $bw.Write([UInt32]40)
        $bw.Write([Int32]$w)
        $bw.Write([Int32]($h * 2))
        $bw.Write([UInt16]1)
        $bw.Write([UInt16]32)
        $bw.Write([UInt32]0)
        $bw.Write([UInt32]($xorSize + $andSize))
        $bw.Write([Int32]0)
        $bw.Write([Int32]0)
        $bw.Write([UInt32]0)
        $bw.Write([UInt32]0)

        $andBuf = New-Object byte[] $andSize
        for ($y = $h - 1; $y -ge 0; $y--) {
            $andRowOffset = ($h - 1 - $y) * $andRowBytes
            for ($x = 0; $x -lt $w; $x++) {
                $px = $Bitmap.GetPixel($x, $y)
                $bw.Write([byte]$px.B)
                $bw.Write([byte]$px.G)
                $bw.Write([byte]$px.R)
                $bw.Write([byte]$px.A)
                if ($px.A -eq 0) {
                    $andBuf[$andRowOffset + ($x -shr 3)] = $andBuf[$andRowOffset + ($x -shr 3)] -bor (0x80 -shr ($x -band 7))
                }
            }
        }
        $bw.Write($andBuf)
        $bw.Flush()
        return ,$ms.ToArray()
    } finally {
        $bw.Dispose()
        $ms.Dispose()
    }
}

$sizes = @(16, 32, 48, 64, 128, 256)
$entries = New-Object System.Collections.ArrayList

$srcFull = (Resolve-Path $Source).Path
$srcImg = [System.Drawing.Image]::FromFile($srcFull)
try {
    foreach ($sz in $sizes) {
        $bmp = New-ResizedBitmap -Image $srcImg -Size $sz
        try {
            if ($sz -ge 256) {
                $pngMs = New-Object System.IO.MemoryStream
                try {
                    $bmp.Save($pngMs, [System.Drawing.Imaging.ImageFormat]::Png)
                    $data = $pngMs.ToArray()
                } finally {
                    $pngMs.Dispose()
                }
            } else {
                $data = ConvertTo-IcoDib -Bitmap $bmp
            }
            [void]$entries.Add(@{ Size = $sz; Data = $data })
        } finally {
            $bmp.Dispose()
        }
    }
} finally {
    $srcImg.Dispose()
}

$outStream = [System.IO.File]::Open($Output, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write)
$writer = New-Object System.IO.BinaryWriter($outStream)
try {
    # ICONDIR header
    $writer.Write([UInt16]0)
    $writer.Write([UInt16]1)
    $writer.Write([UInt16]$entries.Count)

    $offset = [UInt32](6 + 16 * $entries.Count)
    foreach ($entry in $entries) {
        $dim = if ($entry.Size -ge 256) { [byte]0 } else { [byte]$entry.Size }
        $writer.Write($dim)
        $writer.Write($dim)
        $writer.Write([byte]0)
        $writer.Write([byte]0)
        $writer.Write([UInt16]1)
        $writer.Write([UInt16]32)
        $writer.Write([UInt32]$entry.Data.Length)
        $writer.Write($offset)
        $offset += [UInt32]$entry.Data.Length
    }

    foreach ($entry in $entries) {
        $writer.Write([byte[]]$entry.Data)
    }
    $writer.Flush()
} finally {
    $writer.Dispose()
    $outStream.Dispose()
}

Write-Host "Generated $Output from $srcFull"
