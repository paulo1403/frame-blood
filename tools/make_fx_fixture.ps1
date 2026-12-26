# Generates the synthetic M3.1c effects fixture (loose project files, not a .pkg) used by
# the C selftests: tint + opacity, scroll, blur, brightness and one unsupported effect.
# Everything is original/synthetic; no Wallpaper Engine assets are included.
#
# Output: tests/fixtures/we-fx/ (project.json, scene.json, models/, materials/)
# Usage:  pwsh -File tools/make_fx_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-fx"
}
function U32([uint32]$v) { return [BitConverter]::GetBytes($v) }
function Magic9([string]$m) {
    $b = New-Object byte[] 9
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes($m), $b, 8)
    return $b
}
function Put([System.IO.MemoryStream]$ms, [byte[]]$bytes) { $ms.Write($bytes, 0, $bytes.Length) }
$utf8 = New-Object System.Text.UTF8Encoding($false)

# strip.tex: 2x1 RGBA8888, left red, right blue, nearest sampling (flags 1), TEXB0001.
$ms = New-Object System.IO.MemoryStream
Put $ms (Magic9 "TEXV0005"); Put $ms (Magic9 "TEXI0001")
Put $ms (U32 0); Put $ms (U32 1) # RGBA8888, NO_INTERPOLATION
Put $ms (U32 2); Put $ms (U32 1); Put $ms (U32 2); Put $ms (U32 1); Put $ms (U32 0)
Put $ms (Magic9 "TEXB0001")
Put $ms (U32 1) # image_count
Put $ms (U32 1) # mip_count
Put $ms (U32 2); Put $ms (U32 1)
$payload = [byte[]]@(255, 0, 0, 255, 0, 0, 255, 255)
Put $ms (U32 $payload.Length); Put $ms $payload
$stripTex = $ms.ToArray()

$sceneJson = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "fx-tint-opacity", "solid": true, "origin": "8 28 0", "size": "8 8", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [
        { "file": "effects/tint/effect.json", "visible": true, "passes": [ { "constantshadervalues": { "ui_editor_properties_color": "0.2 1 0.4" } } ] },
        { "file": "effects/opacity/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_opacity": 0.5 } } ] }
      ] },
    { "id": 2, "name": "fx-scroll", "image": "models/strip.json", "origin": "28 28 0", "size": "16 4", "visible": true,
      "effects": [
        { "file": "effects/scroll/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_speed": "1 0", "ui_editor_properties_repeat": "1 1" } } ] }
      ] },
    { "id": 3, "name": "fx-blur", "solid": true, "origin": "46 28 0", "size": "4 4", "color": "1 0 0", "alpha": 1.0, "visible": true,
      "effects": [
        { "file": "effects/blur/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_scale": "0.5 0.5" } } ], "visible": true },
        { "file": "effects/invert/effect.json", "visible": false }
      ] },
    { "id": 4, "name": "fx-unknown", "solid": true, "origin": "56 10 0", "size": "4 4", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/waves/effect.json", "visible": true } ] },
    { "id": 5, "name": "fx-bright", "solid": true, "origin": "8 10 0", "size": "4 4", "color": "0.5 0.5 0.5", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/brightness/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_brightness": {
        "value": 0.5,
        "animation": {
          "options": { "fps": 10, "length": 10, "mode": "loop", "wraploop": false },
          "c0": [
            { "frame": 0, "value": 0.5, "front": { "enabled": false } },
            { "frame": 10, "value": 1.0, "back": { "enabled": false } }
          ] } } } } ] } },
    { "id": 6, "name": "fx-script", "solid": true, "origin": "30 10 0", "size": "4 4", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/brightness/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_brightness": { "value": 0.5, "script": "export function update(value) { return 0.5 + 0.25 * engine.runtime; }" } } } ] } ] }
  ]
}
'@

$stripModel = '{ "material": "materials/strip.json", "autosize": false, "width": 2, "height": 1 }'
$stripMat = '{ "passes": [ { "blending": "normal", "shader": "genericimage2", "textures": ["materials/strip.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic effects fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($sceneJson))
Write-File "models/strip.json" ($utf8.GetBytes($stripModel))
Write-File "materials/strip.json" ($utf8.GetBytes($stripMat))
Write-File "materials/strip.tex" $stripTex
Write-Output ("wrote effects fixture in " + $OutDir)
