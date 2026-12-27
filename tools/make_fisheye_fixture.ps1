# Generates the synthetic M3.25 fixture (loose project files): stock fisheye effect.
#   layer: 16x16 RGB non-linear tiled pattern, a=255, size 24x24, aspect 1,
#          r=((x*x+3y+1)%16)*17, g=((y*y+5x+2)%16)*17, b=((x*y+2x+7y+3)%16)*17
#   object 1 "lens": world (16,18), BACKGROUND=0, size 0.8, distortion 1.5, center "0.5 0.5"
#          (lowercase constant keys; outside the lens circle alpha = 0)
#   object 2 "lensbg": world (48,18), BACKGROUND=1, size 0.9, distortion 0.8, center "0.45 0.55"
#          (ui_editor_properties_* constant keys; outside the lens circle keeps the unwarped sample)
# Output: tests/fixtures/we-fisheye/
# Usage:  pwsh -File tools/make_fisheye_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-fisheye"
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
# 4x4 checkerboard of 4-texel cells plus non-linear channel ramps so barrel distortion is clearly visible.
$ramp = New-PngBytes 16 16 { param($x,$y,$c)
    if ($c -eq 0) { (($x * $x + 3 * $y + 1) % 16) * 17 } elseif ($c -eq 1) { (($y * $y + 5 * $x + 2) % 16) * 17 } else { (($x * $y + 2 * $x + 7 * $y + 3) % 16) * 17 }
}
$rampTex = New-EmbeddedTex $ramp 13 16 16
$rampMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/ramp.tex"] } ] }'
$rampModel = '{ "autosize": true, "material": "materials/ramp.json" }'
$fxDef = '{ "name": "fisheye", "passes": [ { "material": "materials/effects/fisheye.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "lens", "image": "models/ramp.json", "origin": "16 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fisheye/effect.json", "passes": [ {
        "combos": { "BACKGROUND": 0 },
        "constantshadervalues": { "size": 0.8, "distortion": 1.5, "center": "0.5 0.5" } } ] } ] },
    { "id": 2, "name": "lensbg", "image": "models/ramp.json", "origin": "48 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fisheye/effect.json", "passes": [ {
        "combos": { "BACKGROUND": 1 },
        "constantshadervalues": {
          "ui_editor_properties_size": 0.9, "ui_editor_properties_distortion": 0.8, "ui_editor_properties_center": "0.45 0.55"
        } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock fisheye effect fixture" }'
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
Write-Text "effects/fisheye/effect.json" $fxDef
Write-Output ("wrote fisheye fixture in " + $OutDir)
