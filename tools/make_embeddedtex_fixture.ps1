# Generates the synthetic M3.7 fixture (loose project files): embedded FreeImage textures
# (TEXB0003 with JPEG/PNG payloads decoded via WIC) and solid:true + image object precedence.
#   materials/red.tex:   TEXB0003 embedded JPEG (16x16 solid 200,80,40), layer solid:true + image
#   materials/green.tex: TEXB0003 embedded PNG  (16x16 solid 40,200,80), normal image layer
#   layer red   @ world (24,18) size 8x8 -> (200,80,40)
#   layer green @ world (44,18) size 8x8 -> (40,200,80)
# Output: tests/fixtures/we-embeddedtex/
# Usage:  pwsh -File tools/make_embeddedtex_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-embeddedtex"
}
function New-SolidImageBytes([int]$w, [int]$h, [System.Drawing.Imaging.ImageFormat]$fmt, [int]$r, [int]$g, [int]$b) {
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $gr = [System.Drawing.Graphics]::FromImage($bmp)
    $gr.Clear([System.Drawing.Color]::FromArgb(255, $r, $g, $b))
    $gr.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, $fmt)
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
    $bw.Write([uint32]$freeFmt) # 2 = JPG, 13 = PNG (FreeImage ids)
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
$jpeg = New-SolidImageBytes 16 16 ([System.Drawing.Imaging.ImageFormat]::Jpeg) 200 80 40
$png = New-SolidImageBytes 16 16 ([System.Drawing.Imaging.ImageFormat]::Png) 40 200 80
$redTex = New-EmbeddedTex $jpeg 2 16 16
$greenTex = New-EmbeddedTex $png 13 16 16
$redMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/red.tex"] } ] }'
$greenMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/green.tex"] } ] }'
$redModel = '{ "autosize": true, "material": "materials/red.json" }'
$greenModel = '{ "autosize": true, "material": "materials/green.json" }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "red", "image": "models/red.json", "solid": true, "origin": "24 18 0", "size": "8 8", "color": "1 1 1", "alpha": 1.0, "visible": true },
    { "id": 2, "name": "green", "image": "models/green.json", "origin": "44 18 0", "size": "8 8", "color": "1 1 1", "alpha": 1.0, "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic embedded-FreeImage texture fixture" }'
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
Write-Text "models/red.json" $redModel
Write-Text "models/green.json" $greenModel
Write-Text "materials/red.json" $redMat
Write-Text "materials/green.json" $greenMat
Write-Bin "materials/red.tex" $redTex
Write-Bin "materials/green.tex" $greenTex
Write-Output ("wrote embeddedtex fixture in " + $OutDir)
