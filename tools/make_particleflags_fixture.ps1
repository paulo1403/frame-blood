# Generates the synthetic M3.8a fixture (loose project files): particle system root flags=6
# (unknown bit 2 + perspective bit 4) must no longer discard the whole particle layer.
#   particles/fluff.json: flags 6, boxrandom at 32 18 (zero spread/velocity), size 2,
#     color 255 200 90, lifetime 5 -> warm particles sit at the centre at t=0.5.
# Output: tests/fixtures/we-pflags/
# Usage:  pwsh -File tools/make_particleflags_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-pflags"
}
$particle = @'
{
  "material": "materials/fluff.json",
  "maxcount": 32,
  "starttime": 0.0,
  "flags": 6,
  "emitter": [
    { "name": "boxrandom", "rate": 22, "origin": "32 18 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 5.0, "max": 5.0 },
    { "name": "sizerandom", "min": 2.0, "max": 2.0 },
    { "name": "colorrandom", "min": "255 200 90", "max": "255 200 90" },
    { "name": "velocityrandom", "min": "0 0 0", "max": "0 0 0" }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 0 0", "drag": 0.0 },
    { "name": "alphafade", "fadeintime": 0.1, "fadeouttime": 0.3 }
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
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic particle flags fixture" }'
# 2x2 RGBA8888 sprite tex (TEXB0001), solid (255,200,90,255).
$payload = New-Object byte[] 16
for ($i = 0; $i -lt 4; $i++) {
    $payload[$i * 4 + 0] = 255; $payload[$i * 4 + 1] = 200; $payload[$i * 4 + 2] = 90; $payload[$i * 4 + 3] = 255
}
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXV0005")); $bw.Write([byte]0)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXI0001")); $bw.Write([byte]0)
$bw.Write([uint32]0); $bw.Write([uint32]0)
$bw.Write([uint32]2); $bw.Write([uint32]2); $bw.Write([uint32]2); $bw.Write([uint32]2); $bw.Write([uint32]0)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXB0001")); $bw.Write([byte]0)
$bw.Write([uint32]1); $bw.Write([uint32]1)
$bw.Write([uint32]2); $bw.Write([uint32]2)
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
Write-Text "materials/fluff.json" $mat
$texPath = Join-Path $OutDir "materials/fluff.tex"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $texPath) | Out-Null
[System.IO.File]::WriteAllBytes($texPath, $tex)
Write-Output ("wrote particle flags fixture in " + $OutDir)
