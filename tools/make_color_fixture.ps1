# Generates the synthetic M3.2t fixture (loose project files): native stock color effects
# (hue, saturation, contrast, colorize) on solid layers, plus a saturation timeline and a
# hue SceneScript.
#   hue-red      @ (8,26)  color 1 0 0  + hue 120 deg               -> green (0,255,0)
#   sat-gray     @ (24,26) color .8 .2 .2 + saturation 0             -> gray luma 0.3794 (~97)
#   contrast     @ (40,26) color .6 .4 .2 + contrast 2               -> (.7,.3,0) (~179,77,0)
#   colorize     @ (56,26) color 1 1 1 + colorize (1,.5,0) strength 1 -> (255,128,0)
#   anim-sat     @ (24,18) color .8 .2 .2 + saturation timeline 0->1 (2 s) -> gray at t=0, (204,51,51) at t=1
#   script-hue   @ (40,18) color 1 0 0 + hue script runtime*120       -> red at t=0, green at t=1
#   hue-yellow   @ (56,18) color 1 1 0 + hue 120 deg                  -> cyan (0,255,255)
#
# Output: tests/fixtures/we-color/
# Usage:  pwsh -File tools/make_color_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-color"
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
    { "id": 1, "name": "hue-red", "solid": true, "origin": "8 26 0", "size": "8 8", "color": "1 0 0", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/hue/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_hue": 120.0 } } ] } ] },
    { "id": 2, "name": "sat-gray", "solid": true, "origin": "24 26 0", "size": "8 8", "color": "0.8 0.2 0.2", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/saturation/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_saturation": 0.0 } } ] } ] },
    { "id": 3, "name": "contrast", "solid": true, "origin": "40 26 0", "size": "8 8", "color": "0.6 0.4 0.2", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/contrast/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_contrast": 2.0 } } ] } ] },
    { "id": 4, "name": "colorize", "solid": true, "origin": "56 26 0", "size": "8 8", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/colorize/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_color": "1 0.5 0", "ui_editor_properties_strength": 1.0 } } ] } ] },
    { "id": 5, "name": "anim-sat", "solid": true, "origin": "24 18 0", "size": "8 8", "color": "0.8 0.2 0.2", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/saturation/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_saturation": {
        "value": 0.0,
        "animation": { "options": { "fps": 10, "length": 10, "mode": "single" },
          "c0": [ { "frame": 0, "value": 0.0, "front": { "enabled": false } }, { "frame": 10, "value": 1.0, "back": { "enabled": false } } ] } } } } ] } ] },
    { "id": 6, "name": "script-hue", "solid": true, "origin": "40 18 0", "size": "8 8", "color": "1 0 0", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/hue/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_hue": {
        "value": 0.0, "script": "export function update(value) { return engine.runtime * 120.0; }" } } } ] } ] },
    { "id": 7, "name": "hue-yellow", "solid": true, "origin": "56 18 0", "size": "8 8", "color": "1 1 0", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/hue/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_hue": 120.0 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic color effects fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote color effects fixture in " + $OutDir)
