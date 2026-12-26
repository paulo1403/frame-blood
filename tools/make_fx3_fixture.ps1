# Generates the synthetic M3.2v fixture (loose project files): native stock Sepia,
# Temperature (white balance), Posterize and Threshold effects on solid layers.
#   sepia       @ (8,26)  color .8 .6 .4 + sepia amount 1             -> (217,193,150)
#   temperature @ (24,26) color .5 .5 .5 + temperature .4 (R x1.2, B x0.8) -> (153,128,102)
#   posterize   @ (40,26) color .37 .62 .88 + levels 4 (3 steps)      -> (85,170,255)
#   thr-dark    @ (56,26) color .7 .2 .2 + threshold .5 -> luma .35 < .5 -> black
#   thr-light   @ (56,18) color .9 .9 .9 + threshold .5 -> luma .9 >= .5 -> white
#   combo       @ (40,18) color .5 .5 .5 + sepia 1 + posterize 4      -> (170,170,85)
#
# Output: tests/fixtures/we-fx3/
# Usage:  pwsh -File tools/make_fx3_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-fx3"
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
    { "id": 1, "name": "sepia", "solid": true, "origin": "8 26 0", "size": "8 8", "color": "0.8 0.6 0.4", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/sepia/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_amount": 1.0 } } ] } ] },
    { "id": 2, "name": "temperature", "solid": true, "origin": "24 26 0", "size": "8 8", "color": "0.5 0.5 0.5", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/temperature/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_temperature": 0.4 } } ] } ] },
    { "id": 3, "name": "posterize", "solid": true, "origin": "40 26 0", "size": "8 8", "color": "0.37 0.62 0.88", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/posterize/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_levels": 4.0 } } ] } ] },
    { "id": 4, "name": "thr-dark", "solid": true, "origin": "56 26 0", "size": "8 8", "color": "0.7 0.2 0.2", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/threshold/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_threshold": 0.5 } } ] } ] },
    { "id": 5, "name": "thr-light", "solid": true, "origin": "56 18 0", "size": "8 8", "color": "0.9 0.9 0.9", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/threshold/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_threshold": 0.5 } } ] } ] },
    { "id": 6, "name": "combo", "solid": true, "origin": "40 18 0", "size": "8 8", "color": "0.5 0.5 0.5", "alpha": 1.0, "visible": true,
      "effects": [
        { "file": "effects/sepia/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_amount": 1.0 } } ] },
        { "file": "effects/posterize/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_levels": 4.0 } } ] }
      ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic sepia/temperature/posterize/threshold fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote sepia/temperature/posterize/threshold fixture in " + $OutDir)
