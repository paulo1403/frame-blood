# Generates the synthetic M3.5b fixture (loose project files): multi-part 3D model with
# per-vertex vn normals (smooth lighting) and a material JSON (first-pass texture).
#   models/multi.json: array of 2 parts:
#     [0] octahedron (models/octa.obj with vn = normalized vertex position, smooth normals),
#         material materials/octa.json -> passes[0].textures[0] = materials/gray.tex (160,160,160)
#     [1] small cube (models/tiny.obj, flat face normals), texture textures/white.tex (255),
#         color "1 0.8 0.6", origin [4.2, 0, 0], scale [0.7, 0.7, 0.7]
#   layer "multi": model models/multi.json, origin "32 18 0", scale "6 6 6", angles "0.4 0.6 0.2"
# Output: tests/fixtures/we-model3d2/
# Usage:  pwsh -File tools/make_model3d2_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-model3d2"
}
$model = @'
[
  { "mesh": "models/octa.obj", "material": "materials/octa.json",
    "light": "0.3 0.8 -0.6", "ambient": 0.25 },
  { "mesh": "models/tiny.obj", "texture": "textures/white.tex",
    "origin": [4.2, 0.0, 0.0], "scale": [0.7, 0.7, 0.7], "color": "1.0 0.8 0.6",
    "light": "0.3 0.8 -0.6", "ambient": 0.25 }
]
'@
$octa = @'
# octahedron with smooth per-vertex normals (= normalized vertex positions)
v 1 0 0
v -1 0 0
v 0 1 0
v 0 -1 0
v 0 0 1
v 0 0 -1
vn 1 0 0
vn -1 0 0
vn 0 1 0
vn 0 -1 0
vn 0 0 1
vn 0 0 -1
vt 0.5 0.5
vt 1 0.5
vt 0.5 1
vt 0 0.5
f 3/1/3 5/2/5 1/3/1
f 3/1/3 2/4/2 5/2/5
f 3/1/3 6/2/6 2/4/2
f 3/1/3 1/3/1 6/2/6
f 4/1/4 1/3/1 5/2/5
f 4/1/4 5/2/5 2/4/2
f 4/1/4 2/4/2 6/2/6
f 4/1/4 6/2/6 1/3/1
'@
$tiny = @'
# small cube, flat faces (no vn)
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
$mat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/gray.tex"] } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "multi", "model": "models/multi.json", "origin": "32 18 0", "scale": "6 6 6", "angles": "0.4 0.6 0.2", "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic multi-part 3D model fixture" }'
function New-RgbaTex([int]$w, [int]$h, [int]$v) {
    $payload = New-Object byte[] ($w * $h * 4)
    for ($i = 0; $i -lt $w * $h; $i++) {
        $payload[$i * 4] = $v; $payload[$i * 4 + 1] = $v; $payload[$i * 4 + 2] = $v; $payload[$i * 4 + 3] = 255
    }
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXV0005")); $bw.Write([byte]0)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXI0001")); $bw.Write([byte]0)
    $bw.Write([uint32]0) # format RGBA8888
    $bw.Write([uint32]0) # flags: linear filtering
    $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]0)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXB0001")); $bw.Write([byte]0)
    $bw.Write([uint32]1); $bw.Write([uint32]1)
    $bw.Write([uint32]$w); $bw.Write([uint32]$h)
    $bw.Write([uint32]$payload.Length)
    $bw.Write($payload)
    $bw.Flush()
    return $ms.ToArray()
}
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
function Write-Bin([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "models/multi.json" $model
Write-Text "models/octa.obj" $octa
Write-Text "models/tiny.obj" $tiny
Write-Text "materials/octa.json" $mat
Write-Bin "materials/gray.tex" (New-RgbaTex 2 2 160)
Write-Bin "textures/white.tex" (New-RgbaTex 2 2 255)
Write-Output ("wrote model3d2 fixture in " + $OutDir)
