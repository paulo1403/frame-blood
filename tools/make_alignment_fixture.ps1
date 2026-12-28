# Generates the synthetic M3.44 fixture (loose project files): object alignment anchors.
# 64x36 ortho, clear "0.1 0.2 0.3". Solid layers:
#   center  origin (16,18) size 6x4 color 1 0 0 alignment "center"  -> box x 13..19, y 16..20
#   left    origin (16,18) size 8x4 color 0 1 0 alignment "left"    -> box x 16..24, y 16..20
#   topleft origin (16,18) size 8x6 color 0 0 1 alignment "topleft" -> box x 16..24, y 12..18
#   bottom  origin (32,8)  size 8x4 color 1 0 1 alignment "bottom"  -> box x 28..36, y 8..12
#   left-rot origin (48,18) size 8x4 color 1 1 0 alignment "left", scale (2,1), angle pi/2.
#     Local = T(origin) * R(pi/2) * S(2,1) * T(ax=+4, ay=0) -> centre (48,26), world box
#     x 46..50, y 18..34 (anchor/pivot at origin (48,18); box centred at origin would put it
#     at y 10..26, and an unrotated/unscaled offset would put it elsewhere).
# Expected pixel values derived independently with calc_alignment.js (node oracle of the
# local = T(origin)*R*S*T(ax,ay) formula and solid quad rasterization).
# Output: tests/fixtures/we-alignment/
# Usage:  pwsh -File tools/make_alignment_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-alignment"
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
    { "id": 1, "name": "center", "solid": true, "origin": "16 18 0", "size": "6 4",
      "color": "1 0 0", "alpha": 1.0, "visible": true, "alignment": "center" },
    { "id": 2, "name": "left", "solid": true, "origin": "16 18 0", "size": "8 4",
      "color": "0 1 0", "alpha": 1.0, "visible": true, "alignment": "left" },
    { "id": 3, "name": "topleft", "solid": true, "origin": "16 18 0", "size": "8 6",
      "color": "0 0 1", "alpha": 1.0, "visible": true, "alignment": "topleft" },
    { "id": 5, "name": "bottom", "solid": true, "origin": "32 8 0", "size": "8 4",
      "color": "1 0 1", "alpha": 1.0, "visible": true, "alignment": "bottom" },
    { "id": 4, "name": "left-rot", "solid": true, "origin": "48 18 0", "size": "8 4",
      "scale": "2 1 1", "angles": "0 0 1.5707963267948966",
      "color": "1 1 0", "alpha": 1.0, "visible": true, "alignment": "left" }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic object alignment anchor fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Output ("wrote alignment fixture in " + $OutDir)
