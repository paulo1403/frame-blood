# Generates the synthetic M3.24 fixture (loose project files): stock colorkey effect.
#   layer: 16x16 RGB colour bands, a=255, size 24x24 at world (16,18) and (48,18), aspect 1
#          columns 0..3  = (255,0,255)   exact key colour (delta 0)
#          columns 4..7  = (242,15,242)  near-key, soft blend (~0.21)
#          columns 8..11 = (240,25,240)  mid-key, soft blend (~0.61)
#          columns 12..15 = (51,204,77)  far colour, opaque (blend 1)
#   effect 1 (layer at 16,18): key color "1 0 1", tolerance 0.1, fuzziness 0.2, alpha 0.25,
#          combos INVERT=0 FLATTEN=0, constants in ui_editor_properties_* spelling
#   effect 2 (layer at 48,18): same key/params, combos INVERT=1 FLATTEN=1, lowercase constants
# Output: tests/fixtures/we-colorkey/
# Usage:  pwsh -File tools/make_colorkey_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-colorkey"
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
$bands = New-PngBytes 16 16 { param($x,$y,$c)
    if ($x -lt 4) { if ($c -eq 0) { 255 } elseif ($c -eq 1) { 0 } else { 255 } }
    elseif ($x -lt 8) { if ($c -eq 0) { 242 } elseif ($c -eq 1) { 15 } else { 242 } }
    elseif ($x -lt 12) { if ($c -eq 0) { 240 } elseif ($c -eq 1) { 25 } else { 240 } }
    else { if ($c -eq 0) { 51 } elseif ($c -eq 1) { 204 } else { 77 } }
}
$bandsTex = New-EmbeddedTex $bands 13 16 16
$bandsMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/bands.tex"] } ] }'
$bandsModel = '{ "autosize": true, "material": "materials/bands.json" }'
$fxDef = '{ "name": "colorkey", "passes": [ { "material": "materials/effects/colorkey.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "keyed", "image": "models/bands.json", "origin": "16 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/colorkey/effect.json", "passes": [ {
        "combos": { "INVERT": 0, "FLATTEN": 0 },
        "constantshadervalues": {
          "ui_editor_properties_color": "1 0 1", "ui_editor_properties_tolerance": 0.1,
          "ui_editor_properties_fuzziness": 0.2, "ui_editor_properties_write_alpha": 0.25
        } } ] } ] },
    { "id": 2, "name": "invertflat", "image": "models/bands.json", "origin": "48 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/colorkey/effect.json", "passes": [ {
        "combos": { "INVERT": 1, "FLATTEN": 1 },
        "constantshadervalues": {
          "color": "1 0 1", "tolerance": 0.1, "fuzziness": 0.2, "alpha": 0.25
        } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock colorkey effect fixture" }'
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
Write-Text "models/bands.json" $bandsModel
Write-Text "materials/bands.json" $bandsMat
Write-Bin "materials/bands.tex" $bandsTex
Write-Text "effects/colorkey/effect.json" $fxDef
Write-Output ("wrote colorkey fixture in " + $OutDir)
