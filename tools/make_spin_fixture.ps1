# Generates the synthetic M3.16 fixture (loose project files): stock spin effect.
#   layer: 16x16 RGB ramp r=x*17, g=y*17, b=((x+y)%16)*17, a=255, size 24x24 at world (32,18), aspect 1
#   mask:  16x16 r=x*17 (0..255 horizontal gradient), g=b=0, a=255
#   spin:  center 0.5 0.5, speed 1, ratio 0.5, angle 0.5, phase 0, size 0.4, feather 0.05
#          combos REPEAT=1 ELLIPTICAL=1, textures[1] = mask
# Output: tests/fixtures/we-spin/
# Usage:  pwsh -File tools/make_spin_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-spin"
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
$ramp = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { $x * 17 } elseif ($c -eq 1) { $y * 17 } else { (($x + $y) % 16) * 17 } }
$mask = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { $x * 17 } else { 0 } }
$rampTex = New-EmbeddedTex $ramp 13 16 16
$maskTex = New-EmbeddedTex $mask 13 16 16
$rampMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/ramp.tex"] } ] }'
$rampModel = '{ "autosize": true, "material": "materials/ramp.json" }'
$fxDef = '{ "name": "spin", "passes": [ { "material": "materials/effects/spin.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "spinner", "image": "models/ramp.json", "origin": "32 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/spin/effect.json", "passes": [ {
        "combos": { "REPEAT": 1, "ELLIPTICAL": 1 },
        "constantshadervalues": {
          "ui_editor_properties_speed": 1.0, "center": "0.5 0.5", "ratio": 0.5, "angle": 0.5, "phase": 0.0,
          "ui_editor_properties_size": 0.4, "ui_editor_properties_feather": 0.05
        }, "textures": [null, "materials/mask.tex"] } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock spin effect fixture" }'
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
Write-Text "models/ramp.json" $rampModel
Write-Text "materials/ramp.json" $rampMat
Write-Bin "materials/ramp.tex" $rampTex
Write-Bin "materials/mask.tex" $maskTex
Write-Text "effects/spin/effect.json" $fxDef
Write-Output ("wrote spin fixture in " + $OutDir)
