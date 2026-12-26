# Generates the synthetic M3.2k particle children fixture (loose project files):
# root system "kids" with static, eventspawn, eventdeath and eventfollow children.
# Everything is original/synthetic (a 2x2 white dot texture + solid-color particles).
#
# Output: tests/fixtures/we-kids/
# Usage:  pwsh -File tools/make_kids_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-kids"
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

$sceneJson = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "kids", "particle": "particles/kids.json", "visible": true }
  ]
}
'@

$mat = '{ "passes": [ { "blending": "translucent", "shader": "genericparticle", "textures": ["materials/dot.tex"], "combos": {}, "constantshadervalues": { "ui_editor_properties_overbright": 1.0 } } ] }'

$kidsJson = @'
{
  "material": "materials/dot.json",
  "maxcount": 24,
  "starttime": 0.2,
  "flags": 0,
  "emitter": [
    { "name": "boxrandom", "rate": 3, "origin": "32 18 0", "distancemin": "0 0 0", "distancemax": "0.2 0.2 0", "directions": "1 1 0", "instantaneous": 2 }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 0.6, "max": 0.6 },
    { "name": "sizerandom", "min": 1.2, "max": 1.2 },
    { "name": "colorrandom", "min": "255 255 255", "max": "255 255 255" }
  ],
  "operator": [ { "name": "movement", "gravity": "0 0 0", "drag": 0 } ],
  "renderer": [ { "name": "sprite" } ],
  "children": [
    { "name": "particles/kid_static.json", "type": "static", "origin": "10 18 0" },
    { "name": "particles/kid_spawn.json", "type": "eventspawn", "origin": "-10 -8 0" },
    { "name": "particles/kid_death.json", "type": "eventdeath", "origin": "10 -8 0" },
    { "name": "particles/kid_follow.json", "type": "eventfollow", "origin": "-10 8 0" }
  ]
}
'@

$staticJson = @'
{
  "material": "materials/dot.json",
  "maxcount": 8,
  "starttime": 0,
  "flags": 0,
  "emitter": [ { "name": "boxrandom", "rate": 0, "origin": "0 0 0", "distancemin": "0 0 0", "distancemax": "0.3 0.3 0", "directions": "1 1 0", "instantaneous": 2 } ],
  "initializer": [
    { "name": "lifetimerandom", "min": 5, "max": 5 },
    { "name": "sizerandom", "min": 2.2, "max": 2.2 },
    { "name": "colorrandom", "min": "255 30 30", "max": "255 30 30" }
  ],
  "operator": [ { "name": "movement", "gravity": "0 0 0", "drag": 0 } ],
  "renderer": [ { "name": "sprite" } ]
}
'@

$spawnJson = @'
{
  "material": "materials/dot.json",
  "maxcount": 48,
  "starttime": 0,
  "flags": 0,
  "emitter": [ { "name": "boxrandom", "rate": 0, "origin": "0 0 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0", "instantaneous": 1 } ],
  "initializer": [
    { "name": "lifetimerandom", "min": 1.2, "max": 1.2 },
    { "name": "sizerandom", "min": 1.6, "max": 1.6 },
    { "name": "colorrandom", "min": "30 255 30", "max": "30 255 30" }
  ],
  "operator": [ { "name": "movement", "gravity": "0 0 0", "drag": 0 } ],
  "renderer": [ { "name": "sprite" } ]
}
'@

$deathJson = @'
{
  "material": "materials/dot.json",
  "maxcount": 48,
  "starttime": 0,
  "flags": 0,
  "emitter": [ { "name": "boxrandom", "rate": 0, "origin": "0 0 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0", "instantaneous": 1 } ],
  "initializer": [
    { "name": "lifetimerandom", "min": 1.2, "max": 1.2 },
    { "name": "sizerandom", "min": 1.6, "max": 1.6 },
    { "name": "colorrandom", "min": "30 30 255", "max": "30 30 255" }
  ],
  "operator": [ { "name": "movement", "gravity": "0 0 0", "drag": 0 } ],
  "renderer": [ { "name": "sprite" } ]
}
'@

$followJson = @'
{
  "material": "materials/dot.json",
  "maxcount": 48,
  "starttime": 0,
  "flags": 0,
  "emitter": [ { "name": "boxrandom", "rate": 6, "origin": "0 0 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0", "instantaneous": 0 } ],
  "initializer": [
    { "name": "lifetimerandom", "min": 0.4, "max": 0.4 },
    { "name": "sizerandom", "min": 1.6, "max": 1.6 },
    { "name": "colorrandom", "min": "255 255 30", "max": "255 255 30" }
  ],
  "operator": [ { "name": "movement", "gravity": "0 0 0", "drag": 0 } ],
  "renderer": [ { "name": "sprite" } ]
}
'@

$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic particle children fixture" }'
function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($sceneJson))
Write-File "materials/dot.json" ($utf8.GetBytes($mat))
Write-File "materials/dot.tex" $dotTex
Write-File "particles/kids.json" ($utf8.GetBytes($kidsJson))
Write-File "particles/kid_static.json" ($utf8.GetBytes($staticJson))
Write-File "particles/kid_spawn.json" ($utf8.GetBytes($spawnJson))
Write-File "particles/kid_death.json" ($utf8.GetBytes($deathJson))
Write-File "particles/kid_follow.json" ($utf8.GetBytes($followJson))
Write-Output ("wrote children fixture in " + $OutDir)
