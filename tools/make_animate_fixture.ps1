# Generates the synthetic M3.3i fixture (loose project files): SceneScript engine.animate.
#   fade  @ world (12,18) 8x8 color 0.8 0.6 0.4: alpha script init() animates alpha 0 -> 1
#         over 1 s; update returns value.
#   slide @ world (40,10)->(56,10) 6x6 color 0.2 0.8 0.3: origin script init() animates
#         origin new Vec2(40,10) -> new Vec2(56,10) over 1 s EASING_EASE_IN_OUT; onComplete
#         increments shared.animDone.
#   blink @ world (12,28) 4x4 color 0.9 0.2 0.2: alpha script init() starts 1->0 over 1 s
#         then calls the returned stop() handle; onCancelled sets shared.cancelled = 1.
#   flag  @ world (56,30) 4x4 color script: [shared.animDone||0, (shared.cancelled||0)*0.6, 0.2]
# Output: tests/fixtures/we-animate/
# Usage:  pwsh -File tools/make_animate_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-animate"
}
$fadeAlpha = @'
'use strict';
export function init() {
  engine.animate(thisLayer, 'alpha', 0.0, 1.0, { seconds: 1.0 });
}
export function update(value) {
  return value;
}
'@
$slideOrigin = @'
'use strict';
export function init() {
  engine.animate(thisLayer, 'origin', new Vec2(40, 10), new Vec2(56, 10), {
    seconds: 1.0,
    easing: IEngineAnimationOptions.EASING_EASE_IN_OUT,
    onComplete: () => { shared.animDone = (shared.animDone || 0) + 1; }
  });
}
export function update(value) {
  return value;
}
'@
$blinkAlpha = @'
'use strict';
export function init() {
  const stop = engine.animate(thisLayer, 'alpha', 1.0, 0.0, {
    seconds: 1.0,
    onCancelled: () => { shared.cancelled = 1; }
  });
  stop();
}
export function update(value) {
  return value;
}
'@
$flagColor = @'
'use strict';
export function update(value) {
  return [shared.animDone || 0, (shared.cancelled || 0) * 0.6, 0.2];
}
'@
$fa = ConvertTo-Json $fadeAlpha -Compress
$so = ConvertTo-Json $slideOrigin -Compress
$ba = ConvertTo-Json $blinkAlpha -Compress
$fc = ConvertTo-Json $flagColor -Compress
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "fade", "solid": true, "origin": "12 18 0", "size": "8 8", "color": "0.8 0.6 0.4", "visible": true,
      "alpha": { "value": 1.0, "script": $fa } },
    { "id": 2, "name": "slide", "solid": true, "size": "6 6", "color": "0.2 0.8 0.3", "alpha": 1.0, "visible": true,
      "origin": { "value": "40 10 0", "script": $so } },
    { "id": 3, "name": "blink", "solid": true, "origin": "12 28 0", "size": "4 4", "color": "0.9 0.2 0.2", "visible": true,
      "alpha": { "value": 1.0, "script": $ba } },
    { "id": 4, "name": "flag", "solid": true, "origin": "56 30 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $fc } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic engine.animate fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-File "project.json" $projectJson
Write-File "scene.json" $scene
Write-Output ("wrote animate fixture in " + $OutDir)
