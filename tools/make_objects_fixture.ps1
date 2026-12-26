# Generates the synthetic M3.3h fixture (loose project files): SceneScript plain objects,
# object literals, new Vec2/Vec3/Vec4, member read/write, reference semantics and object args
# to WEColor / object return values.
#   lit       @ world (10,18): {x,y,z} literal, new Vec3, Vec4(), out.x/.y/.z writes ->
#             (0.8*1*0.5, (0.4+0.5)*0.5, 0.5*0.2) = (0.4,0.45,0.1) -> ~(102,115,26)
#   matvec    @ world (30,18): WEColor.rgb2hsv(new Vec3(0.2,0.8,0.4)) -> hsv2rgb({x,y,z}) ->
#             return new Vec3(...) -> ~(51,204,102)
#   sharedobj @ world (50,18): bag={n:0}; bag.n+=2; copy=bag; copy.n+=3; count++ ->
#             first compose [0.5,0.5,0.1]=(128,128,26), second [0.5,0.5,0.2]=(128,128,51)
# Output: tests/fixtures/we-objects/
# Usage:  pwsh -File tools/make_objects_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-objects"
}
$litScript = @'
'use strict';
export function update(value) {
  const v = { x: 0.8, y: 0.4, z: 0.2 };
  const w = new Vec3(1.0, 0.5, 0.25);
  const c = Vec4(0.5, 0.5, 0.5, 1.0);
  const out = { x: 0, y: 0, z: 0 };
  out.x = v.x * w.x * c.x;
  out.y = (v.y + w.y) * 0.5;
  out.z = c.z * v.z;
  return out;
}
'@
$matvecScript = @'
'use strict';
import * as WEColor from 'WEColor';
export function update(value) {
  const hsv = WEColor.rgb2hsv(new Vec3(0.2, 0.8, 0.4));
  const back = WEColor.hsv2rgb({ x: hsv[0], y: hsv[1], z: hsv[2] });
  return new Vec3(back[0], back[1], back[2]);
}
'@
$sharedObjScript = @'
'use strict';
let count = 0;
export function update(value) {
  const bag = { n: 0, label: 'x' };
  bag.n = bag.n + 2;
  const copy = bag;
  copy.n = copy.n + 3;
  count = count + 1;
  return [bag.n / 10, copy.n / 10, count / 10];
}
'@
$ls = ConvertTo-Json $litScript -Compress
$ms = ConvertTo-Json $matvecScript -Compress
$ss = ConvertTo-Json $sharedObjScript -Compress
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "lit", "solid": true, "origin": "10 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $ls } },
    { "id": 2, "name": "matvec", "solid": true, "origin": "30 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $ms } },
    { "id": 3, "name": "sharedobj", "solid": true, "origin": "50 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $ss } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript objects fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-File "project.json" $projectJson
Write-File "scene.json" $scene
Write-Output ("wrote objects fixture in " + $OutDir)
