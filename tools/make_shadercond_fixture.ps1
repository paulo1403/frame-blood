# Generates the synthetic M3.4m fixture (loose project files): preprocessor conditionals
# (#if/#ifdef/#ifndef/#elif/#else/#endif, defined()) + function-like macros in a custom shader.
#   effect effects/fxcond (name fxcond) -> shaders/fxcond.frag:
#     #define USE_TINT 1, #define LEVEL 3
#     #define GAIN(x) ((x) * 2.0), #define ADD(a, b) ((a) + (b))
#     #if defined(USE_TINT) && LEVEL >= 3 -> TINT = 0.5 (else 0.0)
#     #ifdef MISSING_FEATURE -> MISSING_K = 7.0
#     #elif LEVEL >= 3 -> K = 1.25
#     #else -> K = 0.0
#     #ifndef MISSING_FEATURE -> helper extra() returns 0.25
#     main: g = GAIN(0.5) = 1.0; a = ADD(TINT, K) = 1.75; e = extra() = 0.25;
#           f = g + a + e + u_Amount (0.25) = 3.25; layer (0.1,0.1,0.05) * 3.25
#           = (0.325, 0.325, 0.1625) = (83, 83, 41).
#   layer cond centered at world (32,18) size 8x8 color 0.1 0.1 0.05.
# Output: tests/fixtures/we-shadercond/
# Usage:  pwsh -File tools/make_shadercond_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shadercond"
}
$frag = @'
#define USE_TINT 1
#define LEVEL 3
#define GAIN(x) ((x) * 2.0)
#define ADD(a, b) ((a) + (b))

uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec2 v_TexCoord;

#if defined(USE_TINT) && LEVEL >= 3
const float TINT = 0.5;
#else
const float TINT = 0.0;
#endif

#ifdef MISSING_FEATURE
const float K = 7.0;
#elif LEVEL >= 3
const float K = 1.25;
#else
const float K = 0.0;
#endif

#ifndef MISSING_FEATURE
float extra() {
    return 0.25;
}
#endif

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float g = GAIN(0.5);
    float a = ADD(TINT, K);
    float e = 0.0;
#ifndef MISSING_FEATURE
    e = extra();
#endif
    float f = g + a + e + u_Amount;
    gl_FragColor = vec4(c.rgb * f, c.a);
}
'@
$fxDef = '{ "name": "fxcond", "passes": [ { "shader": "shaders/fxcond.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "cond", "solid": true, "origin": "32 18 0", "size": "8 8", "color": "0.1 0.1 0.05", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxcond/effect.json", "passes": [ { "constantshadervalues": { "u_Amount": 0.25 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic shader preprocessor fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/fxcond/effect.json" $fxDef
Write-Text "shaders/fxcond.frag" $frag
Write-Output ("wrote shader cond fixture in " + $OutDir)
