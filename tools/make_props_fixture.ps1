# Generates the synthetic M3.2l SceneScript context fixture (loose project files):
# project.json userProperties + thisLayer/thisScene in layer, effect and particle override scripts.
# Everything is original/synthetic (solid layers + a 2x2 white dot texture for one particle layer).
#
# Output: tests/fixtures/we-props/
# Usage:  pwsh -File tools/make_props_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-props"
}
function U32([uint32]$v) { return [BitConverter]::GetBytes($v) }
function Magic9([string]$m) {
    $b = New-Object byte[] 9
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes($m), $b, 8)
    return $b
}
function Put([System.IO.MemoryStream]$ms, [byte[]]$bytes) { $ms.Write($bytes, 0, $bytes.Length) }
$utf8 = New-Object System.Text.UTF8Encoding($false)

# dot.tex: 2x2 opaque white RGBA8888, TEXB0001.
$ms = New-Object System.IO.MemoryStream
Put $ms (Magic9 "TEXV0005"); Put $ms (Magic9 "TEXI0001")
Put $ms (U32 0); Put $ms (U32 0)
Put $ms (U32 2); Put $ms (U32 2); Put $ms (U32 2); Put $ms (U32 2); Put $ms (U32 0)
Put $ms (Magic9 "TEXB0001")
Put $ms (U32 1); Put $ms (U32 1); Put $ms (U32 2); Put $ms (U32 2)
$raw = New-Object byte[] 16
for ($i = 0; $i -lt 4; $i++) { $raw[$i * 4 + 0] = 255; $raw[$i * 4 + 1] = 255; $raw[$i * 4 + 2] = 255; $raw[$i * 4 + 3] = 255 }
Put $ms (U32 $raw.Length); Put $ms $raw
$dotTex = $ms.ToArray()

$projectJson = @'
{
  "type": "scene",
  "file": "scene.json",
  "title": "frame-blood synthetic SceneScript context fixture",
  "general": {
    "properties": {
      "accent": { "value": "240 30 30" },
      "spark": { "value": "30 240 250" },
      "boost": { "value": 1.6 }
    }
  }
}
'@

$sceneJson = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "accent-layer", "solid": true, "origin": "6 28 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": "export function update(value) { return [engine.userProperties.accent[0] / 255, userProperties.accent[1] / 255, userProperties.accent[2] / 255]; }" } },
    { "id": 2, "name": "bound-layer", "solid": true, "origin": "16 28 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": "export function update(value) { return [c[0] / 255, c[1] / 255, c[2] / 255]; }",
                 "scriptproperties": { "c": { "value": "255 255 255", "user": "spark" } } } },
    { "id": 3, "name": "thislayer-layer", "solid": true, "size": "4 4", "color": "0.2 1 0.2", "alpha": 1.0, "visible": true,
      "origin": { "value": "26 28 0", "script": "export function update(value) { return [thisLayer.origin[0] + (thisLayer.alpha > 0.5 ? 4 : -50), thisLayer.origin[1], 0]; }" } },
    { "id": 4, "name": "thisscene-layer", "solid": true, "origin": "46 28 0", "size": "4 4", "alpha": 1.0, "visible": true,
      "color": { "value": "1 1 1", "script": "export function update(value) { return [thisScene.width / 640, thisScene.height / 36, 0.5 + Math.min(thisScene.time, 1) * 0.3]; }" } },
    { "id": 5, "name": "fx-prop", "solid": true, "origin": "6 18 0", "size": "4 4", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/brightness/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_brightness": {
        "value": 0.5, "script": "export function update(value) { return userProperties.boost * 0.5; }" } } } ] } ] },
    { "id": 6, "name": "sparkle", "particle": "particles/sparkle.json", "visible": true,
      "instanceoverride": {
        "colorn": { "value": "1 1 1", "script": "export function update(value) { const k = thisScene.width / 64; return [userProperties.spark[0] / 255 * k, userProperties.spark[1] / 255 * k, userProperties.spark[2] / 255 * k]; }" },
        "size": { "value": 1.0, "script": "export function update(value) { return Math.min(userProperties.boost, 2.0); }" }
      } }
  ]
}
'@

$dotMat = '{ "passes": [ { "blending": "translucent", "shader": "genericparticle", "textures": ["materials/dot.tex"], "combos": {}, "constantshadervalues": { "ui_editor_properties_overbright": 1.0 } } ] }'

$sparkleJson = @'
{
  "material": "materials/dot.json",
  "maxcount": 8,
  "starttime": 0,
  "flags": 0,
  "emitter": [ { "name": "boxrandom", "rate": 0, "origin": "52 18 0", "distancemin": "0 0 0", "distancemax": "0.3 0.3 0", "directions": "1 1 0", "instantaneous": 3 } ],
  "initializer": [
    { "name": "lifetimerandom", "min": 5, "max": 5 },
    { "name": "sizerandom", "min": 2.0, "max": 2.0 },
    { "name": "colorrandom", "min": "255 255 255", "max": "255 255 255" }
  ],
  "operator": [ { "name": "movement", "gravity": "0 0 0", "drag": 0 } ],
  "renderer": [ { "name": "sprite" } ]
}
'@

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($sceneJson))
Write-File "materials/dot.json" ($utf8.GetBytes($dotMat))
Write-File "materials/dot.tex" $dotTex
Write-File "particles/sparkle.json" ($utf8.GetBytes($sparkleJson))
Write-Output ("wrote script-context fixture in " + $OutDir)
