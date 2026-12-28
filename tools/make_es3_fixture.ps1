# Generates the synthetic M3.35 fixture (loose project files): SceneScript runtime APIs + diagnostics.
# Layers (64x36 ortho, clear 0.1 0.2 0.3, 4x4 solid squares; world y=9 -> pixel y=27, y=18 -> 18, y=27 -> 9):
#   transform @ (10, 9):  base scale (1,2), angles z=0.5; origin/alpha/color scripts read
#                         thisLayer.getTransform() translation/rotation/scale -> R56 G112 B117
#   writes    @ (30, 9):  no-return visible script writes thisLayer.alpha=0.5 and
#                         thisLayer.color=[0.2,0.6,0.8] -> R38 G102 B140
#   chain     @ (50, 9):  origin script writes thisLayer.alpha=0.5, shared.es3chain=0.4 and
#                         returns origin [51,9,0]; alpha script reads value (0.5), getTransform
#                         translation.x (51) and shared -> alpha 0.6, colour R148 G66 B138 at (51,27);
#                         (48,27) stays clear background (26,51,77)
#   canvas    @ (10,18):  colour from engine.canvasSize (64x36 -> [0.5,0.75]) and shared.es3canvas
#                         set by the top-level scene script from engine.canvasSize -> R128 G191 B159
#   animate   @ (30,18):  origin script calls engine.animate(origin -> [38,18], scale -> [2,2], 1s);
#                         t=0: 4x4 at (30,18) R51 G230 B102, (34,18)/(38,18) bg;
#                         t=1.0: 8x8 at (38,18) -> (34,18)/(38,18) R51 G230 B102, (30,18) bg
#   parent    @ (50,27):  id=6, scale (2,1), colour 0.4 -> pixel (50,9) R102 G102 B102
#   child     @ parent 6: local origin (0,-9) -> world (50,18); colour script reads
#                         getParent() origin/scale and own getTransform translation.y -> R128 G64 B64
#   hide      @ (10,27):  visible script writes thisLayer.visible=false (no return) -> hidden, bg
#   noparent  @ (30,27):  colour script checks getParent() is undefined -> R26 G230 B77
# Expected values derived with an independent node oracle (calc_es3.js).
# Output: tests/fixtures/we-es3/
# Usage:  pwsh -File tools/make_es3_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-es3"
}
$transformColor = @'
'use strict';
export function update(value) {
  const t = thisLayer.getTransform();
  return [t.translation.x / 40, t.scale.y * 0.25, t.rotation.z];
}
'@
$transformAlpha = @'
'use strict';
export function update(value) {
  const t = thisLayer.getTransform();
  return t.scale.x * 0.8;
}
'@
$transformOrigin = @'
'use strict';
export function update(value) {
  const t = thisLayer.getTransform();
  return [t.translation.x, t.translation.y, 0];
}
'@
$writesScript = @'
'use strict';
export function update(value) {
  thisLayer.alpha = 0.5;
  thisLayer.color = [0.2, 0.6, 0.8];
}
'@
$chainOrigin = @'
'use strict';
export function update(value) {
  thisLayer.alpha = 0.5;
  shared.es3chain = 0.4;
  return [51, 9, 0];
}
'@
$chainAlpha = @'
'use strict';
export function update(value) {
  const t = thisLayer.getTransform();
  return value * 0.8 + (t.translation.x - 50) * 0.1 + shared.es3chain * 0.25;
}
'@
$canvasColor = @'
'use strict';
export function update(value) {
  const cs = engine.canvasSize;
  const s = shared.es3canvas || 0;
  return [cs.x / 128, cs.y / 48, s / 40];
}
'@
$sceneScript = @'
'use strict';
shared.es3canvas = engine.canvasSize.x * 0.25 + engine.canvasSize.y * 0.25;
'@
$animOrigin = @'
'use strict';
export function update(value) {
  if (!shared.es3anim) {
    shared.es3anim = true;
    engine.animate(thisLayer, "origin", [38, 18, 0], { seconds: 1.0 });
    engine.animate(thisLayer, "scale", [2, 2, 1], { seconds: 1.0 });
  }
  return value;
}
'@
$childColor = @'
'use strict';
export function update(value) {
  const p = thisLayer.getParent();
  if (!p) return [1, 0, 0];
  const t = thisLayer.getTransform();
  return [p.origin.x / 100, p.origin.y / 108, (p.scale.x + t.translation.y / 9) * 0.25];
}
'@
$hideVisible = @'
'use strict';
export function update(value) {
  thisLayer.visible = false;
}
'@
$noparentColor = @'
'use strict';
export function update(value) {
  const p = thisLayer.getParent();
  return p ? [1, 0, 0] : [0.1, 0.9, 0.3];
}
'@
$jtc = ConvertTo-Json $transformColor -Compress
$jta = ConvertTo-Json $transformAlpha -Compress
$jto = ConvertTo-Json $transformOrigin -Compress
$jw = ConvertTo-Json $writesScript -Compress
$jco = ConvertTo-Json $chainOrigin -Compress
$jca = ConvertTo-Json $chainAlpha -Compress
$jcc = ConvertTo-Json $canvasColor -Compress
$jss = ConvertTo-Json $sceneScript -Compress
$jan = ConvertTo-Json $animOrigin -Compress
$jch = ConvertTo-Json $childColor -Compress
$jh = ConvertTo-Json $hideVisible -Compress
$jnp = ConvertTo-Json $noparentColor -Compress
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "scripts": [
    { "script": $jss }
  ],
  "objects": [
    { "id": 1, "name": "transform", "solid": true, "size": "4 4", "scale": "1 2", "angles": "0 0 0.5", "visible": true,
      "color": { "value": "1 1 1", "script": $jtc },
      "alpha": { "value": 1.0, "script": $jta },
      "origin": { "value": "10 9 0", "script": $jto } },
    { "id": 2, "name": "writes", "solid": true, "origin": "30 9 0", "size": "4 4", "alpha": 1.0,
      "color": "1 0 0",
      "visible": { "value": true, "script": $jw } },
    { "id": 3, "name": "chain", "solid": true, "size": "4 4", "visible": true,
      "color": "0.9 0.3 0.7",
      "origin": { "value": "50 9 0", "script": $jco },
      "alpha": { "value": 1.0, "script": $jca } },
    { "id": 4, "name": "canvas", "solid": true, "origin": "10 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $jcc } },
    { "id": 5, "name": "animate", "solid": true, "size": "4 4", "alpha": 1.0, "visible": true,
      "color": "0.2 0.9 0.4",
      "origin": { "value": "30 18 0", "script": $jan } },
    { "id": 6, "name": "parent", "solid": true, "origin": "50 27 0", "size": "4 4", "scale": "2 1", "alpha": 1.0, "visible": true,
      "color": "0.4 0.4 0.4" },
    { "id": 7, "name": "child", "parent": 6, "solid": true, "origin": "0 -9 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $jch } },
    { "id": 8, "name": "hide", "solid": true, "origin": "10 27 0", "size": "4 4", "alpha": 1.0,
      "color": "0.1 0.9 0.5",
      "visible": { "value": true, "script": $jh } },
    { "id": 9, "name": "noparent", "solid": true, "origin": "30 27 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $jnp } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript runtime API fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-File "project.json" $projectJson
Write-File "scene.json" $scene
Write-Output ("wrote SceneScript runtime API fixture in " + $OutDir)
