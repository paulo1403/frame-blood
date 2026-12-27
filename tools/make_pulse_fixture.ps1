# Generates the synthetic M3.9 fixture (loose project files): stock pulse effect.
#   layer (solid color 200,80,40) with pulse effect: amount 1, speed 1, phase pi, power 1,
#     bounds 0 1, tintlow 0.5 1 1, tinthigh 1 1 1, BLENDMODE 9 (add, stock default)
#   t=0:    sin(pi - pi/2)=1 -> pulse 1 -> A+B clamped = (255,160,80)
#   t=pi:   sin(pi + pi/2)=-1 -> pulse 0 -> rgb*tintlow = (100,80,40)
# Output: tests/fixtures/we-pulse/
# Usage:  pwsh -File tools/make_pulse_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-pulse"
}
$fxDef = '{ "name": "pulse", "passes": [ { "material": "materials/effects/pulse.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "pulsed", "solid": true, "origin": "32 18 0", "size": "8 8", "color": "0.784314 0.313725 0.156863", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/pulse/effect.json", "passes": [ { "constantshadervalues": {
        "amount": 1.0, "speed": 1.0, "phase": 3.14159265, "power": 1.0,
        "bounds": "0 1", "tintlow": "0.5 1 1", "tinthigh": "1 1 1", "noiseamount": 0.0
      } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock pulse effect fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/pulse/effect.json" $fxDef
Write-Output ("wrote pulse fixture in " + $OutDir)
