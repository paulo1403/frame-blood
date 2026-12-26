# Generates the synthetic M3.4d fixture (loose project files): MP4 video texture on a 2D
# image layer. materials/clip.mp4 is a tiny H.264 clip generated with Media Foundation
# (64x64, 10 fps, 12 frames, 100 ms each): frames 0-2 red, 3-5 green, 6-8 blue, 9-11 yellow.
# The material pass references materials/clip.mp4; the scene layer is 16x16 at (32,18).
# Output: tests/fixtures/we-video/ (clip.mp4 itself is a committed binary sample)
# Usage:  pwsh -File tools/make_video_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-video"
}
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "clip", "image": "models/clip.json", "origin": "32 18 0", "size": "16 16", "alpha": 1.0, "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic MP4 video texture fixture" }'
$model = '{ "material": "materials/clip.json", "autosize": false, "width": 64, "height": 64 }'
$mat = '{ "passes": [ { "blending": "normal", "shader": "genericimage2", "textures": ["materials/clip.mp4"], "combos": {}, "constantshadervalues": {} } ] }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "models/clip.json" $model
Write-Text "materials/clip.json" $mat
if (-not (Test-Path (Join-Path $OutDir "materials/clip.mp4"))) {
    Write-Output "note: materials/clip.mp4 not found; copy the committed sample there"
}
Write-Output ("wrote video fixture in " + $OutDir)
