# Generates the synthetic M3.3g fixture (loose project files): ES module imports in SceneScript
# (import * as X from 'WEMath'/'WEColor'/'WEVector'), module functions/constants and top-level
# `export let __workshopId`.
#   math  @ world (10,18): WEMath.smoothStep(0,10,2.5)=0.15625, mix(0.2,0.8,0.25)=0.35,
#          deg2rad/rad2deg round trip *0.4 + *0.2 = 0.6  -> (40, 89, 153)
#   color @ world (30,18): normalizeColor([255,102,0]) -> rgb2hsv -> hsv2rgb round trip [1,0.4,0];
#          blue = hue*3 = 0.2 -> (255, 102, 51)
#   wrap  @ world (50,18): hsv2rgb([-0.25,1,1]) wraps to [0.5,0,1]; expandColor([0.2,0.4,0.6])[2]=153
#          -> [0.5*0.4, 1*0.8, 153/255*0.9] = (51, 204, 138)
#   vec   @ world (40,14): angleVector2(60)=[0.5,0.866], vectorAngle2 -> 60
#          -> (64, 110, 51)
# Output: tests/fixtures/we-modules/
# Usage:  pwsh -File tools/make_modules_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-modules"
}
$mathScript = @'
'use strict';
import * as WEMath from 'WEMath';
export let __workshopId = '1234567890';
export function update(value) {
  const step = WEMath.smoothStep(0, 10, 2.5);
  const mixed = WEMath.mix(0.2, 0.8, 0.25);
  const deg = WEMath.deg2rad * 180 / Math.PI * 0.4 + WEMath.rad2deg * Math.PI / 180 * 0.2;
  return [step, mixed, deg];
}
'@
$colorScript = @'
'use strict';
import * as WEColor from 'WEColor';
export function update(value) {
  const norm = WEColor.normalizeColor([255, 102, 0]);
  const hsv = WEColor.rgb2hsv(norm);
  const back = WEColor.hsv2rgb(hsv);
  return [back[0], back[1], hsv[0] * 3];
}
'@
$wrapScript = @'
'use strict';
import * as WEColor from 'WEColor';
export function update(value) {
  const back = WEColor.hsv2rgb([-0.25, 1.0, 1.0]);
  const exp = WEColor.expandColor([0.2, 0.4, 0.6]);
  return [back[0] * 0.4, back[2] * 0.8, exp[2] / 255 * 0.9];
}
'@
$vecScript = @'
'use strict';
import * as WEVector from 'WEVector';
export function update(value) {
  const d = WEVector.angleVector2(60);
  const ang = WEVector.vectorAngle2(d);
  return [d[0] * 0.5, d[1] * 0.5, ang / 300];
}
'@
$ms = ConvertTo-Json $mathScript -Compress
$cs = ConvertTo-Json $colorScript -Compress
$ws = ConvertTo-Json $wrapScript -Compress
$vs = ConvertTo-Json $vecScript -Compress
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "math", "solid": true, "origin": "10 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $ms } },
    { "id": 2, "name": "color", "solid": true, "origin": "30 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $cs } },
    { "id": 3, "name": "wrap", "solid": true, "origin": "50 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $ws } },
    { "id": 4, "name": "vec", "solid": true, "origin": "40 14 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $vs } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript modules fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote modules fixture in " + $OutDir)
