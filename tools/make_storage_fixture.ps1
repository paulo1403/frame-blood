# Generates the synthetic M3.3f fixture (loose project files): SceneScript shared object +
# localStorage (persistent JSON storage with screen/global locations, delete/clear, size limits).
#   writer @ world (16,18) 4x4: color script
#     init(): count = localStorage.get('count') || 0; shared.speed = 2; shared.base = 10;
#             exercises set/get/delete/clear + LOCATION_GLOBAL against the isolated 'g'/'x'/'temp'
#             keys and stores tool = number of passed checks (expected 8) -> blue = 0.2+t/100;
#     cursorClick(event): count += 1; localStorage.set('count', count); shared.clicks += 1;
#     update: [count/10, (shared.clicks||0)/10, 0.2+tool/100]
#   reader @ world (40,18) 4x4: update: [shared.base/10, (shared.clicks||0)/10, 0.2+shared.speed/100]
# Output: tests/fixtures/we-storage/
# Usage:  pwsh -File tools/make_storage_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-storage"
}
$writerScript = @'
let count = 0;
let tool = 0;
function init() {
  count = localStorage.get('count') || 0;
  shared.speed = 2;
  shared.base = 10;
  const hadT = localStorage.get('temp');
  localStorage.set('temp', 3);
  const gotT = localStorage.get('temp');
  const delT = localStorage.delete('temp');
  const goneT = localStorage.get('temp');
  localStorage.set('x', 1, localStorage.LOCATION_GLOBAL);
  const cleared = localStorage.clear(localStorage.LOCATION_GLOBAL);
  const cx = localStorage.get('x', localStorage.LOCATION_GLOBAL);
  localStorage.set('g', 7, localStorage.LOCATION_GLOBAL);
  const gv = localStorage.get('g', localStorage.LOCATION_GLOBAL);
  const sv = localStorage.get('g');
  tool = (hadT === undefined ? 1 : 0) + (gotT === 3 ? 1 : 0) + (delT === true ? 1 : 0) + (goneT === undefined ? 1 : 0) + (cleared === true ? 1 : 0) + (cx === undefined ? 1 : 0) + (gv === 7 ? 1 : 0) + (sv === undefined ? 1 : 0);
}
export function cursorClick(event) {
  count += 1;
  localStorage.set('count', count);
  shared.clicks = (shared.clicks || 0) + 1;
}
export function update(value) {
  return [count / 10, (shared.clicks || 0) / 10, 0.2 + tool / 100];
}
'@
$readerScript = @'
export function update(value) {
  return [shared.base / 10, (shared.clicks || 0) / 10, 0.2 + shared.speed / 100];
}
'@
$ws = ConvertTo-Json $writerScript -Compress
$rs = ConvertTo-Json $readerScript -Compress
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "writer", "solid": true, "origin": "16 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $ws } },
    { "id": 2, "name": "reader", "solid": true, "origin": "40 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $rs } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript shared/localStorage fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-Output ("wrote storage fixture in " + $OutDir)
