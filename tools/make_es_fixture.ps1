# Generates the synthetic M3.3j fixture (loose project files): SceneScript ES library subset
# (array methods, string methods, JSON.stringify/parse).
#   arrays  @ world (10,18): push(4,5), pop->5, map(x=>x*2)[0]=2, filter(x>2)->[3,4],
#            forEach sum=1+3+5+7=16, reverse->[4,3,2,1], indexOf(4)=0, join('-')='3-4',
#            slice(1,3)[1]=30 -> color [16/30, 5/10, 4/10+0.1] = (136,128,128)
#   strings @ world (30,18): split(' '), toUpperCase, substring(0,6)='ENGINE', indexOf('Engine')=10,
#            replace, startsWith/endsWith, trim, split('') -> (128,204,76)
#   json    @ world (50,18): JSON.stringify(object) -> JSON.parse -> stringify round trip ->
#            [x,y,z] = (102,153,51)
# Output: tests/fixtures/we-es/
# Usage:  pwsh -File tools/make_es_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-es"
}
$arraysScript = @'
'use strict';
let sum = 0;
export function init() {
  const arr = [1, 2, 3];
  arr.push(4, 5);
  const popped = arr.pop();
  const mapped = arr.map(x => x * 2);
  const filtered = arr.filter(x => x > 2);
  sum = 0;
  arr.forEach((x, i) => { sum += x + i; });
  arr.reverse();
  const idx = arr.indexOf(4);
  const joined = filtered.join('-');
  const part = [10, 20, 30, 40].slice(1, 3);
  shared.es = { sum: sum, popped: popped, mapped: mapped[0], last: arr[0], idx: idx, joined: joined, part: part[1] };
}
export function update(value) {
  const e = shared.es || {};
  return [(e.sum || 0) / 30, (e.popped || 0) / 10, (e.last || 0) / 10 + 0.1];
}
'@
$stringsScript = @'
'use strict';
export function update(value) {
  const s = 'Wallpaper Engine';
  const parts = s.split(' ');
  const up = parts[1].toUpperCase();
  const sub = up.substring(0, 6);
  const idx = s.indexOf('Engine');
  const rep = s.replace('Wallpaper', 'frame');
  const st = parts[0].startsWith('Wall');
  const en = s.endsWith('ine');
  const trimmed = '  hi  '.trim();
  const chars = 'abc'.split('');
  const repOk = rep === 'frame Engine' ? 0 : 0.2;
  return [idx / 20, st && en ? 0.8 : 0.1, (chars.length + (trimmed === 'hi' ? 0 : 5)) / 10 + (sub === 'ENGINE' ? 0 : 0.4) - repOk];
}
'@
$jsonScript = @'
'use strict';
export function update(value) {
  const txt = JSON.stringify({ x: 0.4, y: 0.6, z: 0.2, tags: ['a', 'b'], ok: true });
  const parsed = JSON.parse(txt);
  const txt2 = JSON.stringify(parsed);
  return [parsed.x, parsed.y, parsed.ok && parsed.tags.length === 2 && txt === txt2 ? parsed.z : 0];
}
'@
$as = ConvertTo-Json $arraysScript -Compress
$ss = ConvertTo-Json $stringsScript -Compress
$js = ConvertTo-Json $jsonScript -Compress
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "arrays", "solid": true, "origin": "10 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $as } },
    { "id": 2, "name": "strings", "solid": true, "origin": "30 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $ss } },
    { "id": 3, "name": "json", "solid": true, "origin": "50 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $js } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript ES library fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-File "project.json" $projectJson
Write-File "scene.json" $scene
Write-Output ("wrote ES library fixture in " + $OutDir)
