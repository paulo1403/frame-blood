# Generates the synthetic M3.36 fixture (loose project files): stock twirl effect.
#   layer: 16x16 non-linear block/gradient pattern, a=255, size 24x24 at world (32,18)
#          r = 40 or 230 (4x4 checker), g=(37x+89y)%256, b=(53x+19y)%256
#   mask:  16x16 r=x*17 gradient, g=y*17, b=128, a=255
#   noise: 16x16 tiled noise r=((3x+5y)%16)*17 (unused: NOISE 0)
#   twirl: center "0.5 0.5", size 0.5, feather 0.05, ratio 1.0, angle 0.0, amount 1.0,
#          speed 1.0, phase 0.0, combos ELLIPTICAL=1 NOISE=0 REPEAT=0 INNER=0 MASK=1,
#          textures [null, "materials/mask.tex", "materials/noise.tex"]
# Output: tests/fixtures/we-twirl/
# Usage:  pwsh -File tools/make_twirl_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-twirl"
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
    if ($c -eq 0) { if ((([int][Math]::Floor($x / 4) + [int][Math]::Floor($y / 4)) % 2) -eq 0) { 40 } else { 230 } }
    elseif ($c -eq 1) { (37 * $x + 89 * $y) % 256 }
    else { (53 * $x + 19 * $y) % 256 } }
$mask = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { $x * 17 } elseif ($c -eq 1) { $y * 17 } else { 128 } }
$noise = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { ((3 * $x + 5 * $y) % 16) * 17 } elseif ($c -eq 1) { ((2 * $x + 7 * $y) % 16) * 17 } else { (($x + $y) % 16) * 17 } }
$layerTex = New-EmbeddedTex $layer 13 16 16
$maskTex = New-EmbeddedTex $mask 13 16 16
$noiseTex = New-EmbeddedTex $noise 13 16 16
$layerMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/ramp.tex"] } ] }'
$layerModel = '{ "autosize": true, "material": "materials/ramp.json" }'
$fxDef = '{ "name": "twirl", "passes": [ { "material": "materials/effects/twirl.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "page", "image": "models/ramp.json", "origin": "32 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/twirl/effect.json", "passes": [ {
        "combos": { "ELLIPTICAL": 1, "NOISE": 0, "REPEAT": 0, "INNER": 0, "MASK": 1 },
        "constantshadervalues": {
          "center": "0.5 0.5",
          "size": 0.5,
          "feather": 0.05,
          "ratio": 1.0,
          "angle": 0.0,
          "amount": 1.0,
          "speed": 1.0,
          "phase": 0.0
        }, "textures": [null, "materials/mask.tex", "materials/noise.tex"] } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock twirl effect fixture" }'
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
Write-Bin "materials/noise.tex" $noiseTex
Write-Text "effects/twirl/effect.json" $fxDef
Write-Output ("wrote twirl fixture in " + $OutDir)
