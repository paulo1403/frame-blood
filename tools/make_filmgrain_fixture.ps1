# Generates the synthetic M3.12 fixture (loose project files): stock filmgrain effect.
#   layer: 16x16 flat gray (128,128,128), size 24x24 at world (32,18)
#   noise: 16x16 PNG, r=x*17, g=(15-x)*17, b=y*17, a=255 (util/noise stand-in)
#   filmgrain: strength 2, exponent 0.5, scale 1, BLENDMODE 12 (soft light), GREYSCALE 1
#   noise UVs (aspect 1): (u+frac t, v+frac t)*scale and (u-2.5 frac t, v-2.5 frac t)*scale*0.52
# Output: tests/fixtures/we-filmgrain/
# Usage:  pwsh -File tools/make_filmgrain_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-filmgrain"
}
function New-FlatPngBytes([int]$w, [int]$h, [int]$r, [int]$g, [int]$b) {
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    for ($y = 0; $y -lt $h; $y++) {
        for ($x = 0; $x -lt $w; $x++) {
            $bmp.SetPixel($x, $y, [System.Drawing.Color]::FromArgb(255, $r, $g, $b))
        }
    }
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    $bytes = $ms.ToArray()
    $ms.Dispose()
    return $bytes
}
function New-NoisePngBytes([int]$w, [int]$h) {
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    for ($y = 0; $y -lt $h; $y++) {
        for ($x = 0; $x -lt $w; $x++) {
            $bmp.SetPixel($x, $y, [System.Drawing.Color]::FromArgb(255, ($x * 17), ((15 - $x) * 17), ($y * 17)))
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
$grayTex = New-EmbeddedTex (New-FlatPngBytes 16 16 128 128 128) 13 16 16
$noiseTex = New-EmbeddedTex (New-NoisePngBytes 16 16) 13 16 16
$grayMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/gray.tex"] } ] }'
$grayModel = '{ "autosize": true, "material": "materials/gray.json" }'
$fxDef = '{ "name": "filmgrain", "passes": [ { "material": "materials/effects/filmgrain.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "grained", "image": "models/gray.json", "origin": "32 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/filmgrain/effect.json", "passes": [ { "combos": { "BLENDMODE": 12, "GREYSCALE": 1 }, "constantshadervalues": {
        "strength": 2.0, "exponent": 0.5, "scale": 1.0
      }, "textures": [null, "materials/noise.tex"] } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock filmgrain effect fixture" }'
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
Write-Text "models/gray.json" $grayModel
Write-Text "materials/gray.json" $grayMat
Write-Bin "materials/gray.tex" $grayTex
Write-Bin "materials/noise.tex" $noiseTex
Write-Text "effects/filmgrain/effect.json" $fxDef
Write-Output ("wrote filmgrain fixture in " + $OutDir)
