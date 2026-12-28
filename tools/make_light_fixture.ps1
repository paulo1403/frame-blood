# Generates the synthetic M3.46 fixture (loose project files): WE `light` objects and
# size-less `solid: true` objects carrying another payload.
# Corpus/stock evidence: every `light` object in the 309-scene workshop corpus and stock WE
# scenes is a 3D scene light source (`light` = point/lpoint/lspot/ldirectional with
# color/intensity/radius/angles), not a 2D sprite/model path; stock WE ships no light
# model/material (only editor sprites). Lights have no 2D visual and are accepted silently;
# a light referenced as a parent still anchors its children via the placeholder pass.
#   light-lpoint @(10,18) solid:true + light "lpoint", no size -> accepted, draws nothing
#   light-point  @(16,24) light "point", no size             -> accepted, draws nothing
#   light-parent @(24,18) light "lspot", scale (2,1), angle pi/2, no size -> parent of child
#   child  parent=12, solid:true origin (6,0) size 4x4 color 1 0.5 0 -> world centre (24,30)
#          -> pixel (24,6) R255 G128 B0 (box pixels x22..25, y2..9)
#   solid-particle @(44,18) solid:true + particle burst, no size, color 1 0.5 0,
#          brightness 0.5 -> payload wins over solid fill; white 4x4 particle * color *
#          brightness (0.5,0.25,0) -> pixel (44,18) R128 G64 B0 (box pixels x42..45, y16..19)
#          (particle rendered at t=0.5)
# Clear "0.1 0.2 0.3" (R26 G51 B77); expected values derived with calc_m346.js.
# Output: tests/fixtures/we-light/
# Usage:  pwsh -File tools/make_light_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-light"
}
$burst = @'
{
  "material": "materials/fluff.json",
  "maxcount": 16,
  "starttime": 0.0,
  "flags": 0,
  "emitter": [
    { "name": "boxrandom", "rate": 0, "instantaneous": 1, "origin": "0 0 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 10.0, "max": 10.0 },
    { "name": "sizerandom", "min": 4.0, "max": 4.0 },
    { "name": "colorrandom", "min": "255 255 255", "max": "255 255 255" },
    { "name": "rotationrandom", "min": "0 0 0", "max": "0 0 0" },
    { "name": "velocityrandom", "min": "0 0 0", "max": "0 0 0" }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 0 0", "drag": 0.0 }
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
    { "id": 10, "name": "light-lpoint", "light": "lpoint", "solid": true, "origin": "10 18 0",
      "scale": "1 1 1", "color": "1 0.5 0.25", "intensity": 2, "radius": 400, "visible": true },
    { "id": 11, "name": "light-point", "light": "point", "origin": "16 24 0",
      "color": "0.3 0.6 1", "intensity": 1.5, "radius": 300, "visible": true },
    { "id": 12, "name": "light-parent", "light": "lspot", "origin": "24 18 0",
      "scale": "2 1 1", "angles": "0 0 1.5707963267948966", "color": "1 0.5 0",
      "intensity": 2, "radius": 500, "outercone": 45, "visible": true },
    { "id": 1, "name": "child", "parent": 12, "solid": true, "origin": "6 0 0", "size": "4 4",
      "color": "1 0.5 0", "alpha": 1.0, "colorBlendMode": 0, "visible": true },
    { "id": 13, "name": "solid-particle", "solid": true, "particle": "particles/burst.json",
      "origin": "44 18 0", "scale": "1 1 1", "angles": "0 0 0", "color": "1 0.5 0",
      "brightness": 0.5, "colorBlendMode": 0, "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic light + size-less solid payload fixture" }'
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
Write-Text "particles/burst.json" $burst
Write-Text "materials/fluff.json" $mat
$texPath = Join-Path $OutDir "materials/fluff.tex"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $texPath) | Out-Null
[System.IO.File]::WriteAllBytes($texPath, $tex)
Write-Output ("wrote light fixture in " + $OutDir)
