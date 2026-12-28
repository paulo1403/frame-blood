# Generates the synthetic M3.39 fixture (loose project files): texture-less flat/solid
# material layers (stock util/solidlayer.json / flatalpha.json / flattexture.json shapes).
#   red   @ (8,18)  size 12x12, color 1 0 0 alpha 1.0, model box.json   -> solidlayer.json (shader flat, translucent, no textures)
#   green @ (22,18) size from model width/height 12x12, color 0 1 0 alpha 0.5, box2.json -> flatalpha.json (shader flat, translucent, no textures)
#   blue  @ (36,18) size 12x12, color 1 1 1 alpha 1.0, box3.json -> flattexture.json (shader minimalalpha, translucent, no textures)
#         effects: tint 0.2 0.5 1 + opacity 0.5 -> premul (0.1,0.25,0.5) over clear -> R38 G89 B166
#   tex   @ (50,18) size 12x12, 16x16 solid yellow embedded PNG tex -> R255 G255 B0 (textured contrast layer)
# Clear "0.1 0.2 0.3" (R26 G51 B77); expected red R255 G0 B0, green R13 G153 B38.
# Output: tests/fixtures/we-solidlayer/
# Usage:  pwsh -File tools/make_solidlayer_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-solidlayer"
}
function New-SolidPngBytes([int]$w, [int]$h, [int]$r, [int]$g, [int]$b) {
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $gr = [System.Drawing.Graphics]::FromImage($bmp)
    $gr.Clear([System.Drawing.Color]::FromArgb(255, $r, $g, $b))
    $gr.Dispose()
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
$yellowTex = New-EmbeddedTex (New-SolidPngBytes 16 16 255 255 0) 13 16 16
$box1 = '{ "autosize": true, "material": "materials/solidlayer.json" }'
$box2 = '{ "autosize": false, "width": 12, "height": 12, "material": "materials/flatalpha.json" }'
$box3 = '{ "autosize": true, "material": "materials/flattexture.json" }'
$box4 = '{ "autosize": true, "material": "materials/tex.json" }'
$solidMat = '{ "passes": [ { "shader": "flat", "cullmode": "nocull", "depthtest": "disabled", "depthwrite": "disabled", "blending": "translucent" } ] }'
$flatAlphaMat = '{ "passes": [ { "shader": "flat", "blending": "translucent" } ] }'
$flatTexMat = '{ "passes": [ { "shader": "minimalalpha", "cullmode": "nocull", "depthtest": "disabled", "depthwrite": "disabled", "blending": "translucent" } ] }'
$texMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/yellow.tex"] } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "red", "image": "models/box.json", "origin": "8 18 0", "size": "12 12", "color": "1 0 0", "alpha": 1.0, "visible": true },
    { "id": 2, "name": "green", "image": "models/box2.json", "origin": "22 18 0", "color": "0 1 0", "alpha": 0.5, "visible": true },
    { "id": 3, "name": "blue", "image": "models/box3.json", "origin": "36 18 0", "size": "12 12", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [
        { "file": "effects/tint/effect.json", "visible": true, "passes": [ { "constantshadervalues": { "ui_editor_properties_color": "0.2 0.5 1" } } ] },
        { "file": "effects/opacity/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_opacity": 0.5 } } ] }
      ] },
    { "id": 4, "name": "tex", "image": "models/box4.json", "origin": "50 18 0", "size": "12 12", "color": "1 1 1", "alpha": 1.0, "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic texture-less flat/solid material fixture" }'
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
Write-Text "models/box.json" $box1
Write-Text "models/box2.json" $box2
Write-Text "models/box3.json" $box3
Write-Text "models/box4.json" $box4
Write-Text "materials/solidlayer.json" $solidMat
Write-Text "materials/flatalpha.json" $flatAlphaMat
Write-Text "materials/flattexture.json" $flatTexMat
Write-Text "materials/tex.json" $texMat
Write-Bin "materials/yellow.tex" $yellowTex
Write-Output ("wrote solidlayer fixture in " + $OutDir)
