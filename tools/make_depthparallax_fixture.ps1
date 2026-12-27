# Generates the synthetic M3.31 fixture (loose project files): stock depthparallax effect.
#   depth: 16x16 depth map r=24+13x+2y (gradient 24..249), g=b=0, a=255
#   mask:  16x16 opacity mask r=255-8y (255..135), g=b=0, a=255
#   layer: 16x16 smooth non-linear RGB pattern (cosine bumps, bilinear-smooth), a=255, size 24x24
#          at world (32,18): r=round(127.5*(1-cos(2pi x/15))), g=round(127.5*(1-cos(2pi y/15))),
#          b=round(63.75*(2-cos(2pi x/15)-cos(2pi y/15)))
#   effect: scale "2 2", sens 3, center 0.8, zoom 1,
#           combos QUALITY=1 MASK=1,
#           textures [null, "materials/depth.tex", "materials/mask.tex"]
# Output: tests/fixtures/we-depthparallax/
# Usage:  pwsh -File tools/make_depthparallax_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-depthparallax"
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
    $cx = [Math]::Cos(2.0 * [Math]::PI * $x / 15.0)
    $cy = [Math]::Cos(2.0 * [Math]::PI * $y / 15.0)
    if ($c -eq 0) { [int][Math]::Floor(127.5 * (1.0 - $cx) + 0.5) }
    elseif ($c -eq 1) { [int][Math]::Floor(127.5 * (1.0 - $cy) + 0.5) }
    else { [int][Math]::Floor(63.75 * (2.0 - $cx - $cy) + 0.5) } }
$depth = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { 24 + 13 * $x + 2 * $y } else { 0 } }
$mask = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { 255 - 8 * $y } else { 0 } }
$layerTex = New-EmbeddedTex $layer 13 16 16
$depthTex = New-EmbeddedTex $depth 13 16 16
$maskTex = New-EmbeddedTex $mask 13 16 16
$layerMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/ramp.tex"] } ] }'
$layerModel = '{ "autosize": true, "material": "materials/ramp.json" }'
$fxDef = '{ "name": "depthparallax", "passes": [ { "material": "materials/effects/depthparallax.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "plate", "image": "models/ramp.json", "origin": "32 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/depthparallax/effect.json", "passes": [ {
        "combos": { "QUALITY": 1, "MASK": 1 },
        "constantshadervalues": {
          "scale": "2 2",
          "sens": 3,
          "center": 0.8,
          "zoom": 1
        }, "textures": [null, "materials/depth.tex", "materials/mask.tex"] } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock depthparallax effect fixture" }'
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
Write-Bin "materials/depth.tex" $depthTex
Write-Bin "materials/mask.tex" $maskTex
Write-Text "effects/depthparallax/effect.json" $fxDef
Write-Output ("wrote depthparallax fixture in " + $OutDir)
