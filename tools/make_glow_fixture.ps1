# Generates the synthetic M3.2x fixture (loose project files): native Glow effect
# (blurred copy of the layer added additively over the canvas, then the sharp layer on top).
#   glow @ (16.5,18) size 8x8 color (0.8,1,1), scale "1 1" (radius 8 px), intensity 1.0
#
# Output: tests/fixtures/we-glow/
# Usage:  pwsh -File tools/make_glow_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-glow"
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
    { "id": 1, "name": "glow", "solid": true, "origin": "16.5 18 0", "size": "8 8", "color": "0.8 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/glow/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_scale": "1 1", "ui_editor_properties_intensity": 1.0 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic glow fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote glow fixture in " + $OutDir)
