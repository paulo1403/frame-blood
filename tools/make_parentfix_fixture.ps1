# Generates the synthetic M3.43 fixture (loose project files): skipped-parent transform placeholders.
# 64x36 ortho, clear "0.1 0.2 0.3" (R26 G51 B77).
#   id 100 "skipped-light": unsupported light object (never rendered, skipped with a diagnostic),
#          origin (20,18), scale (2,1), angle pi/2 -> placeholder world M = [[0,-1],[2,0]], t=(20,18)
#   id 1   "child": parent 100, solid 4x4 origin (6,0) color (1,0.5,0) -> world centre
#          M*(6,0)+(20,18) = (20,30) -> pixel (20,6); box rotated/scaled to scene x 18..22, y 26..34
#          (pixels x 18..21, y 2..9); without the parent transform it would sit at (6,0) -> offscreen.
#   id 101 "hidden-anchor": parent 100, solid 2x2 origin (0,4), visible false -> invisible (skipped)
#          placeholder; world t = M*(0,4)+(20,18) = (16,18), matrix M.
#   id 3   "grandchild": parent 101, solid 2x2 origin (0,2) color (0.5,0.5,1) -> world centre
#          M*(0,2)+(16,18) = (14,18) -> pixel (14,18) (pixels x 13..14, y 16..19).
#   id 2   "orphan": parent 999 (not present in scene.json), solid 4x4 origin (50,30)
#          color (0.2,1,0.4) -> local transform only: pixel centre (50,6) R51 G255 B102; keeps the
#          "parent id 999 not found; local transform used" diagnostic.
# Expected values derived with an independent node oracle (calc_parentfix.js).
# Output: tests/fixtures/we-parentfix/
# Usage:  pwsh -File tools/make_parentfix_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-parentfix"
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
    { "id": 100, "name": "skipped-light", "light": "lights/spot.json", "origin": "20 18 0",
      "scale": "2 1 1", "angles": "0 0 1.5707963267948966", "visible": true },
    { "id": 1, "name": "child", "parent": 100, "solid": true, "origin": "6 0 0", "size": "4 4",
      "color": "1 0.5 0", "alpha": 1.0, "visible": true },
    { "id": 101, "name": "hidden-anchor", "parent": 100, "solid": true, "origin": "0 4 0", "size": "2 2",
      "color": "1 1 1", "alpha": 1.0, "visible": false },
    { "id": 3, "name": "grandchild", "parent": 101, "solid": true, "origin": "0 2 0", "size": "2 2",
      "color": "0.5 0.5 1", "alpha": 1.0, "visible": true },
    { "id": 2, "name": "orphan", "parent": 999, "solid": true, "origin": "50 30 0", "size": "4 4",
      "color": "0.2 1 0.4", "alpha": 1.0, "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic skipped-parent transform fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Output ("wrote parentfix fixture in " + $OutDir)
