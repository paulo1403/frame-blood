# Generates the synthetic M3.32 fixture (loose project files): stock edgedetection effect.
#   layer: 16x16 RGB bold shape, a=255, size 24x24 at world (32,18)
#          dark background rgb(24,56,88); bright block x=2..13,y=2..13 rgb(232,208,48);
#          inner detail block x=6..9,y=6..9 rgb(16,32,96)
#   effect: alpha 1.0, brightness 1.0, outlinecolor "1 0 0", outlinecolorbg "1 1 1",
#           detectthreshold 0.3, detectmultiply 1.5, size 1.0, combos BLENDMODE=0
# Output: tests/fixtures/we-edgedetection/
# Usage:  pwsh -File tools/make_edgedetection_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-edgedetection"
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
    if ($x -ge 6 -and $x -le 9 -and $y -ge 6 -and $y -le 9) {
        if ($c -eq 0) { 16 } elseif ($c -eq 1) { 32 } else { 96 }
    } elseif ($x -ge 2 -and $x -le 13 -and $y -ge 2 -and $y -le 13) {
        if ($c -eq 0) { 232 } elseif ($c -eq 1) { 208 } else { 48 }
    } else {
        if ($c -eq 0) { 24 } elseif ($c -eq 1) { 56 } else { 88 }
    } }
$layerTex = New-EmbeddedTex $layer 13 16 16
$layerMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/ramp.tex"] } ] }'
$layerModel = '{ "autosize": true, "material": "materials/ramp.json" }'
$fxDef = '{ "name": "edgedetection", "passes": [ { "material": "materials/effects/edgedetection.json" } ] }'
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
      "effects": [ { "file": "effects/edgedetection/effect.json", "passes": [ {
        "combos": { "BLENDMODE": 0 },
        "constantshadervalues": {
          "alpha": 1.0,
          "brightness": 1.0,
          "outlinecolor": "1 0 0",
          "outlinecolorbg": "1 1 1",
          "detectthreshold": 0.3,
          "detectmultiply": 1.5,
          "size": 1.0
        } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock edgedetection effect fixture" }'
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
Write-Text "effects/edgedetection/effect.json" $fxDef
Write-Output ("wrote edgedetection fixture in " + $OutDir)
