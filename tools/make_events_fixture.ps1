# Generates the synthetic M3.3c fixture (loose project files): SceneScript lifecycle events
# (top-level module state, init(), applyUserProperties(props)) + console.log.
#   banner @ world (20,18) 4x4: color script keeps persistent module variables
#     frames / accent / speed: top-level declares, init() seeds frames=100 and reads
#     engine.userProperties.speed (2), applyUserProperties checks hasOwnProperty and copies
#     flag (true) into accent + speed; update() adds speed to frames every call and returns
#     [1, frames/200, 0.2] while accent is true. Pixel (20,18) => R255, G~130 (0.51), B~51.
# Output: tests/fixtures/we-events/
# Usage:  pwsh -File tools/make_events_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-events"
}
$colorScript = @'
'use strict';
let frames = 0;
let accent = false;
let speed = 0;
function init() {
  frames = 100;
  speed = engine.userProperties.speed;
}
function applyUserProperties(changedUserProperties) {
  if (changedUserProperties.hasOwnProperty('flag')) {
    accent = changedUserProperties.flag;
  }
  if (changedUserProperties.hasOwnProperty('speed')) {
    speed = changedUserProperties.speed;
  }
  if (changedUserProperties.hasOwnProperty('missing')) {
    frames = -9999;
  }
  console.log('applied', accent, speed);
}
function update(value) {
  frames = frames + speed;
  if (accent) {
    return [1, frames / 200, 0.2];
  }
  return [0, 0, 0];
}
'@
$cs = ConvertTo-Json $colorScript -Compress
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "banner", "solid": true, "size": "4 4", "alpha": 1.0, "visible": true,
      "origin": "20 18 0",
      "color": { "value": "1 1 1", "script": $cs } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript events fixture", "general": { "properties": { "speed": { "value": 2 }, "flag": { "value": true } } } }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote events fixture in " + $OutDir)
