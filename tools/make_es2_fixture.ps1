# Generates the synthetic M3.29 fixture (loose project files): SceneScript ES parity + robustness.
# Layers (64x36 ortho, clear 0.1 0.2 0.3, 4x4 solid squares, colour bound to a script):
#   flow      @ (10, 9): untaken else-if chain must not swallow the next statement (z=4, w=10),
#                        nested member/index/compound assignment, ++/-- on members/indices,
#                        array length write, for...of over an array, do...while -> (255,191,255)
#   stdlib    @ (30, 9): Array.isArray, unshift, default/comparator sort, reduce, find/findIndex,
#                        some/every/includes, concat, splice, Object.keys/values/assign,
#                        Number.isFinite/isInteger, String/Number/Boolean, NaN/Infinity -> (255,199,191)
#   strings   @ (50, 9): repeat, padStart/padEnd, charCodeAt, lastIndexOf, includes -> (156,191,239)
#   syntax    @ (10,18): switch/case/default + fallthrough, typeof, bitwise/shifts, **, ??, template
#                        literal, throw/try/catch/finally, local function declaration -> (255,157,242)
#   random    @ (30,18): Math.random (deterministic xorshift64* seeded from scene time) -> (13,84,64) at t=0
#   inits     @ (10,27): top-level + init()-only script (no update) accepted cleanly; keeps base colour
#                        0.5 0.25 0.75 -> (128,64,191), sets shared.es2top=0.2 and shared.es2init=0.6
#   applyonly @ (30,27): applyUserProperties()-only script (no update) accepted cleanly; keeps base colour
#                        0.2 0.8 0.4 -> (51,204,102), sets shared.es2apply=0.4
#   initread  @ (50,18): reads shared.es2init/es2apply/es2top set by the two no-update scripts -> (153,102,51)
# Expected values derived with an independent node oracle (calc_es2.js, plain JS semantics + the same
# xorshift64* seeded from t).
# Output: tests/fixtures/we-es2/
# Usage:  pwsh -File tools/make_es2_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-es2"
}
$flowScript = @'
'use strict';
export function update(value) {
  let z = 1;
  if (true) { z = z + 1; } else if (z > 0) { z = 99; } z = z + 2;
  let w = 0;
  if (false) { w = 50; } else if (false) { w = 60; } else { w = 7; }
  w = w + 3;
  let obj = { a: { b: 2 }, arr: [1, 2, 3], n: 0 };
  obj.a.b = obj.a.b + 3;
  obj['a']['b'] += 2;
  const key = 'n';
  obj[key]++;
  ++obj.a.b;
  obj.arr[1] += 10;
  obj.arr[2]++;
  obj.arr[0] = 5;
  obj.arr.length = 4;
  obj.arr[3] = 9;
  let s = 0;
  for (const v of obj.arr) { s += v; }
  let i = 0, d = 0;
  do { d += 2; i++; } while (i < 4);
  let checks = [z === 4, w === 10, obj.a.b === 8, obj.n === 1, obj.arr[0] === 5, obj.arr[1] === 12, obj.arr[2] === 4, obj.arr[3] === 9, s === 30, d === 8, i === 4];
  let passed = 0;
  for (const c of checks) { if (c) passed++; }
  return [passed / checks.length, (obj.a.b + w + s) / 64, (d + z + obj.arr[2]) / 16];
}
'@
$stdlibScript = @'
'use strict';
export function update(value) {
  let arr = [5, 1, 4];
  let isArr = Array.isArray(arr) && !Array.isArray('x');
  let len = arr.unshift(9, 8);
  let sorted = arr.slice().sort();
  let nums = [10, 2, 33, 4];
  nums.sort((a, b) => a - b);
  let sum = [1, 2, 3, 4].reduce((acc, x) => acc + x, 0);
  let sum2 = [1, 2, 3, 4].reduce((acc, x) => acc + x);
  let found = [3, 7, 11].find(x => x > 5);
  let fidx = [3, 7, 11].findIndex(x => x > 5);
  let some = [1, 2, 3].some(x => x === 2);
  let every = [2, 4, 6].every(x => x % 2 === 0);
  let inc = [1, 2, 3].includes(2) && ![1, 2, 3].includes(9);
  let cat = [1, 2].concat([3, 4], 5);
  let sp = [1, 2, 3, 4];
  let rem = sp.splice(1, 2, 9, 8, 7);
  const o = { a: 1, b: 2, c: 3 };
  let keys = Object.keys(o).join('');
  let vals = Object.values(o).reduce((a, b) => a + b, 0);
  let tgt = { x: 1 };
  let asg = Object.assign(tgt, { y: 2 }, { z: 3 });
  let asgOk = asg === tgt && tgt.z === 3 && asg.y === 2;
  let fin = Number.isFinite(1.5) && !Number.isFinite(Infinity) && !Number.isFinite('1');
  let intg = Number.isInteger(4) && !Number.isInteger(4.5);
  let coerce = String(123) + String(true) + String(0.5);
  let coerceOk = coerce === '123true0.5' && Number('42') === 42 && Boolean(0) === false && Boolean('x') === true;
  let nanOk = isNaN(NaN) && !isNaN(3) && typeof NaN === 'number' && Infinity > 1e9;
  let checks = [isArr, len === 5, sorted[0] === 1 && sorted[4] === 9, nums[0] === 2 && nums[1] === 4 && nums[2] === 10 && nums[3] === 33,
    sum === 10, sum2 === 10, found === 7, fidx === 1, some, every, inc, cat.length === 5 && cat[4] === 5,
    rem.length === 2 && rem[0] === 2 && rem[1] === 3, sp.length === 5 && sp[0] === 1 && sp[1] === 9 && sp[4] === 4,
    keys === 'abc', vals === 6, asgOk, fin, intg, coerceOk, nanOk];
  let passed = 0;
  for (const c of checks) { if (c) passed++; }
  return [passed / checks.length, (len + sum + vals) / 32 + 0.125, (fidx + nums[2] + cat[4]) / 32 + 0.25];
}
'@
$stringsScript = @'
'use strict';
export function update(value) {
  let rep = 'ab'.repeat(3);
  let pad = '7'.padStart(4, '0');
  let padEnd = '7'.padEnd(3, 'xy');
  let cc = 'Az'.charCodeAt(1);
  let li = 'abcabc'.lastIndexOf('bc');
  let li2 = 'abcabc'.lastIndexOf('bc', 3);
  let li3 = 'abc'.lastIndexOf('z');
  let ok1 = rep === 'ababab' && pad === '0007' && padEnd === '7xy';
  let ok2 = li === 4 && li2 === 1 && li3 === -1 && cc === 122 && 'abc'.includes('b') && !'abc'.includes('z');
  return [cc / 200, (ok1 ? 1 : 0) * 0.5 + (ok2 ? 1 : 0) * 0.25, (rep.length + li + li2) / 16 + 0.25];
}
'@
$randomScript = @'
'use strict';
export function update(value) {
  let a = Math.random();
  let b = Math.random();
  let ok = a >= 0 && a < 1 && b >= 0 && b < 1 && a !== b;
  return [a, ok ? b : 0, 0.25];
}
'@
$syntaxScript = @'
'use strict';
function pick(x) {
  switch (x) {
    case 1: return 'one';
    case 2:
    case 3: return 'few';
    default: return 'many';
  }
}
function fall(x) {
  let out = 0;
  switch (x) {
    case 1: out += 1;
    case 2: out += 2; break;
    case 3: out += 4; break;
  }
  return out;
}
export function update(value) {
  let acc = 0;
  for (let v of [2, 4, 6]) { acc += v; }
  let chars = '';
  for (const ch of 'abc') { chars += ch; }
  let k = 0;
  do { k += 3; } while (k < 10);
  let sw = pick(1) + pick(3) + pick(9);
  let fl = fall(1) + ':' + fall(2) + ':' + fall(3) + ':' + fall(4);
  let t = typeof 5 === 'number' && typeof 'x' === 'string' && typeof true === 'boolean' &&
          typeof undefined === 'undefined' && typeof notDefinedAnywhere === 'undefined' &&
          typeof ({}) === 'object' && typeof [1, 2] === 'object' && typeof pick === 'function';
  let bits = (5 & 3) === 1 && (5 | 2) === 7 && (5 ^ 3) === 6 && (~0) === -1 && (~5) === -6 &&
             (1 << 4) === 16 && (-16 >> 2) === -4 && (-1 >>> 28) === 15 && (1 << 31) < 0;
  let bw2 = (0xff & 0x0f) === 15 && ((0x1234 >> 8) & 0xff) === 0x12;
  let pw = 2 ** 10 === 1024 && 2 ** 3 ** 2 === 512 && (3 * 2 ** 3) === 24;
  let obj = { a: { b: 0 } };
  let q = obj.missing ?? 5;
  let q2 = 0 ?? 9;
  let tpl = `v=${2 + 3} s=${sw.length} ${obj.missing ?? 'd'}`;
  let caught = '';
  try { throw 'boom'; } catch (e) { caught = e; } finally { caught += '!'; }
  let fin = 0;
  try { fin = 1; } finally { fin += 2; }
  function dbl(n) { return n * 2; }
  let d = dbl(21);
  let checks = [acc === 12, chars === 'abc', k === 12, sw === 'onefewmany', fl === '3:2:4:0', t, bits, bw2, pw,
    q === 5, q2 === 0, tpl === 'v=5 s=10 d', caught === 'boom!', fin === 3, d === 42];
  let passed = 0;
  for (const c of checks) { if (c) passed++; }
  return [passed / checks.length, (acc + k + d) / 128 + 0.1, (bits && bw2 && pw ? 0.75 : 0.25) + (t ? 0.2 : 0)];
}
'@
$initsScript = @'
'use strict';
shared.es2top = 0.2;
export function init() { shared.es2init = 0.6; }
'@
$applyScript = @'
'use strict';
export function applyUserProperties(changedUserProperties) { shared.es2apply = 0.4; }
'@
$initreadScript = @'
'use strict';
export function update(value) {
  const a = shared.es2init || 0;
  const b = shared.es2apply || 0;
  const c = shared.es2top || 0;
  return [a, b, c];
}
'@
$jf = ConvertTo-Json $flowScript -Compress
$js = ConvertTo-Json $stdlibScript -Compress
$jst = ConvertTo-Json $stringsScript -Compress
$jr = ConvertTo-Json $randomScript -Compress
$jy = ConvertTo-Json $syntaxScript -Compress
$ji = ConvertTo-Json $initsScript -Compress
$ja = ConvertTo-Json $applyScript -Compress
$jir = ConvertTo-Json $initreadScript -Compress
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "flow", "solid": true, "origin": "10 9 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $jf } },
    { "id": 2, "name": "stdlib", "solid": true, "origin": "30 9 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $js } },
    { "id": 3, "name": "strings", "solid": true, "origin": "50 9 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $jst } },
    { "id": 4, "name": "syntax", "solid": true, "origin": "10 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $jy } },
    { "id": 5, "name": "random", "solid": true, "origin": "30 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $jr } },
    { "id": 6, "name": "inits", "solid": true, "origin": "10 27 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "0.5 0.25 0.75", "script": $ji } },
    { "id": 7, "name": "applyonly", "solid": true, "origin": "30 27 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "0.2 0.8 0.4", "script": $ja } },
    { "id": 8, "name": "initread", "solid": true, "origin": "50 18 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": $jir } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript ES parity fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-File "project.json" $projectJson
Write-File "scene.json" $scene
Write-Output ("wrote ES parity fixture in " + $OutDir)
