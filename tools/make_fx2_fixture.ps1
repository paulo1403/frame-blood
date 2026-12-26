# Generates the synthetic M3.2u fixture (loose project files): native stock Invert,
# Vibrance and Levels effects on solid layers, plus a SceneScript-driven invert amount
# and a vibrance timeline.
#   invert      @ (8,26)  color .2 .4 .8 + amount 1               -> (.8,.6,.2) = (204,153,51)
#   vibrance    @ (24,26) color .6 .4 .4 + vibrance .5            -> luma .4598, sat .2, k 1.4 -> (167,96,96)
#   levels      @ (40,26) color .5 .3 .9 + black .2 white .8      -> (0.5,1/6,clamp>1) = (128,43,255)
#   script-inv  @ (56,26) color .2 .4 .8 + invert amount script runtime -> (51,102,204) at t=0,
#                          gray (128,128,128) at t=0.5, (204,153,51) at t=1
#   anim-vib    @ (8,18)  color .6 .4 .4 + vibrance timeline 0->0.5 (1 s) -> (153,102,102) at t=0,
#                          (167,96,96) at t=1
#
# Output: tests/fixtures/we-fx2/
# Usage:  pwsh -File tools/make_fx2_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-fx2"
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
    { "id": 1, "name": "invert", "solid": true, "origin": "8 26 0", "size": "8 8", "color": "0.2 0.4 0.8", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/invert/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_amount": 1.0 } } ] } ] },
    { "id": 2, "name": "vibrance", "solid": true, "origin": "24 26 0", "size": "8 8", "color": "0.6 0.4 0.4", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/vibrance/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_vibrance": 0.5 } } ] } ] },
    { "id": 3, "name": "levels", "solid": true, "origin": "40 26 0", "size": "8 8", "color": "0.5 0.3 0.9", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/levels/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_black": 0.2, "ui_editor_properties_white": 0.8 } } ] } ] },
    { "id": 4, "name": "script-inv", "solid": true, "origin": "56 26 0", "size": "8 8", "color": "0.2 0.4 0.8", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/invert/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_amount": {
        "value": 1.0, "script": "export function update(value) { return engine.runtime; }" } } } ] } ] },
    { "id": 5, "name": "anim-vib", "solid": true, "origin": "8 18 0", "size": "8 8", "color": "0.6 0.4 0.4", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/vibrance/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_vibrance": {
        "value": 0.0,
        "animation": { "options": { "fps": 10, "length": 10, "mode": "single" },
          "c0": [ { "frame": 0, "value": 0.0, "front": { "enabled": false } }, { "frame": 10, "value": 0.5, "back": { "enabled": false } } ] } } } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic invert/vibrance/levels fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote invert/vibrance/levels fixture in " + $OutDir)
