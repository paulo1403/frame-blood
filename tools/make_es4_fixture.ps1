# Generates the synthetic M3.40 fixture (loose project files): SceneScript regex literals + regex string methods.
# Layers (64x36 ortho, clear 0.1 0.2 0.3, 4x4 solid squares; world y=9 -> pixel y=27, y=18 -> 18, y=27 -> 9):
#   splitc @ (10, 9): "1, 2 , 3".split(/\s*,\s*/) -> [len/4, parts[1]/4, parts[2]/8] -> R191 G128 B96
#   replc  @ (30, 9): global replace /\s*=\s*/g -> ":" and capture replace "abc123" -> "$2-$1" -> R128 G128 B179
#   matc   @ (50, 9): /^[a-z]{2,3}\d+$/i.test("Abc42"), "zz-123-xy".match(/\d+/), negative test -> R255 G31 B0
#   div    @ (10,18): a /= b and a / b division operators (no regex) -> R48 G128 B64
#   exec   @ (30,18): re.exec(), str.search(/\d+/), function replacement with capture refs -> R196 G102 B191
#   multi  @ (50,18): multiline ^b$ /m, alternation, negated class, lazy <.*?> -> R128 G64 B191
#   esc    @ (10,27): escaped \/, \w+, x{2,3}, $& replacement -> R64 G128 B191
#   show   @ (30,27): visible script: regex properties (source/flags/global/ignoreCase) + split + /yes/i -> R230 G102 B51
#   hide   @ (50,27): visible script /^\d+$/.test("12a") false -> hidden, clear bg R26 G51 B77
# Expected values derived with an independent node oracle (calc_es4.js).
# Output: tests/fixtures/we-es4/
# Usage:  pwsh -File tools/make_es4_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-es4"
}
$splitColor = @'
'use strict';
export function update(value) {
  const parts = "1, 2 , 3".split(/\s*,\s*/);
  return [parts.length / 4, Number(parts[1]) / 4, Number(parts[2]) / 8];
}
'@
$replaceColor = @'
'use strict';
export function update(value) {
  const s = "a = 1; b = 2".replace(/\s*=\s*/g, ":");
  const r = "abc123".replace(/([a-z]+)(\d+)/, "$2-$1");
  return [s.split(";").length / 4, s.indexOf("b:2") >= 0 ? 0.5 : 0, r.length / 10];
}
'@
$matchColor = @'
'use strict';
export function update(value) {
  const ok = /^[a-z]{2,3}\d+$/i.test("Abc42");
  const m = "zz-123-xy".match(/\d+/);
  const no = /^[a-z]+$/.test("abc1");
  return [ok ? 1 : 0, m ? Number(m[0]) / 1000 : 0, no ? 1 : 0];
}
'@
$divColor = @'
'use strict';
export function update(value) {
  let a = 12;
  let b = 4;
  a /= b;
  const c = (a + 9) / 3;
  return [a / 16, b / 8, c / 16];
}
'@
$execColor = @'
'use strict';
export function update(value) {
  const re = /\d+/g;
  const ex = re.exec("xx 77 yy");
  const idx = "abc 42".search(/\d+/);
  const up = "a1 b2".replace(/([a-z])(\d)/g, function(m, l, d) { return d + l; });
  return [ex ? Number(ex[0]) / 100 : 0, idx / 10, up === "1a 2b" ? 0.75 : 0];
}
'@
$multiColor = @'
'use strict';
export function update(value) {
  const ml = /^b$/m.test("a\nb\nc");
  const alt = /cat|dog/.test("hotdog");
  const neg = /[^0-9]+/.test("123abc");
  const lazy = /<.*?>/.exec(" <x> <y> ");
  return [ml ? 0.5 : 0, alt ? 0.25 : 0, neg && lazy && lazy[0] === "<x>" ? 0.75 : 0];
}
'@
$escapeColor = @'
'use strict';
export function update(value) {
  const slash = /a\/b/.test("a/b");
  const word = /^\w+$/.test("abc_1");
  const braces = /^x{2,3}y$/.test("xxxy");
  const rep = "foo".replace(/o/g, "[$&]");
  return [slash ? 0.25 : 0, word ? 0.5 : 0, braces && rep === "f[o][o]" ? 0.75 : 0];
}
'@
$showVisible = @'
'use strict';
export function update(value) {
  const re = /ab+c/gi;
  const props = re.source === "ab+c" && re.flags === "gi" && re.global && re.ignoreCase && !re.multiline;
  return props && "1, 2 , 3".split(/\s*,\s*/).length === 3 && /yes/i.test("YES");
}
'@
$hideVisible = @'
'use strict';
export function update(value) {
  return /^\d+$/.test("12a");
}
'@
$j1 = ConvertTo-Json $splitColor -Compress
$j2 = ConvertTo-Json $replaceColor -Compress
$j3 = ConvertTo-Json $matchColor -Compress
$j4 = ConvertTo-Json $divColor -Compress
$j5 = ConvertTo-Json $execColor -Compress
$j6 = ConvertTo-Json $multiColor -Compress
$j7 = ConvertTo-Json $escapeColor -Compress
$j8 = ConvertTo-Json $showVisible -Compress
$j9 = ConvertTo-Json $hideVisible -Compress
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "splitc", "solid": true, "origin": "10 9 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j1 } },
    { "id": 2, "name": "replc", "solid": true, "origin": "30 9 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j2 } },
    { "id": 3, "name": "matc", "solid": true, "origin": "50 9 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j3 } },
    { "id": 4, "name": "div", "solid": true, "origin": "10 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j4 } },
    { "id": 5, "name": "exec", "solid": true, "origin": "30 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j5 } },
    { "id": 6, "name": "multi", "solid": true, "origin": "50 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j6 } },
    { "id": 7, "name": "esc", "solid": true, "origin": "10 27 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $j7 } },
    { "id": 8, "name": "show", "solid": true, "origin": "30 27 0", "size": "4 4", "alpha": 1.0,
      "color": "0.9 0.4 0.2",
      "visible": { "value": true, "script": $j8 } },
    { "id": 9, "name": "hide", "solid": true, "origin": "50 27 0", "size": "4 4", "alpha": 1.0,
      "color": "1 0 0",
      "visible": { "value": true, "script": $j9 } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript regex fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-File "project.json" $projectJson
Write-File "scene.json" $scene
Write-Output ("wrote SceneScript regex fixture in " + $OutDir)
