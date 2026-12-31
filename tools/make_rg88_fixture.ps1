# Generates the synthetic M3.77 fixture (loose project files): RG88 (format 8) particle albedo.
#   materials/rg88.tex: 8x8 RG88 (TEXB0001), luminance R + alpha G per pixel:
#     left half  x<4: R=200, G=128  -> WE rrrg: (200,200,200,128), premult 200/255*128/255 = 0.393718
#     right half x>=4: R=100, G=64  -> WE rrrg: (100,100,100,64),  premult 100/255*64/255  = 0.098424
#   additive genericparticle sprite (rate 22, maxcount 1 -> one live particle; evaluated at
#   t=0.5 like we-pflags) spawned at world (32,18) size 16 (covers world 24..40 x 10..26),
#   color white, alpha 1, over clear "0.1 0.2 0.3" (64x36 ortho):
#     left  sample (28,18): clear + 0.393718 = (0.4937,0.5937,0.6937) -> (126,151,177)
#     right sample (36,18): clear + 0.098424 = (0.1984,0.2984,0.3984) -> (51,76,102)
#     background (2,2): (26,51,77)
#   Old raw decode (R,G,0,255) gave (226,179,77) left / (126,115,77) right.
# Output: tests/fixtures/we-rg88/
# Usage:  pwsh -File tools/make_rg88_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-rg88"
}
$mat = '{ "passes": [ { "blending": "additive", "shader": "genericparticle", "textures": ["materials/rg88.tex"] } ] }'
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic RG88 particle albedo fixture" }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "rg88", "particle": "particles/rg88.json", "origin": "0 0 0", "visible": true }
  ]
}
'@
$particle = @'
{
  "material": "materials/rg88.json",
  "maxcount": 1,
  "starttime": 0.0,
  "flags": 0,
  "emitter": [ { "name": "boxrandom", "rate": 22, "origin": "32 18 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" } ],
  "initializer": [
    { "name": "lifetimerandom", "min": 5.0, "max": 5.0 },
    { "name": "sizerandom", "min": 16.0, "max": 16.0 },
    { "name": "colorrandom", "min": "255 255 255", "max": "255 255 255" },
    { "name": "rotationrandom", "min": "0 0 0", "max": "0 0 0" },
    { "name": "velocityrandom", "min": "0 0 0", "max": "0 0 0" }
  ],
  "operator": [ { "name": "movement", "gravity": "0 0 0", "drag": 0.0 } ],
  "renderer": [ { "name": "sprite" } ]
}
'@

function MakeRg88Tex([int]$w, [int]$h, [scriptblock]$fn) {
  $payload = New-Object byte[] ($w * $h * 2)
  for ($y = 0; $y -lt $h; $y++) {
    for ($x = 0; $x -lt $w; $x++) {
      $c = & $fn $x $y $w $h
      $i = ($y * $w + $x) * 2
      $payload[$i] = [byte]$c[0]; $payload[$i+1] = [byte]$c[1]
    }
  }
  $ms = New-Object System.IO.MemoryStream
  $bw = New-Object System.IO.BinaryWriter($ms)
  $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXV0005")); $bw.Write([byte]0)
  $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXI0001")); $bw.Write([byte]0)
  $bw.Write([uint32]8); $bw.Write([uint32]0) # format RG88, flags linear
  $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]0)
  $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXB0001")); $bw.Write([byte]0)
  $bw.Write([uint32]1); $bw.Write([uint32]1)
  $bw.Write([uint32]$w); $bw.Write([uint32]$h)
  $bw.Write([uint32]$payload.Length)
  $bw.Write($payload)
  $bw.Flush()
  return $ms.ToArray()
}

$rg88Tex = MakeRg88Tex 8 8 { param($x,$y,$w,$h) if ($x -lt 4) { @(200,128) } else { @(100,64) } }

$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
function Write-Bytes([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "particles/rg88.json" $particle
Write-Text "materials/rg88.json" $mat
Write-Bytes "materials/rg88.tex" $rg88Tex
Write-Output ("wrote rg88 fixture in " + $OutDir)
