# Generates the synthetic M3.42 fixture (loose project files): SceneScript closure environments by reference.
# Layers (64x36 ortho, clear 0.1 0.2 0.3, 4x4 solid squares; world y=9 -> pixel y=27, y=18 -> 18, y=27 -> 9):
#   foreach @ (10, 9): local sum + array pushed from forEach/map callbacks -> R128 G179 B153
#   timer   @ (30, 9): factory-local hits incremented by a 500 ms setTimeout callback; getter closure sampled
#                      at t=0 (hits=0) -> R0 G64 B128 and t=1.0 (hits=1) -> R64 G64 B128
#   repl    @ (50, 9): regex replace function replacement mutates captured total/count -> R153 G204 B77
#   animate @ (10,18): init() local done flag shared by a getter closure stored in shared.es5animGet and by
#                      engine.animate(alpha 1->1, 0.5 s).onComplete (done=1); fixed colour R64 G128 B191
#   animflag@ (30,18): another layer displays shared.es5animGet(): t=0 -> R51 G51 B102, t=1.0 -> R51 G204 B102
#   nested  @ (50,18): nested function declaration reads/mutates outer local after outer changed it -> R38 G64 B64
#   later   @ (10,27): closures created before later outer assignment see it; mutation visible outside -> R26 G89 B128
#   pusharr @ (30,27): push on array captured from update() in callback survives -> R102 G153 B102
#   (50,27) empty -> clear background R26 G51 B77 at t=0 and t=1.0
# Expected values derived with an independent node oracle (calc_es5.js).
# Output: tests/fixtures/we-es5/
# Usage:  pwsh -File tools/make_es5_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-es5"
}
$foreachColor = @'
'use strict';
export function update(value) {
  let sum = 0;
  const seen = [];
  [10, 20, 30, 40].forEach(function(x) {
    sum += x;
    seen.push(x / 10);
  });
  const mapped = [1, 2, 3].map((x) => {
    seen.push(x);
    return x * 2;
  });
  return [sum / 200, seen.length / 10, mapped[2] / 10];
}
'@
$timerColor = @'
'use strict';
let readHits;
function startTimer() {
  let hits = 0;
  engine.setTimeout(function() { hits += 1; }, 500);
  readHits = function() { return hits; };
}
startTimer();
export function update(value) {
  return [readHits() / 4, 0.25, 0.5];
}
'@
$replColor = @'
'use strict';
export function update(value) {
  let total = 0;
  let count = 0;
  const out = "a1 b2 c3".replace(/(\d)/g, function(m) {
    total += Number(m);
    count += 1;
    return m;
  });
  return [total / 10, out.length / 10, count / 10];
}
'@
$animateColor = @'
'use strict';
export function init() {
  let done = 0;
  shared.es5animGet = function() { return done; };
  engine.animate(thisLayer, "alpha", 1.0, 1.0, {
    seconds: 0.5,
    onComplete: function() {
      done = 1;
    }
  });
}
export function update(value) {
  return [0.25, 0.5, 0.75];
}
'@
$animFlagColor = @'
'use strict';
export function update(value) {
  const g = shared.es5animGet;
  const flag = g ? (g() ? 1 : 0) : 0;
  return [0.2, 0.2 + flag * 0.6, 0.4];
}
'@
$nestedColor = @'
'use strict';
function outer() {
  let v = 1;
  function bump() {
    v += 10;
    return v;
  }
  v = 5;
  const a = bump();
  const b = bump();
  return [a / 100, b / 100, v / 100];
}
export function update(value) {
  return outer();
}
'@
$laterColor = @'
'use strict';
export function update(value) {
  let x = 2;
  const read = function() { return x; };
  const add = function(d) { x += d; };
  const before = read();
  x = 7;
  const after = read();
  add(3);
  return [before / 20, after / 20, x / 20];
}
'@
$pushArrColor = @'
'use strict';
export function update(value) {
  let items = [];
  [1, 2, 3].forEach(function(n) {
    items.push(n * 2);
  });
  items.push(8);
  return [items.length / 10, items[2] / 10, items[3] / 20];
}
'@
$j1 = ConvertTo-Json $foreachColor -Compress
$j2 = ConvertTo-Json $timerColor -Compress
$j3 = ConvertTo-Json $replColor -Compress
$j4 = ConvertTo-Json $animateColor -Compress
$j5 = ConvertTo-Json $animFlagColor -Compress
$j6 = ConvertTo-Json $nestedColor -Compress
$j7 = ConvertTo-Json $laterColor -Compress
$j8 = ConvertTo-Json $pushArrColor -Compress
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "foreach", "solid": true, "origin": "10 9 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j1 } },
    { "id": 2, "name": "timer", "solid": true, "origin": "30 9 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j2 } },
    { "id": 3, "name": "repl", "solid": true, "origin": "50 9 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j3 } },
    { "id": 4, "name": "animate", "solid": true, "origin": "10 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j4 } },
    { "id": 5, "name": "animflag", "solid": true, "origin": "30 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j5 } },
    { "id": 6, "name": "nested", "solid": true, "origin": "50 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j6 } },
    { "id": 7, "name": "later", "solid": true, "origin": "10 27 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j7 } },
    { "id": 8, "name": "pusharr", "solid": true, "origin": "30 27 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j8 } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript closure environment fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-File "project.json" $projectJson
Write-File "scene.json" $scene
Write-Output ("wrote SceneScript closure fixture in " + $OutDir)
