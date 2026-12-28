# Generates the synthetic M3.49 fixture (loose project files): a model JSON
# containing a UTF-8 BOM, a // line comment, a /* */ block comment and a
# trailing comma, pointing at a normal embedded-texture material/model.
# Output: tests/fixtures/we-badjson/
# Usage:  pwsh -File tools/make_badjson_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-badjson"
}
function New-SolidImageBytes([int]$w, [int]$h, [System.Drawing.Imaging.ImageFormat]$fmt, [int]$r, [int]$g, [int]$b) {
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    $gr = [System.Drawing.Graphics]::FromImage($bmp)
    $gr.Clear([System.Drawing.Color]::FromArgb(255, $r, $g, $b))
    $gr.Dispose()
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, $fmt)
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
    $bw.Write([uint32]$freeFmt) # 2 = JPG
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
$jpeg = New-SolidImageBytes 16 16 ([System.Drawing.Imaging.ImageFormat]::Jpeg) 200 80 40
$redTex = New-EmbeddedTex $jpeg 2 16 16
$redMat = '{ "passes": [ { "shader": "genericimage2", "blending": "normal", "textures": ["materials/red.tex"] } ] }'
# model JSON with BOM + // comment + /* */ comment + trailing comma
$modelJson = "/* model wrapper */`r`n{`r`n  // loose json tolerated`r`n  `"autosize`": true,`r`n  `"material`": `"materials/red.json`",`r`n}`r`n"
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "red", "image": "models/red.json", "origin": "24 18 0", "size": "8 8", "color": "1 1 1", "alpha": 1.0, "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic bad-json (tolerant parse) fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
$utf8bom = New-Object System.Text.UTF8Encoding($true)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
function Write-TextBom([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8bom)
}
function Write-Bin([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-TextBom "models/red.json" $modelJson
Write-Text "materials/red.json" $redMat
Write-Bin "materials/red.tex" $redTex
Write-Output ("wrote badjson fixture in " + $OutDir)