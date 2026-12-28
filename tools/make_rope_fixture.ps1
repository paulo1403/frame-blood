# Generates the synthetic M3.47 fixture (loose project files): WE `rope` particle renderer.
# Corpus evidence: legacy WE presets (particles/presets/vapor0.json, trail_1.json, discharge.json,
# wooden_cursor.json) use `"renderer": [{"name":"rope","subdivision":N}]` - a line/ribbon drawn
# between each spawned particle (subdivision = extra points per pair, default 4, 0..32), distinct
# from `ropetrail` (per-particle history ribbon with `length`). No `length` field exists on rope.
#   particles/rope.json: boxrandom rate 10 @ (6,8), size 3.4, color 255 170 60,
#     velocity (18,12), gravity (0,-24) -> particles on a parabola connected in emission order
#     with subdivision 6 (Catmull-Rom); static child system particles/child.json at origin (38,26),
#     rate 8, size 3.0, color 90 220 255, velocity (14,10), gravity (0,-24), rope subdivision 0
#     (straight pieces between particles).
# Clear "0.1 0.2 0.3" (R26 G51 B77); sample pixels/expected values derived with calc_rope.js.
# Output: tests/fixtures/we-rope/
# Usage:  pwsh -File tools/make_rope_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-rope"
}
$rope = @'
{
  "material": "materials/rope.json",
  "maxcount": 32,
  "starttime": 0.0,
  "flags": 0,
  "children": [
    { "id": 2, "name": "particles/child.json", "type": "static", "origin": "38 26 0", "scale": "1 1 1", "angles": "0 0 0" }
  ],
  "emitter": [
    { "name": "boxrandom", "rate": 10, "instantaneous": 0, "origin": "6 8 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 5.0, "max": 5.0 },
    { "name": "sizerandom", "min": 3.4, "max": 3.4 },
    { "name": "colorrandom", "min": "255 170 60", "max": "255 170 60" },
    { "name": "rotationrandom", "min": "0 0 0", "max": "0 0 0" },
    { "name": "velocityrandom", "min": "18 12 0", "max": "18 12 0" }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 -24 0", "drag": 0.0 }
  ],
  "renderer": [ { "id": 1, "name": "rope", "subdivision": 6 } ]
}
'@
$child = @'
{
  "material": "materials/rope.json",
  "maxcount": 16,
  "starttime": 0.0,
  "flags": 0,
  "emitter": [
    { "name": "boxrandom", "rate": 8, "instantaneous": 0, "origin": "0 0 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 5.0, "max": 5.0 },
    { "name": "sizerandom", "min": 3.0, "max": 3.0 },
    { "name": "colorrandom", "min": "90 220 255", "max": "90 220 255" },
    { "name": "rotationrandom", "min": "0 0 0", "max": "0 0 0" },
    { "name": "velocityrandom", "min": "14 10 0", "max": "14 10 0" }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 -24 0", "drag": 0.0 }
  ],
  "renderer": [ { "id": 1, "name": "rope", "subdivision": 0 } ]
}
'@
$mat = '{ "passes": [ { "blending": "translucent", "shader": "genericparticle", "textures": ["materials/rope.tex"], "combos": {}, "constantshadervalues": { "ui_editor_properties_overbright": 1.0 } } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "rope", "particle": "particles/rope.json", "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic rope renderer fixture" }'
# 16x16 RGBA8888 sprite tex (TEXB0001), solid white (255,255,255,255).
$payload = New-Object byte[] (16 * 16 * 4)
for ($i = 0; $i -lt $payload.Length; $i++) { $payload[$i] = 255 }
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXV0005")); $bw.Write([byte]0)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXI0001")); $bw.Write([byte]0)
$bw.Write([uint32]0); $bw.Write([uint32]0)
$bw.Write([uint32]16); $bw.Write([uint32]16); $bw.Write([uint32]16); $bw.Write([uint32]16); $bw.Write([uint32]0)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXB0001")); $bw.Write([byte]0)
$bw.Write([uint32]1); $bw.Write([uint32]1)
$bw.Write([uint32]16); $bw.Write([uint32]16)
$bw.Write([uint32]$payload.Length)
$bw.Write($payload)
$bw.Flush()
$tex = $ms.ToArray()
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "particles/rope.json" $rope
Write-Text "particles/child.json" $child
Write-Text "materials/rope.json" $mat
$texPath = Join-Path $OutDir "materials/rope.tex"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $texPath) | Out-Null
[System.IO.File]::WriteAllBytes($texPath, $tex)
Write-Output ("wrote rope fixture in " + $OutDir)
