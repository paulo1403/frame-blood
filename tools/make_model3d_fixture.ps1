# Generates the synthetic M3.5a fixture (loose project files): 3D model layer (OBJ cube mesh,
# RGBA texture, TRS transform, fixed pinhole camera, flat directional lighting).
#   models/box.json: mesh models/box.obj, texture textures/checker.tex, light "0.3 0.8 -0.6", ambient 0.2
#   models/box.obj:  unit cube (-1..1), 6 quad faces (12 tris) with vt 0..1
#   textures/checker.tex: 4x4 RGBA8888 (format 0) white/light-gray checker, linear filtering
#   scene: object "box" model models/box.json, origin "32 18 0", scale "6 6 6", angles "0.5 0.7 0.3"
# Output: tests/fixtures/we-model3d/
# Usage:  pwsh -File tools/make_model3d_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-model3d"
}
$model = '{ "mesh": "models/box.obj", "texture": "textures/checker.tex", "color": "1 1 1", "light": "0.3 0.8 -0.6", "ambient": 0.2 }'
$obj = @'
# unit cube, 6 quad faces with uv 0..1
v -1 -1 -1
v  1 -1 -1
v  1  1 -1
v -1  1 -1
v -1 -1  1
v  1 -1  1
v  1  1  1
v -1  1  1
vt 0 0
vt 1 0
vt 1 1
vt 0 1
f 1/1 2/2 3/3 4/4
f 2/1 6/2 7/3 3/4
f 6/1 5/2 8/3 7/4
f 5/1 1/2 4/3 8/4
f 4/1 3/2 7/3 8/4
f 5/1 6/2 2/3 1/4
'@
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "box", "model": "models/box.json", "origin": "32 18 0", "scale": "6 6 6", "angles": "0.5 0.7 0.3", "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic 3D model fixture" }'
# 4x4 RGBA8888 checker texture (TEXB0001, format 0 raw RGBA, linear filtering).
$w = 4; $h = 4
$payload = New-Object byte[] ($w * $h * 4)
for ($y = 0; $y -lt $h; $y++) {
    for ($x = 0; $x -lt $w; $x++) {
        $v = if ((($x + $y) % 2) -eq 0) { 255 } else { 200 }
        $o = ($y * $w + $x) * 4
        $payload[$o] = $v; $payload[$o + 1] = $v; $payload[$o + 2] = $v; $payload[$o + 3] = 255
    }
}
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXV0005")); $bw.Write([byte]0)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXI0001")); $bw.Write([byte]0)
$bw.Write([uint32]0) # format RGBA8888
$bw.Write([uint32]0) # flags: linear filtering
$bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]0)
$bw.Write([Text.Encoding]::ASCII.GetBytes("TEXB0001")); $bw.Write([byte]0)
$bw.Write([uint32]1) # image count
$bw.Write([uint32]1) # mip count
$bw.Write([uint32]$w); $bw.Write([uint32]$h)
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
Write-Text "models/box.json" $model
Write-Text "models/box.obj" $obj
$texPath = Join-Path $OutDir "textures/checker.tex"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $texPath) | Out-Null
[System.IO.File]::WriteAllBytes($texPath, $tex)
Write-Output ("wrote model3d fixture in " + $OutDir)
