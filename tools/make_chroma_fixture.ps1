# Generates the synthetic M3.3a fixture (loose project files): native Chromatic Aberration.
# White 4x8 vertical bar at origin (50,18) (cols 48..51, rows 14..21) with radial R/B split
# strength 0.2: R shifts outwards, B inwards by (pixel - centre) * strength; G stays put;
# alpha = max of the sampled alphas.
#
# Output: tests/fixtures/we-chroma/
# Usage:  pwsh -File tools/make_chroma_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-chroma"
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
    { "id": 1, "name": "bar", "solid": true, "origin": "50 18 0", "size": "4 8", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/chromaticaberration/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_strength": 0.2 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic chromatic aberration fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote chromatic aberration fixture in " + $OutDir)
