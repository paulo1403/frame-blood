# Generates the synthetic M3.53 fixture (loose project files): background image + refract particle layer.
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-prefract"
}
$mat = '{ "passes": [ { "blending": "translucent", "shader": "genericparticle", "textures": ["materials/prefract.tex", "materials/prefract_normal.tex"], "combos": { "REFRACT": 1 }, "constantshadervalues": { "ui_editor_properties_overbright": 1.0, "ui_editor_properties_refract_amount": 0.05 } } ] }'
$bgmat = '{ "passes": [ { "blending": "normal", "shader": "genericimage", "textures": ["materials/bg.tex"] } ] }'
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic prefract fixture" }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "bg", "material": "materials/bg.json", "origin": "32 18 0", "size": "60 30", "visible": true },
    { "id": 2, "name": "particles", "particle": "particles/prefract.json", "origin": "0 0 0", "visible": true }
  ]
}
'@
$particle = @'
{
  "material": "materials/prefract.json",
  "maxcount": 1,
  "starttime": 0.0,
  "flags": 0,
  "emitter": [ { "name": "boxrandom", "rate": 0, "instantaneous": 1, "origin": "32 18 0", "distancemin": "0 0 0", "distancemax": "0 0 0", "directions": "1 1 0" } ],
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

function MakeTex([int]$w,[int]$h,[scriptblock]$fn) {
  $payload = New-Object byte[] ($w * $h * 4)
  for ($y = 0; $y -lt $h; $y++) {
    for ($x = 0; $x -lt $w; $x++) {
      $c = & $fn $x $y $w $h
      $i = ($y * $w + $x) * 4
      $payload[$i] = [byte]$c[0]; $payload[$i+1] = [byte]$c[1]; $payload[$i+2] = [byte]$c[2]; $payload[$i+3] = [byte]$c[3]
    }
  }
  $ms = New-Object System.IO.MemoryStream
  $bw = New-Object System.IO.BinaryWriter($ms)
  $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXV0005")); $bw.Write([byte]0)
  $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXI0001")); $bw.Write([byte]0)
  $bw.Write([uint32]0); $bw.Write([uint32]0)
  $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]0)
  $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXB0001")); $bw.Write([byte]0)
  $bw.Write([uint32]1); $bw.Write([uint32]1)
  $bw.Write([uint32]$w); $bw.Write([uint32]$h)
  $bw.Write([uint32]$payload.Length)
  $bw.Write($payload)
  $bw.Flush()
  return $ms.ToArray()
}

$bgTex = MakeTex 64 36 { param($x,$y,$w,$h) @((($x*4)%256), (($y*7)%256), 128, 255) }
$partTex = MakeTex 16 16 { param($x,$y,$w,$h) $cx=7.5; $cy=7.5; $d=[Math]::Sqrt(($x-$cx)*($x-$cx)+($y-$cy)*($y-$cy)); $a=[Math]::Max(0,[Math]::Min(255, (255*(1.0-$d/8.0)))); @(255,255,255,$a) }
$normTex = MakeTex 16 16 { param($x,$y,$w,$h) @(255,166,0,255) }

$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "particles/prefract.json" $particle
Write-Text "materials/prefract.json" $mat
Write-Text "materials/bg.json" $bgmat
$texDir = Join-Path $OutDir "materials"
New-Item -ItemType Directory -Force -Path $texDir | Out-Null
[System.IO.File]::WriteAllBytes((Join-Path $texDir "bg.tex"), $bgTex)
[System.IO.File]::WriteAllBytes((Join-Path $texDir "prefract.tex"), $partTex)
[System.IO.File]::WriteAllBytes((Join-Path $texDir "prefract_normal.tex"), $normTex)
Write-Output ("wrote prefract fixture in " + $OutDir)