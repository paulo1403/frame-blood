# Generates the synthetic M3.28 fixture (loose project files): stock nitro effect.
#   layer: 16x16 flat gray RGB (128,128,128), a=255, size 24x24 at world (32,18)
#   noise: 16x16 tiled noise r=((3x+5y)%16)*17, g=((2x+7y)%16)*17, b=((x+y)%16)*17, a=255
#   mask:  16x16 r=x*17 (horizontal gradient), g=b=0, a=255
#   nitro:  multiply 0.8, bounds "0.25 0.4", colorstart "0 0.5 1", colorend "1 1 1",
#           speed "-0.1 0.7 0.1 0" (vec4), scale "1 2" (vec2 string), smoothness 0 (LOD ignored),
#           combos BLENDMODE=22 (glow) WRITEALPHA=0 MASK=1,
#           textures [null, "materials/noise.tex", "materials/mask.tex"]
# Output: tests/fixtures/we-nitro/
# Usage:  pwsh -File tools/make_nitro_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-nitro"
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
$gray = New-PngBytes 16 16 { param($x,$y,$c) 128 }
$noise = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { ((3 * $x + 5 * $y) % 16) * 17 } elseif ($c -eq 1) { ((2 * $x + 7 * $y) % 16) * 17 } else { (($x + $y) % 16) * 17 } }
$mask = New-PngBytes 16 16 { param($x,$y,$c) if ($c -eq 0) { $x * 17 } else { 0 } }
$grayTex = New-EmbeddedTex $gray 13 16 16
$noiseTex = New-EmbeddedTex $noise 13 16 16
$maskTex = New-EmbeddedTex $mask 13 16 16
$grayMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/ramp.tex"] } ] }'
$grayModel = '{ "autosize": true, "material": "materials/ramp.json" }'
$fxDef = '{ "name": "nitro", "passes": [ { "material": "materials/effects/nitro.json" } ] }'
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
      "effects": [ { "file": "effects/nitro/effect.json", "passes": [ {
        "combos": { "BLENDMODE": 22, "WRITEALPHA": 0, "MASK": 1 },
        "constantshadervalues": {
          "multiply": 0.8,
          "bounds": "0.25 0.4",
          "colorstart": "0 0.5 1",
          "colorend": "1 1 1",
          "speed": "-0.1 0.7 0.1 0",
          "scale": "1 2",
          "smoothness": 0
        }, "textures": [null, "materials/noise.tex", "materials/mask.tex"] } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock nitro effect fixture" }'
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
Write-Text "models/ramp.json" $grayModel
Write-Text "materials/ramp.json" $grayMat
Write-Bin "materials/ramp.tex" $grayTex
Write-Bin "materials/noise.tex" $noiseTex
Write-Bin "materials/mask.tex" $maskTex
Write-Text "effects/nitro/effect.json" $fxDef
Write-Output ("wrote nitro fixture in " + $OutDir)
