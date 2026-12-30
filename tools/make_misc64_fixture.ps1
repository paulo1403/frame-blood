# Generates the synthetic M3.64 fixture (loose project files): exercises the remaining small diagnostics.
#   - general.orthogonalprojection auto:true with null dims -> default 1920? no, 64x36 via scene? We use auto and expect default handling.
# Actually use explicit 64x36 to match compose size. To exercise ortho fallback, set auto:true and null dims.
#   - container object (no image/solid) referenced as parent -> accepted silently.
#   - material pass blending "additive" -> accepted (no diag).
# Clear "0.1 0.2 0.3" (R26 G51 B77).
# Output: tests/fixtures/we-misc64/
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-misc64"
}
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic M3.64 misc fixture" }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "auto": true, "width": null, "height": null }
  },
  "objects": [
    { "id": 10, "name": "container", "origin": "0 0 0", "visible": true },
    { "id": 11, "name": "child", "parent": 10, "image": "models/box.json", "origin": "0 0 0", "size": "4 4", "color": "1 0 0", "alpha": 1.0, "visible": true }
  ]
}
'@
$box = '{ "autosize": true, "material": "materials/flat.json" }'
$flatMat = '{ "passes": [ { "shader": "flat", "blending": "additive", "cullmode": "nocull", "depthtest": "disabled", "depthwrite": "disabled" } ] }'
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "models/box.json" $box
Write-Text "materials/flat.json" $flatMat
Write-Output ("wrote misc64 fixture in " + $OutDir)
