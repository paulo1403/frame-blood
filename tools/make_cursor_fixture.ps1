# Generates the synthetic M3.3d fixture (loose project files): SceneScript cursor events
# (cursorDown / cursorUp / cursorClick) with layer hit-testing, topmost selection and the
# CursorEvent argument (localPosition).
#   box   @ world (20,24) size 8x4 (x 16..24, y 22..26): color script
#           cursorDown: events += 1, lastLocalX = event.localPosition.x
#           cursorUp:   events += 10
#           cursorClick: events += 100, clicks += 1, lastLocalX = event.localPosition.x
#           update: [events/200, clicks/10, lastLocalX/8]
#   pad   @ world (44,12) size 8x4: plain white image layer (no script)
#   cover @ world (22,24) size 4x4 (x 20..24, y 22..26, drawn on top of box's right half):
#           cursorClick: hits += 1; update: [0, hits/10, 0]
# Output: tests/fixtures/we-cursor/
# Usage:  pwsh -File tools/make_cursor_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-cursor"
}
function U32([uint32]$v) { return [BitConverter]::GetBytes($v) }
function Magic9([string]$m) {
    $b = New-Object byte[] 9
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes($m), $b, 8)
    return $b
}
function Put([System.IO.MemoryStream]$ms, [byte[]]$bytes) { $ms.Write($bytes, 0, $bytes.Length) }
$utf8 = New-Object System.Text.UTF8Encoding($false)

# dot.tex: 2x2 opaque white RGBA8888, TEXB0001.
$ms = New-Object System.IO.MemoryStream
Put $ms (Magic9 "TEXV0005"); Put $ms (Magic9 "TEXI0001")
Put $ms (U32 0); Put $ms (U32 0)
Put $ms (U32 2); Put $ms (U32 2); Put $ms (U32 2); Put $ms (U32 2); Put $ms (U32 0)
Put $ms (Magic9 "TEXB0001")
Put $ms (U32 1); Put $ms (U32 1); Put $ms (U32 2); Put $ms (U32 2)
$raw = New-Object byte[] 16
for ($i = 0; $i -lt 4; $i++) { $raw[$i * 4 + 0] = 255; $raw[$i * 4 + 1] = 255; $raw[$i * 4 + 2] = 255; $raw[$i * 4 + 3] = 255 }
Put $ms (U32 $raw.Length); Put $ms $raw
$dotTex = $ms.ToArray()

$boxScript = @'
let events = 0;
let clicks = 0;
let lastLocalX = 0;
export function cursorDown(event) {
  events += 1;
  lastLocalX = event.localPosition.x;
}
export function cursorUp(event) {
  events += 10;
}
export function cursorClick(event) {
  events += 100;
  clicks += 1;
  lastLocalX = event.localPosition.x;
}
export function update(value) {
  return [events / 200, clicks / 10, lastLocalX / 8];
}
'@
$coverScript = @'
let hits = 0;
export function cursorClick(event) {
  hits += 1;
}
export function update(value) {
  return [0, hits / 10, 0];
}
'@
$hoverScript = @'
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
  return [enter / 10, leave / 10, moves / 20];
}
'@
$bs = ConvertTo-Json $boxScript -Compress
$cvs = ConvertTo-Json $coverScript -Compress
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
    { "id": 1, "name": "box", "image": "models/dot.json", "size": "8 4", "alpha": 1.0, "visible": true,
      "origin": "20 24 0",
      "color": { "value": "1 1 1", "script": $bs } },
    { "id": 2, "name": "pad", "image": "models/dot.json", "size": "8 4", "alpha": 1.0, "visible": true,
      "origin": "44 12 0", "color": "1 1 1" },
    { "id": 3, "name": "cover", "image": "models/dot.json", "size": "4 4", "alpha": 1.0, "visible": true,
      "origin": "22 24 0",
      "color": { "value": "1 1 1", "script": $cvs } },
    { "id": 4, "name": "hover", "image": "models/dot.json", "size": "8 4", "alpha": 1.0, "visible": true,
      "origin": "52 28 0",
      "color": { "value": "1 1 1", "script": $hvs } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript cursor-event fixture" }'
$model = '{ "material": "materials/dot.json", "autosize": false, "width": 2, "height": 2 }'
$mat = '{ "passes": [ { "blending": "normal", "shader": "genericimage2", "textures": ["materials/dot.tex"], "combos": {}, "constantshadervalues": {} } ] }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-File "models/dot.json" ($utf8.GetBytes($model))
Write-File "materials/dot.json" ($utf8.GetBytes($mat))
Write-File "materials/dot.tex" $dotTex
Write-Output ("wrote cursor fixture in " + $OutDir)
