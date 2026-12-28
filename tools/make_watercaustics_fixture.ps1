# Generates the synthetic M3.34 fixture (loose project files): stock watercaustics effect.
#   layer:   16x16 smooth non-linear pattern, a=255, size 24x24 at world (32,18)
#            r = 60+(9x+5y)%70, g = 70+(3x+11y)%60, b = 80+(7x+13y)%60
#   mask:    16x16 r=x*17 gradient, g=y*17, b=128, a=255
#   pattern: 16x16 caustic pattern .r = ((5x+3y+2xy)%16)*17, g=((13x+7y)%16)*17, b=((3x+11y)%16)*17
#   noise:   16x16 perlin noise .r=((3x+5y+1)%16)*17, g=((7x+2y+4)%16)*17, b=((x+3y+9)%16)*17
#   offset:  16x16 offset noise .r=((x+4y+2)%16)*17, g=((3x+y+7)%16)*17, b=((5x+6y)%16)*17
#   glow:    16x16 glow pattern .r=((7x+11y+5)%16)*17, g=((11x+3y+2)%16)*17, b=((5x+9y+8)%16)*17
#   watercaustics constants: brightness 1.5, glow 0.5, granularity 1.0, speed 2.0, time_offset 0.0,
#            distortion 0.5, chromatic_aberration 0.5, blur 0.0, color_start "0.7 0.9 1",
#            color_end "0.4 0.6 1"; combos BLENDMODE=32 MODE=0 MASK=1 PERSPECTIVE=0,
#            textures [null, mask, pattern, noise, offset, glow]
# Output: tests/fixtures/we-watercaustics/
# Usage:  pwsh -File tools/make_watercaustics_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-watercaustics"
}
function New-PngBytes([int]$w, [int]$h, [scriptblock]$pix) {
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    for ($y = 0; $y -lt $h; $y++) {
        for ($x = 0; $x -lt $w; $x++) {
            $bmp.SetPixel($x, $y, [System.Drawing.Color]::FromArgb(255, (& $pix $x $y 0), (& $pix $x $y 1), (& $pix $x $y 2)))
        }
    }
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    $bytes = $ms.ToArray()
    $ms.Dispose()
    return $bytes
}
function New-EmbeddedTex([byte[]]$payload, [uint32]$freeFmt, [int]$w, [int]$h) {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXV0005")); $bw.Write([byte]0)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXI0001")); $bw.Write([byte]0)
    $bw.Write([uint32]0) # format RGBA8888
    $bw.Write([uint32]0) # flags: linear filtering
    $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]0)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXB0003")); $bw.Write([byte]0)
    $bw.Write([uint32]1) # image count
    $bw.Write([uint32]$freeFmt) # 13 = PNG (FreeImage id)
    $bw.Write([uint32]1) # mip count
    $bw.Write([uint32]$w); $bw.Write([uint32]$h)
    $bw.Write([uint32]0); $bw.Write([uint32]0) # is_lz4, decompressed size
    $bw.Write([uint32]$payload.Length)
    $bw.Write($payload)
    $bw.Flush()
    $bytes = $ms.ToArray()
    $ms.Dispose()
    return $bytes
}
$layer = New-PngBytes 16 16 { param($x,$y,$c)
    if ($c -eq 0) { 60 + ((9 * $x + 5 * $y) % 70) }
    elseif ($c -eq 1) { 70 + ((3 * $x + 11 * $y) % 60) }
    else { 80 + ((7 * $x + 13 * $y) % 60) } }
$mask = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { $x * 17 } elseif ($c -eq 1) { $y * 17 } else { 128 } }
$pattern = New-PngBytes 16 16 { param($x,$y,$c)
    if ($c -eq 0) { ((5 * $x + 3 * $y + 2 * $x * $y) % 16) * 17 }
    elseif ($c -eq 1) { ((13 * $x + 7 * $y) % 16) * 17 }
    else { ((3 * $x + 11 * $y) % 16) * 17 } }
$noise = New-PngBytes 16 16 { param($x,$y,$c)
    if ($c -eq 0) { ((3 * $x + 5 * $y + 1) % 16) * 17 }
    elseif ($c -eq 1) { ((7 * $x + 2 * $y + 4) % 16) * 17 }
    else { (($x + 3 * $y + 9) % 16) * 17 } }
$offset = New-PngBytes 16 16 { param($x,$y,$c)
    if ($c -eq 0) { (($x + 4 * $y + 2) % 16) * 17 }
    elseif ($c -eq 1) { ((3 * $x + $y + 7) % 16) * 17 }
    else { ((5 * $x + 6 * $y) % 16) * 17 } }
$glow = New-PngBytes 16 16 { param($x,$y,$c)
    if ($c -eq 0) { ((7 * $x + 11 * $y + 5) % 16) * 17 }
    elseif ($c -eq 1) { ((11 * $x + 3 * $y + 2) % 16) * 17 }
    else { ((5 * $x + 9 * $y + 8) % 16) * 17 } }
$layerTex = New-EmbeddedTex $layer 13 16 16
$maskTex = New-EmbeddedTex $mask 13 16 16
$patternTex = New-EmbeddedTex $pattern 13 16 16
$noiseTex = New-EmbeddedTex $noise 13 16 16
$offsetTex = New-EmbeddedTex $offset 13 16 16
$glowTex = New-EmbeddedTex $glow 13 16 16
$layerMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/ramp.tex"] } ] }'
$layerModel = '{ "autosize": true, "material": "materials/ramp.json" }'
$fxDef = '{ "name": "watercaustics", "passes": [ { "material": "materials/effects/watercaustics.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "water", "image": "models/ramp.json", "origin": "32 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/watercaustics/effect.json", "passes": [ {
        "combos": { "BLENDMODE": 32, "MODE": 0, "MASK": 1, "PERSPECTIVE": 0 },
        "constantshadervalues": {
          "brightness": 1.5,
          "glow": 0.5,
          "granularity": 1.0,
          "speed": 2.0,
          "time_offset": 0.0,
          "distortion": 0.5,
          "chromatic_aberration": 0.5,
          "blur": 0.0,
          "color_start": "0.7 0.9 1",
          "color_end": "0.4 0.6 1"
        }, "textures": [null, "materials/mask.tex", "materials/pattern.tex", "materials/noise.tex", "materials/offset.tex", "materials/glow.tex"] } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock watercaustics effect fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
function Write-Bin([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "models/ramp.json" $layerModel
Write-Text "materials/ramp.json" $layerMat
Write-Bin "materials/ramp.tex" $layerTex
Write-Bin "materials/mask.tex" $maskTex
Write-Bin "materials/pattern.tex" $patternTex
Write-Bin "materials/noise.tex" $noiseTex
Write-Bin "materials/offset.tex" $offsetTex
Write-Bin "materials/glow.tex" $glowTex
Write-Text "effects/watercaustics/effect.json" $fxDef
Write-Output ("wrote watercaustics fixture in " + $OutDir)
