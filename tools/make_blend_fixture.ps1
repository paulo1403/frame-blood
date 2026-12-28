# Generates the synthetic M3.48 fixture (loose project files): stock blend effect.
# 64x36 ortho, clear "0.1 0.2 0.3" (BGRA 77,51,26).
#   id 10 "refsrc": fullscreen image models/src.json (64x36 alpha mask texture: alpha 0 in
#        the top-left 8x8 texels, opaque white elsewhere), color "0.6 0.3 0.8", alpha 1.
#   id 11 "combref": fullscreen image models/comb.json (same 64x36 alpha mask), color "1 1 1",
#        blend effect textures [null, "_rt_imageLayerComposite_10_a"], BLENDMODE=30 (Tint),
#        multiply 1 -> ApplyBlending(30, albedo=white, blendColors=ref, 1) = ref colour
#        (0.6,0.3,0.8); the transparent corner stays transparent so clear shows through.
#   id 12 "staticblend": 24x24 block image models/pat.json at world (40,18) (screen x 28..52,
#        y 6..30), blend effect textures [null, "materials/blendtex.tex"], BLENDMODE=0 (normal),
#        multiply 0.5 -> ApplyBlending(0, pat, blendtex, 0.5) = mix(pat, blendtex, 0.5).
# Expected pixel values derived independently with calc_blend.js (node oracle of stock
# blend.frag PerformBlend/ApplyBlending on straight colours + clamp-bilinear sampling).
# Output: tests/fixtures/we-blend/
# Usage:  pwsh -File tools/make_blend_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-blend"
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
# Alpha mask texture: transparent top-left 8x8 texels, opaque white elsewhere.
$maskBmp = New-Object System.Drawing.Bitmap 64, 36
for ($y = 0; $y -lt 36; $y++) {
    for ($x = 0; $x -lt 64; $x++) {
        $a = if ($x -lt 8 -and $y -lt 8) { 0 } else { 255 }
        $maskBmp.SetPixel($x, $y, [System.Drawing.Color]::FromArgb($a, 255, 255, 255))
    }
}
$maskMs = New-Object System.IO.MemoryStream
$maskBmp.Save($maskMs, [System.Drawing.Imaging.ImageFormat]::Png)
$maskBmp.Dispose()
$maskPng = $maskMs.ToArray()
$maskMs.Dispose()
$maskTex = New-EmbeddedTex $maskPng 13 64 36
$patPng = New-PngBytes 24 24 { param($x,$y,$c)
    if ($c -eq 0) { ($x * 10 + 20) % 256 }
    elseif ($c -eq 1) { ($y * 10 + 30) % 256 }
    else { (($x + $y) * 6 + 40) % 256 }
}
$patTex = New-EmbeddedTex $patPng 13 24 24
$blPng = New-PngBytes 24 24 { param($x,$y,$c)
    if ($c -eq 0) { ($x * 9 + 5) % 256 }
    elseif ($c -eq 1) { ($y * 11 + 7) % 256 }
    else { ($x * 3 + $y * 5 + 9) % 256 }
}
$blTex = New-EmbeddedTex $blPng 13 24 24
function New-ImgModel([string]$name) {
    return '{ "autosize": true, "material": "materials/' + $name + '.json" }'
}
function New-ImgMat([string]$name) {
    return '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/' + $name + '.tex"] } ] }'
}
$fxDef = '{ "name": "blend", "passes": [ { "material": "materials/effects/blend.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 10, "name": "refsrc", "image": "models/src.json", "origin": "32 18 0", "size": "64 36",
      "color": "0.6 0.3 0.8", "alpha": 1.0, "visible": true },
    { "id": 11, "name": "combref", "image": "models/comb.json", "origin": "32 18 0", "size": "64 36",
      "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/blend/effect.json", "passes": [ {
        "combos": { "BLENDMODE": 30, "NUMBLENDTEXTURES": 1 },
        "constantshadervalues": { "multiply": 1 },
        "textures": [ null, "_rt_imageLayerComposite_10_a" ] } ] } ] },
    { "id": 12, "name": "staticblend", "image": "models/pat.json", "origin": "40 18 0", "size": "24 24",
      "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/blend/effect.json", "passes": [ {
        "combos": { "BLENDMODE": 0, "NUMBLENDTEXTURES": 1 },
        "constantshadervalues": { "multiply": 0.5 },
        "textures": [ null, "materials/blendtex.tex" ] } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock blend effect fixture" }'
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
Write-Text "effects/blend/effect.json" $fxDef
foreach ($n in @("src", "comb", "pat")) {
    Write-Text ("models/" + $n + ".json") (New-ImgModel $n)
    Write-Text ("materials/" + $n + ".json") (New-ImgMat $n)
}
Write-Bin "materials/src.tex" $maskTex
Write-Bin "materials/comb.tex" $maskTex
Write-Bin "materials/pat.tex" $patTex
Write-Bin "materials/blendtex.tex" $blTex
Write-Output ("wrote blend fixture in " + $OutDir)
