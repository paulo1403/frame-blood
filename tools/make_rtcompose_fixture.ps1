# Generates the synthetic M3.8b fixture (loose project files): _rt_FullFrameBuffer snapshot
# (composelayer) semantics — capture of everything drawn before, redrawn through the layer.
#   [0] solid red fullscreen          -> whole canvas (255,0,0)
#   [1] composelayer snapshot, color "0.5 1 1", size 32x36 at world (32,18)
#       -> left half becomes tinted snapshot (128,0,0); right half untouched (255,0,0)
#   [2] solid blue 8x8 at world (40,18) -> pure blue (0,0,255), drawn after the snapshot
# Output: tests/fixtures/we-rtcompose/
# Usage:  pwsh -File tools/make_rtcompose_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-rtcompose"
}
$mat = '{ "passes": [ { "shader": "composelayer", "blending": "translucent", "textures": ["_rt_FullFrameBuffer"] } ] }'
$model = '{ "autosize": true, "material": "materials/comp.json" }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "red", "solid": true, "origin": "32 18 0", "size": "64 36", "color": "1 0 0", "alpha": 1.0, "visible": true },
    { "id": 2, "name": "comp", "image": "models/comp.json", "origin": "32 18 0", "size": "32 36", "color": "0.5 1 1", "alpha": 1.0, "visible": true },
    { "id": 3, "name": "blue", "solid": true, "origin": "40 18 0", "size": "8 8", "color": "0 0 1", "alpha": 1.0, "visible": true }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic _rt_FullFrameBuffer snapshot fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "models/comp.json" $model
Write-Text "materials/comp.json" $mat
Write-Output ("wrote rtcompose fixture in " + $OutDir)
