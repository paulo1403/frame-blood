# Generates the synthetic M3.4e fixture (loose project files): GLSL-subset loops + local
# fixed-size arrays + scalar casts in a custom shader pass.
#   effect effects/fxloop (name fxloop) -> shaders/fxloop.frag:
#     uniform float u_Spread (0.05); local "float weights[3]" = 0.25, 0.5, 0.25;
#     for (int i = -1; i <= 1; i++) { w = weights[i + 1]; off = vec2(float(i) * u_Spread, 0.0);
#       sum = sum + texture2D(g_Texture0, v_TexCoord + off).rgb * w; }
#   layer loop @ world (32,18) size 10x8 color 0.8 0.4 0.2:
#     center pixel (32,18): all 3 taps inside -> (204,102,51)
#     right-edge pixel (35,18): +spread tap leaves the layer -> 0.75 * c -> (153,76,38)
# Output: tests/fixtures/we-shaderloop/
# Usage:  pwsh -File tools/make_shaderloop_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shaderloop"
}
$frag = @'
uniform sampler2D g_Texture0;
uniform float u_Spread;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    vec3 sum = vec3(0.0, 0.0, 0.0);
    float weights[3];
    weights[0] = 0.25;
    weights[1] = 0.5;
    weights[2] = 0.25;
    for (int i = -1; i <= 1; i++) {
        float w = weights[i + 1];
        vec2 off = vec2(float(i) * u_Spread, 0.0);
        sum = sum + texture2D(g_Texture0, v_TexCoord + off).rgb * w;
    }
    gl_FragColor = vec4(sum, c.a);
}
'@
$fxDef = '{ "name": "fxloop", "passes": [ { "shader": "shaders/fxloop.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "loop", "solid": true, "origin": "32 18 0", "size": "10 8", "color": "0.8 0.4 0.2", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxloop/effect.json", "passes": [ { "constantshadervalues": { "u_Spread": 0.05 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic shader loop/array fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/fxloop/effect.json" $fxDef
Write-Text "shaders/fxloop.frag" $frag
Write-Output ("wrote shader loop fixture in " + $OutDir)
