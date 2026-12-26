# Generates the synthetic M3.2m audio reactivity fixture (loose project files):
# solid bars whose color scripts read audio.bass / audio.mid / audio.treble /
# engine.audio.level / audio["..."] (fed via fb_win_scene_audio_feed in selftests or
# WASAPI loopback in the live host).
#
# Output: tests/fixtures/we-audio/
# Usage:  pwsh -File tools/make_audio_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-audio"
}
$utf8 = New-Object System.Text.UTF8Encoding($false)

$projectJson = @'
{
  "type": "scene",
  "file": "scene.json",
  "title": "frame-blood synthetic audio reactivity fixture"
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
    { "id": 1, "name": "bass-bar", "solid": true, "origin": "10 18 0", "size": "6 6", "alpha": 1.0, "visible": true,
      "color": { "value": "0 0 0", "script": "export function update(value) { return [audio.bass, 0.1, 0.1]; }" } },
    { "id": 2, "name": "mid-bar", "solid": true, "origin": "32 18 0", "size": "6 6", "alpha": 1.0, "visible": true,
      "color": { "value": "0 0 0", "script": "export function update(value) { return [0.1, audio.mid, 0.1]; }" } },
    { "id": 3, "name": "treble-bar", "solid": true, "origin": "54 18 0", "size": "6 6", "alpha": 1.0, "visible": true,
      "color": { "value": "0 0 0", "script": "export function update(value) { return [0.1, 0.1, audio.treble]; }" } },
    { "id": 4, "name": "lvl-bar", "solid": true, "origin": "32 6 0", "size": "6 6", "alpha": 1.0, "visible": true,
      "color": { "value": "0 0 0", "script": "export function update(value) { return [engine.audio.level, engine.audio.level, engine.audio.level]; }" } },
    { "id": 5, "name": "key-bar", "solid": true, "origin": "10 6 0", "size": "6 6", "alpha": 1.0, "visible": true,
      "color": { "value": "0 0 0", "script": "export function update(value) { return [audio[\"bass\"], audio[\"mid\"], audio[\"treble\"]]; }" } }
  ]
}
'@

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($sceneJson))
Write-Output ("wrote audio fixture in " + $OutDir)
