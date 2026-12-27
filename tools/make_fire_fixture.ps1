# Generates the synthetic M3.30 fixture (loose project files): stock fire effect.
#   flow:  16x16 constant RG direction r=224, g=127 (+x flow), b=0, a=255
#   noise: 16x16 tiled noise r=((3x+5y)%16)*17, g=((2x+7y)%16)*17, b=((x+y)%16)*17, a=255
#   layer: 16x16 non-linear RGB pattern, a=255, size 24x24 at world (32,18)
#           r=(17x+29y+13xy)%256, g=(11x+7y+23xy)%256, b=(37x+19y+5xy)%256
#   fire:  speed 0.5, alpha 0.8, threshold 0.0, feather 0.5, scale 2.0, distortion 2.0,
#          colorstart "1 0.25 0", colorend "1 0.8 0",
#          combos BLENDMODE=0 REFRACT=1,
#          textures [null, "materials/flow.tex", "materials/noise.tex"]
# Output: tests/fixtures/we-fire/
# Usage:  pwsh -File tools/make_fire_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-fire"
}
function New-PngBytes([int]$w, [int]$h, [scriptblock]$pix) {
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    for ($y = 0; $y -lt $h; $y++) {
        for ($x = 0; $x -lt $w; $x++) {
            $bmp.SetPixel($x, $y, [System.Drawing.Color]::FromArgb(255, (& $pix $x $y 0), (& $pix $x $y 1), (& $pix $x $y 2)))
        }
    }
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    $bytes = $ms.ToArray()
    $ms.Dispose()
    return $bytes
}
function New-EmbeddedTex([byte[]]$payload, [uint32]$freeFmt, [int]$w, [int]$h) {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXV0005")); $bw.Write([byte]0)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXI0001")); $bw.Write([byte]0)
    $bw.Write([uint32]0) # format RGBA8888
    $bw.Write([uint32]0) # flags: linear filtering
    $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]0)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXB0003")); $bw.Write([byte]0)
    $bw.Write([uint32]1) # image count
    $bw.Write([uint32]$freeFmt) # 13 = PNG (FreeImage id)
    $bw.Write([uint32]1) # mip count
    $bw.Write([uint32]$w); $bw.Write([uint32]$h)
    $bw.Write([uint32]0); $bw.Write([uint32]0) # is_lz4, decompressed size
    $bw.Write([uint32]$payload.Length)
    $bw.Write($payload)
    $bw.Flush()
    $bytes = $ms.ToArray()
    $ms.Dispose()
    return $bytes
}
$layer = New-PngBytes 16 16 { param($x,$y,$c)
    if ($c -eq 0) { (17 * $x + 29 * $y + 13 * $x * $y) % 256 }
    elseif ($c -eq 1) { (11 * $x + 7 * $y + 23 * $x * $y) % 256 }
    else { (37 * $x + 19 * $y + 5 * $x * $y) % 256 } }
$flow = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { 224 } elseif ($c -eq 1) { 127 } else { 0 } }
$noise = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { ((3 * $x + 5 * $y) % 16) * 17 } elseif ($c -eq 1) { ((2 * $x + 7 * $y) % 16) * 17 } else { (($x + $y) % 16) * 17 } }
$layerTex = New-EmbeddedTex $layer 13 16 16
$flowTex = New-EmbeddedTex $flow 13 16 16
$noiseTex = New-EmbeddedTex $noise 13 16 16
$layerMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/ramp.tex"] } ] }'
$layerModel = '{ "autosize": true, "material": "materials/ramp.json" }'
$fxDef = '{ "name": "fire", "passes": [ { "material": "materials/effects/fire.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "plate", "image": "models/ramp.json", "origin": "32 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fire/effect.json", "passes": [ {
        "combos": { "BLENDMODE": 0, "REFRACT": 1 },
        "constantshadervalues": {
          "speed": 0.5,
          "alpha": 0.8,
          "threshold": 0.0,
          "feather": 0.5,
          "scale": 2.0,
          "distortion": 2.0,
          "colorstart": "1 0.25 0",
          "colorend": "1 0.8 0"
        }, "textures": [null, "materials/flow.tex", "materials/noise.tex"] } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock fire effect fixture" }'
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
Write-Text "models/ramp.json" $layerModel
Write-Text "materials/ramp.json" $layerMat
Write-Bin "materials/ramp.tex" $layerTex
Write-Bin "materials/flow.tex" $flowTex
Write-Bin "materials/noise.tex" $noiseTex
Write-Text "effects/fire/effect.json" $fxDef
Write-Output ("wrote fire fixture in " + $OutDir)
