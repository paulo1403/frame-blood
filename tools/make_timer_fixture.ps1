# Generates the synthetic M3.3d fixture (loose project files): SceneScript timers and
# closures (arrow functions, function expressions, cancel handle).
#   pulse @ world (16,18) 4x4: color script schedules in init():
#     setTimeout(() => acc += 1, 50)             (expression-bodied arrow)
#     setInterval(() => { acc += 10; ticks += 1; }, 250)
#     setTimeout(function() { acc += 100; }, 500) (function expression)
#     const stop = setTimeout(() => { cancelled = 500; }, 100); stop();  (cancelled)
#   update() returns [acc/200, ticks/10, 0.2 + cancelled/1000].
# Output: tests/fixtures/we-timer/
# Usage:  pwsh -File tools/make_timer_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-timer"
}
$colorScript = @'
let acc = 0;
let ticks = 0;
let cancelled = 0;
function init() {
  engine.setTimeout(() => acc += 1, 50);
  engine.setInterval(() => { acc += 10; ticks += 1; }, 250);
  engine.setTimeout(function() { acc += 100; }, 500);
  const stop = engine.setTimeout(() => { cancelled = 500; }, 100);
  stop();
}
export function update(value) {
  return [acc / 200, ticks / 10, 0.2 + cancelled / 1000];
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
    { "id": 1, "name": "pulse", "solid": true, "origin": "16 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $cs } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript timer fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote timer fixture in " + $OutDir)
