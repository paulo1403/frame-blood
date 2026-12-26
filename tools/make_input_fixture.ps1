# Generates the synthetic M3.3b fixture (loose project files): native SceneScript cursor
# input (input.cursorScreenPosition / input.cursorWorldPosition / input.cursorLeftDown)
# and engine.screenResolution.
#   follower red  @ origin (10,10): follows input.cursorWorldPosition while the left button
#                   is held (mutates value.x / value.y like the WE reference example)
#   screen   green @ origin (6,31): tracks input.cursorScreenPosition scaled by
#                   thisScene.width/height and engine.screenResolution, offset (+6,-5)
# Output: tests/fixtures/we-input/
# Usage:  pwsh -File tools/make_input_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-input"
}
$followScript = @'
export function update(value) {
  if (input.cursorLeftDown) {
    value.x = input.cursorWorldPosition.x;
    value.y = input.cursorWorldPosition.y;
  }
  return value;
}
'@
$screenScript = @'
export function update(value) {
  value.x = input.cursorScreenPosition.x * thisScene.width / engine.screenResolution.x + 6;
  value.y = thisScene.height - input.cursorScreenPosition.y * thisScene.height / engine.screenResolution.y - 5;
  return value;
}
'@
$fs = ConvertTo-Json $followScript -Compress
$ss = ConvertTo-Json $screenScript -Compress
$eventScript = @'
let x = 0;
let y = 0;
let clicks = 0;
function init() {
  x = engine.userProperties.px;
  y = engine.userProperties.py;
}
export function applyUserProperties(changedUserProperties) {
  if (changedUserProperties.hasOwnProperty('px')) {
    x = changedUserProperties.px;
  }
  if (changedUserProperties.hasOwnProperty('py')) {
    y = changedUserProperties.py;
  }
}
export function cursorDown(event) {
  clicks += 1;
}
export function cursorUp(event) {
  clicks += 10;
}
export function cursorClick(event) {
  clicks += 100;
  x = 52;
  y = 12;
}
export function update(value) {
  value.x = x;
  value.y = y;
  return value;
}
'@
$es = ConvertTo-Json $eventScript -Compress
$hoverScript = @'
import * as WEMath from 'WEMath';
let enter = 0;
let leave = 0;
let moves = 0;
export function cursorEnter(event) {
  enter += 1;
}
export function cursorLeave(event) {
  leave += 1;
}
export function cursorMove(event) {
  moves += 1;
}
export function update(value) {
  shared.enters = enter;
  const e = shared.enters || 0;
  const tint = { x: WEMath.mix(0, 1, e / 10), y: leave / 10, z: moves / 20 };
  const out = new Vec3(tint.x, tint.y, tint.z);
  return out;
}
'@
$hvs = ConvertTo-Json $hoverScript -Compress
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "follower", "solid": true, "size": "4 4", "color": "1 0 0", "alpha": 1.0, "visible": true,
      "origin": { "value": "10 10 0", "script": $fs } },
    { "id": 2, "name": "screen", "solid": true, "size": "4 4", "color": "0 1 0", "alpha": 1.0, "visible": true,
      "origin": { "value": "6 31 0", "script": $ss } },
    { "id": 3, "name": "events", "solid": true, "size": "4 4", "color": "0 0 1", "alpha": 1.0, "visible": true,
      "origin": { "value": "56 8 0", "script": $es } },
    { "id": 4, "name": "hover", "solid": true, "size": "4 4", "alpha": 1.0, "visible": true,
      "origin": "8 28 0",
      "color": { "value": "1 1 1", "script": $hvs } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript input fixture", "general": { "properties": { "px": { "value": 56 }, "py": { "value": 8 } } } }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote input fixture in " + $OutDir)
