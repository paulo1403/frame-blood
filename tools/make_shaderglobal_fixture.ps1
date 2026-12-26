# Generates the synthetic M3.4k fixture (loose project files): preprocessor object-like
# #define macros + file-scope const declarations in the custom shader subset.
#   effect effects/fxglobal (name fxglobal) -> shaders/fxglobal.frag:
#     #define TAU 6.2831853, #define HALF 0.5, #define GAIN 2.0
#     const float PI = 3.14159265; const vec3 WEIGHTS = vec3(0.3, 0.5, 0.2);
#     const vec2 OFFSET = vec2(0.25, 1.0);
#     float weightSum(vec3 c) { return dot(c, WEIGHTS); }  (helper reads a file-scope const)
#     main: ang = cos(PI*HALF) + sin(PI*HALF) + cos(TAU) = 2.0;
#           w = weightSum(c.rgb) = 0.3*0.1 + 0.5*0.1 + 0.2*0.05 = 0.09;
#           f = ang + OFFSET.x + OFFSET.y*0.5 + w*GAIN + u_Phase*HALF = 2 + 0.75 + 0.18 + 0.25 = 3.18
#     layer (0.1,0.1,0.05) * 3.18 = (0.318, 0.318, 0.159) = (81, 81, 41).
#   layer glob @ world (32,18) size 8x8 color 0.1 0.1 0.05.
# Output: tests/fixtures/we-shaderglobal/
# Usage:  pwsh -File tools/make_shaderglobal_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shaderglobal"
}
$frag = @'
#define TAU 6.2831853
#define HALF 0.5
#define GAIN 2.0

uniform sampler2D g_Texture0;
uniform float u_Phase;
varying vec2 v_TexCoord;

const float PI = 3.14159265;
const vec3 WEIGHTS = vec3(0.3, 0.5, 0.2);
const vec2 OFFSET = vec2(0.25, 1.0);

float weightSum(vec3 c) {
    return dot(c, WEIGHTS);
}

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float ang = cos(PI * HALF) + sin(PI * HALF) + cos(TAU);
    float w = weightSum(c.rgb);
    float f = ang + OFFSET.x + OFFSET.y * 0.5 + w * GAIN + u_Phase * HALF;
    gl_FragColor = vec4(c.rgb * f, c.a);
}
'@
$fxDef = '{ "name": "fxglobal", "passes": [ { "shader": "shaders/fxglobal.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "glob", "solid": true, "origin": "32 18 0", "size": "8 8", "color": "0.1 0.1 0.05", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxglobal/effect.json", "passes": [ { "constantshadervalues": { "u_Phase": 0.5 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic shader const/macro fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/fxglobal/effect.json" $fxDef
Write-Text "shaders/fxglobal.frag" $frag
Write-Output ("wrote shader global fixture in " + $OutDir)
