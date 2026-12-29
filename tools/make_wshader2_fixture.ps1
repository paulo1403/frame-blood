# Generates synthetic M3.59 fixture (loose project files): Workshop-style custom shader effect
# exercising void helper with out param + varying vec4 + float literal suffix.
# Output: tests/fixtures/we-wshader2/
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-wshader2"
}
$frag = @'
#include "common.h"

uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec4 v_TexCoord;

void helper(out float v) {
    v = 0.5f;
}

void main() {
    float v = 0.0;
    helper(v);
    vec4 c = texture2D(g_Texture0, v_TexCoord.xy);
    gl_FragColor = vec4(c.rgb * u_Amount + v, c.a);
}
'@
$effectJson = '{ "name": "wshader2", "passes": [ { "material": "materials/wshader2/effect.json" } ] }'
$materialJson = '{ "passes": [ { "shader": "wshader2", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "wsh", "solid": true, "origin": "16 18 0", "size": "4 8", "color": "0.8 0.6 0.4", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/wshader2/effect.json", "passes": [ { "combos": { "MODE": 0 }, "constantshadervalues": { "u_Amount": 0.5 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "title": "frame-blood synthetic workshop shader 2 fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/wshader2/effect.json" $effectJson
Write-Text "materials/wshader2/effect.json" $materialJson
Write-Text "shaders/wshader2.frag" $frag
Write-Output ("wrote workshop shader 2 fixture in " + $OutDir)
