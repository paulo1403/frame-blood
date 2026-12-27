# Generates the synthetic M3.19 fixture (loose project files): stock shine effect.
#   layer: 32x18 at world (32,18); ramp.tex 16x16 opaque: bright block cols 0..7 & rows 0..7
#          RGB(255,200,100), else RGB(20,20,20), a=255
#   mask: mask.tex 16x16 RGBA r=x*17, g=b=0, a=255
#   noise: noise.tex 16x16 RGBA r=((3x+5y)%16)*17, g=b=0, a=255
#   shine: threshold 0.3, NOISE=1, EDGES=4, SAMPLES=0 (4 taps), ray length 0.5, intensity 1.5,
#          color "1 0.5 0.25", direction 0, speed 0.5, noise amount 0.5, speed 0, scale 1,
#          blur scale "1 1", defaults KERNEL=0 (13-tap), BLENDMODE=9 (add), COPYBG=0
# Output: tests/fixtures/we-shine/
# Usage:  pwsh -File tools/make_shine_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shine"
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
$ramp = New-PngBytes 16 16 { param($x,$y,$c) if ($x -lt 8 -and $y -lt 8) { if ($c -eq 0) { 255 } elseif ($c -eq 1) { 200 } else { 100 } } else { 20 } }
$mask = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { $x * 17 } else { 0 } }
$noise = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { ((3 * $x + 5 * $y) % 16) * 17 } else { 0 } }
$rampTex = New-EmbeddedTex $ramp 13 16 16
$maskTex = New-EmbeddedTex $mask 13 16 16
$noiseTex = New-EmbeddedTex $noise 13 16 16
$rampMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/ramp.tex"] } ] }'
$rampModel = '{ "autosize": true, "material": "materials/ramp.json" }'
$fxDef = '{ "name": "shine", "passes": [ { "material": "materials/effects/shine.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "glint", "image": "models/ramp.json", "origin": "32 18 0", "size": "32 18", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/shine/effect.json", "passes": [
        { "combos": { "EDGES": 4, "SAMPLES": 0, "NOISE": 1 },
          "constantshadervalues": {
            "ui_editor_properties_ray_threshold": 0.3, "ui_editor_properties_noise_amount": 0.5,
            "ui_editor_properties_noise_speed": 0, "ui_editor_properties_noise_scale": 1 },
          "textures": [null, "materials/mask.tex", "materials/noise.tex"] },
        { "constantshadervalues": {
          "ui_editor_properties_ray_length": 0.5, "ui_editor_properties_ray_intensity": 1.5,
          "ui_editor_properties_color": "1 0.5 0.25", "ui_editor_properties_direction": 0,
          "ui_editor_properties_speed": 0.5 } },
        { "constantshadervalues": { "ui_editor_properties_blur_scale": "1 1" } },
        {},
        {}
      ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock shine effect fixture" }'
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
Write-Bin "materials/noise.tex" $noiseTex
Write-Text "effects/shine/effect.json" $fxDef
Write-Output ("wrote shine fixture in " + $OutDir)
