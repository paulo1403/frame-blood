# Generates the synthetic M3.41 fixture (loose project files): object colorBlendMode compositing.
# 64x36 ortho, clear "0.1 0.2 0.3"; solid layers in draw order:
#   base      origin (14,18) size 20x20 color 0.8 0.6 0.4 alpha 1    mode 0 (normal)
#   addsrc    origin (24,18) size 20x20 color 0.5 0.25 0.5 alpha 1   mode 9 (add), overlaps base
#   mulsrc    origin (38,18) size 20x20 color 0.5 0.75 0.25 alpha 1  mode 2 (multiply), overlaps add
#   lightensrc origin (52,9) size 20x10 color 0.3 0.9 0.1 alpha 1    mode 6 (lighten), overlaps mul
#   screensrc origin (50,18) size 20x20 color 0.8 0.4 0.2 alpha 0.5  mode 7 (screen), semi-transparent,
#             overlaps mul and lighten
# Expected pixel values derived independently with calc_colormode.js (node oracle of stock
# ApplyBlending on straight colours, opacity = fg alpha, premultiplied composite over clear).
# Output: tests/fixtures/we-colormode/
# Usage:  pwsh -File tools/make_colormode_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-colormode"
}
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "base", "solid": true, "origin": "14 18 0", "size": "20 20",
      "color": "0.8 0.6 0.4", "alpha": 1.0, "visible": true },
    { "id": 2, "name": "addsrc", "solid": true, "origin": "24 18 0", "size": "20 20",
      "color": "0.5 0.25 0.5", "alpha": 1.0, "visible": true, "colorBlendMode": 9 },
    { "id": 3, "name": "mulsrc", "solid": true, "origin": "38 18 0", "size": "20 20",
      "color": "0.5 0.75 0.25", "alpha": 1.0, "visible": true, "colorBlendMode": 2 },
    { "id": 4, "name": "lightensrc", "solid": true, "origin": "52 9 0", "size": "20 10",
      "color": "0.3 0.9 0.1", "alpha": 1.0, "visible": true, "colorBlendMode": 6 },
    { "id": 5, "name": "screensrc", "solid": true, "origin": "50 18 0", "size": "20 20",
      "color": "0.8 0.4 0.2", "alpha": 0.5, "visible": true, "colorBlendMode": 7 }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic object colorBlendMode fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Output ("wrote colorBlendMode fixture in " + $OutDir)
