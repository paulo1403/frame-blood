# Generates the synthetic M3.21 fixture (loose project files): stock vhs effect.
#   layer: 16x16 RGB ramp r=x*17, g=y*17, b=((x+y)%16)*17, a=255, size 24x24 at world (32,18)
#   noise: 16x16 tiled noise r=((3x+5y)%16)*17, g=((2x+7y)%16)*17, b=((x+y)%16)*17, a=255
#   mask:  16x16 r=x*17 (horizontal gradient), g=b=0, a=255
#   vhs: strength 1.0, scale 0.5, chromatic 0.6, artifacts 3, distortionstrength 2.0,
#        distortionspeed 0.5625, distortionwidth 2.0, tracking 1.5,
#        combos BLENDMODE=12 GREYSCALE=0 INVERTARTIFACTS=1 (mask from textures[2], as in corpus),
#        textures [null, "materials/noise.tex", "materials/mask.tex"]
# Output: tests/fixtures/we-vhs/
# Usage:  pwsh -File tools/make_vhs_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-vhs"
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
$ramp = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { $x * 17 } elseif ($c -eq 1) { $y * 17 } else { (($x + $y) % 16) * 17 } }
$noise = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { ((3 * $x + 5 * $y) % 16) * 17 } elseif ($c -eq 1) { ((2 * $x + 7 * $y) % 16) * 17 } else { (($x + $y) % 16) * 17 } }
$mask = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { $x * 17 } else { 0 } }
$rampTex = New-EmbeddedTex $ramp 13 16 16
$noiseTex = New-EmbeddedTex $noise 13 16 16
$maskTex = New-EmbeddedTex $mask 13 16 16
$rampMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/ramp.tex"] } ] }'
$rampModel = '{ "autosize": true, "material": "materials/ramp.json" }'
$fxDef = '{ "name": "vhs", "passes": [ { "material": "materials/effects/vhs.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "sky", "image": "models/ramp.json", "origin": "32 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/vhs/effect.json", "passes": [ {
        "combos": { "BLENDMODE": 12, "GREYSCALE": 0, "INVERTARTIFACTS": 1 },
        "constantshadervalues": {
          "strength": 1.0,
          "scale": 0.5,
          "chromatic": 0.6,
          "artifacts": 3.0,
          "distortionstrength": 2.0,
          "distortionspeed": 0.5625,
          "distortionwidth": 2.0,
          "tracking": 1.5
        }, "textures": [null, "materials/noise.tex", "materials/mask.tex"] } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock vhs effect fixture" }'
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
Write-Text "models/ramp.json" $rampModel
Write-Text "materials/ramp.json" $rampMat
Write-Bin "materials/ramp.tex" $rampTex
Write-Bin "materials/noise.tex" $noiseTex
Write-Bin "materials/mask.tex" $maskTex
Write-Text "effects/vhs/effect.json" $fxDef
Write-Output ("wrote vhs fixture in " + $OutDir)
