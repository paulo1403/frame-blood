# Generates the synthetic M3.2z fixture (loose project files): native Pixelate effect.
# 2x2 nearest-filtered RGBA texture (TL red, TR green, BL blue, BR yellow) on an image
# layer at origin (32,18) size 16x8 with pixelate scale "1 1" (8x8 pixel blocks).
# At 64x36: the layer covers cols 24..39, rows 14..21; with 8x8 blocks every painted output
# pixel samples its block-centre source pixel: block cols 24..31 sample col 28, block cols
# 32..39 sample col 36, block rows 16..23 sample row 20 -> cols 24..31 become blue (BL),
# cols 32..39 become yellow (BR); rows 14..15 are cleared and rows 22..23 are filled.
#
# Output: tests/fixtures/we-pixel/
# Usage:  pwsh -File tools/make_pixel_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-pixel"
}
function Magic9([string]$m) {
    $b = New-Object byte[] 9
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes($m), $b, 8)
    return $b
}
function Put([System.IO.MemoryStream]$ms, [byte[]]$bytes) { $ms.Write($bytes, 0, $bytes.Length) }
$utf8 = New-Object System.Text.UTF8Encoding($false)

# chk.tex: 2x2 RGBA8888 nearest (flags 1)
$ms = New-Object System.IO.MemoryStream
Put $ms (Magic9 "TEXV0005"); Put $ms (Magic9 "TEXI0001")
$bw = New-Object System.IO.BinaryWriter($ms)
$bw.Write([uint32]0); $bw.Write([uint32]1) # RGBA8888, NO_INTERPOLATION
$bw.Write([uint32]2); $bw.Write([uint32]2); $bw.Write([uint32]2); $bw.Write([uint32]2); $bw.Write([uint32]0)
Put $ms (Magic9 "TEXB0001")
$bw.Write([uint32]1); $bw.Write([uint32]1); $bw.Write([uint32]2); $bw.Write([uint32]2)
$raw = [byte[]]@(
    255,0,0,255,    0,255,0,255,
    0,0,255,255,    255,255,0,255
)
$bw.Write([uint32]$raw.Length); Put $ms $raw; $bw.Flush()
$chkTex = $ms.ToArray()

$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "pix", "image": "models/chk.json", "origin": "32 18 0", "size": "16 8", "visible": true,
      "effects": [ { "file": "effects/pixelate/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_scale": "1 1" } } ] } ] }
  ]
}
'@
$model = '{ "material": "materials/chk.json", "autosize": false, "width": 2, "height": 2 }'
$mat = '{ "passes": [ { "blending": "normal", "shader": "genericimage2", "textures": ["materials/chk.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic pixelate fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-File "models/chk.json" ($utf8.GetBytes($model))
Write-File "materials/chk.json" ($utf8.GetBytes($mat))
Write-File "materials/chk.tex" $chkTex
Write-Output ("wrote pixelate fixture in " + $OutDir)
