# Generates the synthetic M3.38 fixture (loose project files): stock xray effect.
#   layer:   16x16 non-linear RGB pattern, a=255, size 24x24 at world (32,18), aspect 1
#            r=((x*x+3y+1)%16)*17, g=((y*y+5x+2)%16)*17, b=((x*y+2x+7y+3)%16)*17
#   blend:   16x16 distinct rgb + varying alpha: r=x*17, g=y*17, b=((3x+5y+7)%16)*17, a=x*17
#   sprite:  16x16 white halo with radial alpha: a=round(max(0,1-dist/9)*255), dist from (7.5,7.5)
#   opmask:  16x16 opacity mask: r=((3x+5y+1)%16)*17, g=((7x+y+3)%16)*17, b=((x*5+y*11+2)%16)*17, a=255
#   object 1 "glass": multiply 1.0, size 0.5, combos BLENDMODE=31 (A + B*opacity), OPACITYMASK=1,
#          textures [null, blend, sprite, opmask]
# Output: tests/fixtures/we-xray/
# Usage:  pwsh -File tools/make_xray_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-xray"
}
function New-PngRgba([int]$w, [int]$h, [scriptblock]$pix) {
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    for ($y = 0; $y -lt $h; $y++) {
        for ($x = 0; $x -lt $w; $x++) {
            $r = [int](& $pix $x $y 0)
            $g = [int](& $pix $x $y 1)
            $b = [int](& $pix $x $y 2)
            $a = [int](& $pix $x $y 3)
            $bmp.SetPixel($x, $y, [System.Drawing.Color]::FromArgb($a, $r, $g, $b))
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
$layer = New-PngRgba 16 16 { param($x,$y,$c)
    if ($c -eq 0) { (($x * $x + 3 * $y + 1) % 16) * 17 }
    elseif ($c -eq 1) { (($y * $y + 5 * $x + 2) % 16) * 17 }
    elseif ($c -eq 2) { (($x * $y + 2 * $x + 7 * $y + 3) % 16) * 17 }
    else { 255 } }
$blend = New-PngRgba 16 16 { param($x,$y,$c)
    if ($c -eq 0) { $x * 17 }
    elseif ($c -eq 1) { $y * 17 }
    elseif ($c -eq 2) { ((3 * $x + 5 * $y + 7) % 16) * 17 }
    else { $x * 17 } }
$sprite = New-PngRgba 16 16 { param($x,$y,$c)
    if ($c -lt 3) { 255 }
    else {
        $dx = $x - 7.5; $dy = $y - 7.5
        $d = [Math]::Sqrt($dx * $dx + $dy * $dy)
        $a = [Math]::Max(0.0, 1.0 - $d / 9.0) * 255.0
        [int][Math]::Round($a)
    } }
$opmask = New-PngRgba 16 16 { param($x,$y,$c)
    if ($c -eq 0) { ((3 * $x + 5 * $y + 1) % 16) * 17 }
    elseif ($c -eq 1) { ((7 * $x + $y + 3) % 16) * 17 }
    elseif ($c -eq 2) { (($x * 5 + $y * 11 + 2) % 16) * 17 }
    else { 255 } }
$layerTex = New-EmbeddedTex $layer 13 16 16
$blendTex = New-EmbeddedTex $blend 13 16 16
$spriteTex = New-EmbeddedTex $sprite 13 16 16
$opmaskTex = New-EmbeddedTex $opmask 13 16 16
$layerMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/ramp.tex"] } ] }'
$layerModel = '{ "autosize": true, "material": "materials/ramp.json" }'
$fxDef = '{ "name": "xray", "passes": [ { "material": "materials/effects/xray.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "glass", "image": "models/ramp.json", "origin": "32 18 0", "size": "24 24", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/xray/effect.json", "passes": [ {
        "combos": { "BLENDMODE": 31, "OPACITYMASK": 1 },
        "constantshadervalues": { "multiply": 1.0, "size": 0.5 },
        "textures": [null, "materials/blend.tex", "materials/sprite.tex", "materials/opmask.tex"] } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock xray effect fixture" }'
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
Write-Bin "materials/blend.tex" $blendTex
Write-Bin "materials/sprite.tex" $spriteTex
Write-Bin "materials/opmask.tex" $opmaskTex
Write-Text "effects/xray/effect.json" $fxDef
Write-Output ("wrote xray fixture in " + $OutDir)
