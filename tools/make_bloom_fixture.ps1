# Generates the synthetic M3.2y fixture (loose project files): native Bloom effect
# (bright-pass threshold -> box blur -> additive over the canvas -> sharp layer on top).
#   dim    @ (16.5,18) size 8x8 color 0.6, threshold 0.7 -> bright-pass drops it, no halo; sharp gray
#   bright @ (44,18)   size 8x8 color 1.0, threshold 0.5 -> passes; halo added over clear
#
# Output: tests/fixtures/we-bloom/
# Usage:  pwsh -File tools/make_bloom_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-bloom"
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
    { "id": 1, "name": "dim", "solid": true, "origin": "16.5 18 0", "size": "8 8", "color": "0.6 0.6 0.6", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/bloom/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_scale": "1 1", "ui_editor_properties_intensity": 1.0, "ui_editor_properties_threshold": 0.7 } } ] } ] },
    { "id": 2, "name": "bright", "solid": true, "origin": "44 18 0", "size": "8 8", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/bloom/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_scale": "1 1", "ui_editor_properties_intensity": 1.0, "ui_editor_properties_threshold": 0.5 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic bloom fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote bloom fixture in " + $OutDir)
