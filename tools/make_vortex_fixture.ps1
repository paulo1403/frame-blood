# Generates the synthetic M3.27 fixture (loose project files): particle `vortex` operator.
#   sprite: 16x16 RGBA8888 ramp r=x*17, g=y*17, b=((x+y)%16)*17, a=255 (opaque, linear filtered)
#   particle: control point 0 at (24,18); one burst particle at world (32,18), size 20, life 10,
#     color white, zero initial velocity; movement (gravity 0, drag 0) then vortex with default
#     axis (omitted -> "0 1 0", mapped to +z screen swirl), distanceinner 0, distanceouter 8,
#     speedinner 0, speedouter 12, flags 1. Static child preset (rate 0, no particles) uses
#     vortex with explicit axis "0 0 1" to prove child presets still load.
# Output: tests/fixtures/we-vortex/
# Usage:  pwsh -File tools/make_vortex_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-vortex"
}
$particle = @'
{
  "material": "materials/fluff.json",
  "maxcount": 16,
  "starttime": 0.0,
  "flags": 0,
  "controlpoint": [
    { "flags": 0, "id": 0, "offset": "24 18 0" }
  ],
  "children": [
    { "id": 2, "name": "particles/child.json", "type": "static", "origin": "0 0 0", "scale": "1 1 1", "angles": "0 0 0" }
  ],
  "emitter": [
    { "name": "boxrandom", "rate": 0, "instantaneous": 1, "origin": "32 18 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 10.0, "max": 10.0 },
    { "name": "sizerandom", "min": 20.0, "max": 20.0 },
    { "name": "colorrandom", "min": "255 255 255", "max": "255 255 255" },
    { "name": "rotationrandom", "min": "0 0 0", "max": "0 0 0" },
    { "name": "angularvelocityrandom", "min": "0 0 0", "max": "0 0 0" },
    { "name": "velocityrandom", "min": "0 0 0", "max": "0 0 0" }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 0 0", "drag": 0.0 },
    { "name": "vortex", "distanceinner": 0, "distanceouter": 8, "speedinner": 0, "speedouter": 12, "flags": 1, "id": 9 }
  ],
  "renderer": [ { "name": "sprite" } ]
}
'@
$child = @'
{
  "material": "materials/fluff.json",
  "maxcount": 4,
  "starttime": 0.0,
  "flags": 0,
  "controlpoint": [
    { "flags": 0, "id": 0, "offset": "24 18 0" }
  ],
  "emitter": [
    { "name": "boxrandom", "rate": 0, "instantaneous": 0, "origin": "0 0 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" }
  ],
  "operator": [
    { "name": "vortex", "axis": "0 0 1", "distanceinner": 0, "distanceouter": 8, "speedinner": 0, "speedouter": 12, "flags": 0, "id": 10 }
  ],
  "renderer": [ { "name": "sprite" } ]
}
'@
$mat = '{ "passes": [ { "blending": "translucent", "shader": "genericparticle", "textures": ["materials/fluff.tex"], "combos": {}, "constantshadervalues": { "ui_editor_properties_overbright": 1.0 } } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "fluff", "particle": "particles/fluff.json", "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic particle vortex fixture" }'
# 16x16 RGBA8888 sprite tex (TEXB0001): r=x*17, g=y*17, b=((x+y)%16)*17, a=255 (opaque).
$payload = New-Object byte[] (16 * 16 * 4)
for ($y = 0; $y -lt 16; $y++) {
    for ($x = 0; $x -lt 16; $x++) {
        $o = ($y * 16 + $x) * 4
        $payload[$o + 0] = $x * 17; $payload[$o + 1] = $y * 17; $payload[$o + 2] = (($x + $y) % 16) * 17; $payload[$o + 3] = 255
    }
}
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
Write-Text "particles/fluff.json" $particle
Write-Text "particles/child.json" $child
Write-Text "materials/fluff.json" $mat
$texPath = Join-Path $OutDir "materials/fluff.tex"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $texPath) | Out-Null
[System.IO.File]::WriteAllBytes($texPath, $tex)
Write-Output ("wrote vortex fixture in " + $OutDir)
