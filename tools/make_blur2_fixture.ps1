# Generates the synthetic M3.2w fixture (loose project files): native Directional Blur
# effect on solid layers, using the blur ping-pong pipeline (single blur pass along a
# direction vector, radius = round(length * 8 / 2) pixels).
#   hblur @ (16.5,18) size 6x6 white, angle 0,  length 2.0 -> radius 8 horizontal smear
#   vblur @ (46,18)   size 6x6 white, angle 90, length 2.0 -> radius 8 vertical smear
#
# Output: tests/fixtures/we-blur2/
# Usage:  pwsh -File tools/make_blur2_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-blur2"
}
$utf8 = New-Object System.Text.UTF8Encoding($false)
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "hblur", "solid": true, "origin": "16.5 18 0", "size": "6 6", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/directionalblur/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_angle": 0.0, "ui_editor_properties_length": 2.0 } } ] } ] },
    { "id": 2, "name": "vblur", "solid": true, "origin": "46 18 0", "size": "6 6", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/directionalblur/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_angle": 90.0, "ui_editor_properties_length": 2.0 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic directional blur fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote directional blur fixture in " + $OutDir)
