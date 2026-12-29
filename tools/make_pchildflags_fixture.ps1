# Generates the synthetic M3.51 fixture (loose project files): scaled/turned child following particles + chance-limited child.
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-pchildflags"
}
$mat = '{ "passes": [ { "blending": "translucent", "shader": "genericparticle", "textures": ["materials/pchildflags.tex"], "combos": {}, "constantshadervalues": { "ui_editor_properties_overbright": 1.0 } } ] }'
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic pchildflags fixture" }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "parent", "particle": "particles/parent.json", "visible": true }
  ]
}
'@
$parent = @'
{
  "material": "materials/pchildflags.json",
  "maxcount": 8,
  "starttime": 0.0,
  "flags": 0,
  "emitter": [
    { "name": "boxrandom", "rate": 0, "instantaneous": 4, "origin": "32 18 0", "distancemin": "0 0 0", "distancemax": "0.1 0.1 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 5.0, "max": 5.0 },
    { "name": "sizerandom", "min": 4.0, "max": 4.0 },
    { "name": "colorrandom", "min": "255 255 255", "max": "255 255 255" },
    { "name": "rotationrandom", "min": "0 0 0", "max": "0 0 0" },
    { "name": "velocityrandom", "min": "0 0 0", "max": "0 0 0" }
  ],
  "operator": [ { "name": "movement", "gravity": "0 0 0", "drag": 0.0 } ],
  "renderer": [ { "id": 1, "name": "sprite" } ],
  "children": [
    { "name": "particles/child_turned.json", "type": "eventfollow", "origin": "0 0 0", "scale": "2 2 1", "angles": "0 0 0.785398", "probability": 1.0, "flags": 0, "controlpointstartindex": 2 },
    { "name": "particles/child_chance.json", "type": "eventspawn", "origin": "0 0 0", "probability": 0.5 }
  ]
}
'@
$childTurned = @'
{
  "material": "materials/pchildflags.json",
  "maxcount": 32,
  "starttime": 0.0,
  "flags": 0,
  "emitter": [ { "name": "boxrandom", "rate": 6, "origin": "0 0 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0", "instantaneous": 0 } ],
  "initializer": [
    { "name": "lifetimerandom", "min": 1.0, "max": 1.0 },
    { "name": "sizerandom", "min": 1.6, "max": 1.6 },
    { "name": "colorrandom", "min": "255 80 80", "max": "255 80 80" }
  ],
  "operator": [ { "name": "movement", "gravity": "0 0 0", "drag": 0.0 } ],
  "renderer": [ { "name": "sprite" } ]
}
'@
$childChance = @'
{
  "material": "materials/pchildflags.json",
  "maxcount": 32,
  "starttime": 0.0,
  "flags": 0,
  "emitter": [ { "name": "boxrandom", "rate": 0, "instantaneous": 3, "origin": "0 0 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" } ],
  "initializer": [
    { "name": "lifetimerandom", "min": 1.0, "max": 1.0 },
    { "name": "sizerandom", "min": 1.6, "max": 1.6 },
    { "name": "colorrandom", "min": "80 255 80", "max": "80 255 80" }
  ],
  "operator": [ { "name": "movement", "gravity": "0 0 0", "drag": 0.0 } ],
  "renderer": [ { "name": "sprite" } ]
}
'@
$payload = New-Object byte[] (8 * 8 * 4)
for ($i = 0; $i -lt $payload.Length; $i += 4) { $payload[$i]=255; $payload[$i+1]=255; $payload[$i+2]=255; $payload[$i+3]=255 }
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXV0005")); $bw.Write([byte]0)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXI0001")); $bw.Write([byte]0)
$bw.Write([uint32]0); $bw.Write([uint32]0)
$bw.Write([uint32]8); $bw.Write([uint32]8); $bw.Write([uint32]8); $bw.Write([uint32]8); $bw.Write([uint32]0)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXB0001")); $bw.Write([byte]0)
$bw.Write([uint32]1); $bw.Write([uint32]1)
$bw.Write([uint32]8); $bw.Write([uint32]8)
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
Write-Text "particles/parent.json" $parent
Write-Text "particles/child_turned.json" $childTurned
Write-Text "particles/child_chance.json" $childChance
Write-Text "materials/pchildflags.json" $mat
$texPath = Join-Path $OutDir "materials/pchildflags.tex"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $texPath) | Out-Null
[System.IO.File]::WriteAllBytes($texPath, $tex)
Write-Output ("wrote pchildflags fixture in " + $OutDir)
