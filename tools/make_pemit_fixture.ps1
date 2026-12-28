# Generates the synthetic M3.50 fixture (loose project files): emitter duration + mapsequencebetweencontrolpoints.
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-pemit"
}
$duration = @'
{
  "material": "materials/pemit.json",
  "maxcount": 32,
  "starttime": 0.0,
  "flags": 0,
  "controlpoint": [
    { "id": 0, "offset": "0 0 0", "flags": 0 },
    { "id": 1, "offset": "0 0 0", "flags": 0 }
  ],
  "emitter": [
    { "name": "boxrandom", "rate": 10, "instantaneous": 0, "duration": 0.5, "flags": 0, "origin": "4 18 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 5.0, "max": 5.0 },
    { "name": "sizerandom", "min": 4.0, "max": 4.0 },
    { "name": "colorrandom", "min": "255 255 255", "max": "255 255 255" },
    { "name": "rotationrandom", "min": "0 0 0", "max": "0 0 0" },
    { "name": "velocityrandom", "min": "12 0 0", "max": "12 0 0" }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 0 0", "drag": 0.0 }
  ],
  "renderer": [ { "id": 1, "name": "sprite" } ]
}
'@
$between = @'
{
  "material": "materials/pemit.json",
  "maxcount": 4,
  "starttime": 0.0,
  "flags": 0,
  "controlpoint": [
    { "id": 0, "offset": "10 10 0", "flags": 0 },
    { "id": 1, "offset": "54 26 0", "flags": 0 }
  ],
  "emitter": [
    { "name": "boxrandom", "rate": 0, "instantaneous": 4, "origin": "0 0 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 5.0, "max": 5.0 },
    { "name": "sizerandom", "min": 4.0, "max": 4.0 },
    { "name": "colorrandom", "min": "0 255 255", "max": "0 255 255" },
    { "name": "rotationrandom", "min": "0 0 0", "max": "0 0 0" },
    { "name": "velocityrandom", "min": "0 0 0", "max": "0 0 0" },
    { "name": "mapsequencebetweencontrolpoints", "controlpointstart": 0, "controlpointend": 1, "count": 4, "limitbehavior": "clamp" }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 0 0", "drag": 0.0 }
  ],
  "renderer": [ { "id": 1, "name": "sprite" } ]
}
'@
$mat = '{ "passes": [ { "blending": "translucent", "shader": "genericparticle", "textures": ["materials/pemit.tex"], "combos": {}, "constantshadervalues": { "ui_editor_properties_overbright": 1.0 } } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "duration", "particle": "particles/duration.json", "visible": true },
    { "id": 2, "name": "between", "particle": "particles/between.json", "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic pemit fixture" }'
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
Write-Text "particles/duration.json" $duration
Write-Text "particles/between.json" $between
Write-Text "materials/pemit.json" $mat
$texPath = Join-Path $OutDir "materials/pemit.tex"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $texPath) | Out-Null
[System.IO.File]::WriteAllBytes($texPath, $tex)
Write-Output ("wrote pemit fixture in " + $OutDir)