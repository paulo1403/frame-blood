# Generates synthetic M3.58 fixture (loose project files): Workshop-style custom shader effect
# via material indirection + .frag/.vert + #include prelude + combo, rendering a known pattern.
# Output: tests/fixtures/we-wshader1/
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-wshader1"
}
$frag = @'
#include "common.h"

uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
#if MODE == 1
    float l = dot(c.rgb, vec3(0.299, 0.587, 0.114));
    gl_FragColor = vec4(vec3(l), c.a);
#else
    gl_FragColor = vec4(c.rgb * u_Amount, c.a);
#endif
}
'@
$effectJson = '{ "name": "wshader", "passes": [ { "material": "materials/wshader/effect.json" } ] }'
$materialJson = '{ "passes": [ { "shader": "wshader", "blending": "normal" } ] }'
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
      "effects": [ { "file": "effects/wshader/effect.json", "passes": [ { "combos": { "MODE": 0 }, "constantshadervalues": { "u_Amount": 0.5 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic workshop shader fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/wshader/effect.json" $effectJson
Write-Text "materials/wshader/effect.json" $materialJson
Write-Text "shaders/wshader.frag" $frag
Write-Output ("wrote workshop shader fixture in " + $OutDir)
