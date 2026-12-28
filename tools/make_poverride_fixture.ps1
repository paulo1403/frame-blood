# Generates the synthetic M3.45 fixture (loose project files): particle instanceoverride
# brightness + controlpoint1 (scene-space control point position).
#   sprite: 16x16 RGBA8888 solid white (255,255,255,255), linear filtered
#   particles/burst.json: one opaque 4x4 white particle at local (0,0), life 10, no velocity/ops.
#   particles/attract.json: one opaque 4x4 white particle emitted at local (6,0), life 10,
#     movement (zero gravity/drag) + controlpointattract controlpoint 1 (scale 120, threshold 100).
#     Control point id 1 preset offset (0 0 0) = object origin.
#   scene 64x36 clear "0.1 0.2 0.3":
#     full      @(8,29)      burst, no override                  -> white 255
#     half      @(22,29)     burst, brightness {user:"pbright","value":0.5} -> 128
#     script    @(36,29)     burst, brightness script value*0.25 -> 64
#     attract-default @(16,9) scale (2,1) attract, no override  -> pulls toward origin (16,9)
#     attract-override @(42,9) scale (2,1) attract, controlpoint1 "42 17 0" (world) ->
#       local ((42-42)/2, (17-9)) = (0,8), pulls up toward world (42,17)
# Expected values derived independently with calc_poverride.js (node oracle of the sim/raster).
# Output: tests/fixtures/we-poverride/
# Usage:  pwsh -File tools/make_poverride_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-poverride"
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
$attract = @'
{
  "material": "materials/fluff.json",
  "maxcount": 16,
  "starttime": 0.0,
  "flags": 0,
  "controlpoint": [
    { "flags": 0, "id": 0, "offset": "0 0 0" },
    { "flags": 0, "id": 1, "offset": "0 0 0" }
  ],
  "emitter": [
    { "name": "boxrandom", "rate": 0, "instantaneous": 1, "origin": "6 0 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 10.0, "max": 10.0 },
    { "name": "sizerandom", "min": 4.0, "max": 4.0 },
    { "name": "colorrandom", "min": "255 255 255", "max": "255 255 255" },
    { "name": "rotationrandom", "min": "0 0 0", "max": "0 0 0" },
    { "name": "velocityrandom", "min": "0 0 0", "max": "0 0 0" }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 0 0", "drag": 0.0 },
    { "name": "controlpointattract", "controlpoint": 1, "origin": "0 0 0", "scale": 120, "threshold": 100 }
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
    { "id": 1, "name": "full", "particle": "particles/burst.json", "origin": "8 29 0", "scale": "1 1 1", "angles": "0 0 0", "visible": true },
    { "id": 2, "name": "half", "particle": "particles/burst.json", "origin": "22 29 0", "scale": "1 1 1", "angles": "0 0 0", "visible": true,
      "instanceoverride": { "id": 2, "brightness": { "user": "pbright", "value": 0.5 } } },
    { "id": 3, "name": "script", "particle": "particles/burst.json", "origin": "36 29 0", "scale": "1 1 1", "angles": "0 0 0", "visible": true,
      "instanceoverride": { "id": 3, "brightness": { "value": 1.0, "script": "export function update(value) { return value * 0.25; }" } } },
    { "id": 4, "name": "attract-default", "particle": "particles/attract.json", "origin": "16 9 0", "scale": "2 1 1", "angles": "0 0 0", "visible": true },
    { "id": 5, "name": "attract-override", "particle": "particles/attract.json", "origin": "42 9 0", "scale": "2 1 1", "angles": "0 0 0", "visible": true,
      "instanceoverride": { "id": 5, "controlpoint1": "42 17 0" } }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic particle instance override fixture", "general": { "properties": { "pbright": { "type": "slider", "value": 0.5 } } } }'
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
Write-Text "particles/attract.json" $attract
Write-Text "materials/fluff.json" $mat
$texPath = Join-Path $OutDir "materials/fluff.tex"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $texPath) | Out-Null
[System.IO.File]::WriteAllBytes($texPath, $tex)
Write-Output ("wrote poverride fixture in " + $OutDir)
