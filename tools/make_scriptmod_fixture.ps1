# Generates the synthetic M3.3k fixture (loose project files): SceneScript project JS modules
# (import * as X from 'scripts/lib.js' with exported functions/constants and private helpers),
# named helper functions and scene-global scripts (top-level scene.json "scripts") sharing
# `shared` state with layer scripts.
#   scripts/lib.js:
#     export const BASE = 0.5; function scale2(v) { return v * 2; }
#     export function half(v) { return scale2(v) * 0.25; }   // v * 0.5
#     export function factor(t) { const c = Math.cos(t); return BASE * c * c + 0.5; } // 1.0 at t=0
#   scene-global script (top-level "scripts"): init() -> shared.libFactor = Lib.factor(0) (1.0);
#     update() -> shared.fromScene = Lib.half(1.0) (0.5).
#   layer script color: base = Lib.half(1.0) (0.5), f = shared.libFactor (1.0), k = base*f (0.5),
#     s = shared.fromScene (0.5) -> [0.2*k + 0.2, 0.2*s + 0.2, Lib.BASE*0.2] = [0.3, 0.3, 0.1]
#     -> layer color (0.3, 0.3, 0.1) = (77, 77, 26).
#   layer mod centered at world (32,18) size 8x8.
# Output: tests/fixtures/we-scriptmod/
# Usage:  pwsh -File tools/make_scriptmod_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-scriptmod"
}
$lib = @'
export const BASE = 0.5;

function scale2(v) {
    return v * 2;
}

export function half(v) {
    return scale2(v) * 0.25;
}

export function factor(t) {
    const c = Math.cos(t);
    return BASE * c * c + 0.5;
}
'@
$sceneScript = @'
import * as Lib from 'scripts/lib.js';
export function init() {
    shared.libFactor = Lib.factor(0);
}
export function update() {
    shared.fromScene = Lib.half(1.0);
}
'@
$layerScript = @'
import * as Lib from 'scripts/lib.js';
export function update(value) {
    const base = Lib.half(1.0);
    const f = shared.libFactor;
    const k = base * f;
    const s = shared.fromScene;
    return [0.2 * k + 0.2, 0.2 * s + 0.2, Lib.BASE * 0.2];
}
'@
function JsonEscape([string]$s) {
    return ($s -replace '\\', '\\' -replace '"', '\"' -replace "`r`n", '\n' -replace "`n", '\n' -replace "`t", '\t')
}
$layerScriptEsc = JsonEscape $layerScript
$sceneScriptEsc = JsonEscape $sceneScript
$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "scripts": [
    { "script": "$sceneScriptEsc" }
  ],
  "objects": [
    { "id": 1, "name": "mod", "solid": true, "origin": "32 18 0", "size": "8 8", "alpha": 1.0, "visible": true,
      "color": { "value": "0.5 0.5 0.5", "script": "$layerScriptEsc" } }
  ]
}
"@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript user-module + scene-script fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "scripts/lib.js" $lib
Write-Output ("wrote script module fixture in " + $OutDir)
