# Generates the synthetic M3.4j fixture (loose project files): user-defined functions in the
# custom shader subset (typed helpers with parameters, calls, nested calls, returns).
#   effect effects/fxfunc (name fxfunc) -> shaders/fxfunc.frag:
#     luma(vec3) -> dot weights 0.299/0.587/0.114; tint(vec3,float) -> mix(vec3(luma),c,k);
#     rot2(float) -> mat2(cos,sin,-sin,cos); accum(float) -> for loop sum base + i*0.1;
#     main: t = tint(c.rgb, 0.5), p = rot2(0.5235988) * (1,0) = (0.8660254, 0.5), a = accum(0.5) = 1.1,
#     f = (t.r+t.g+t.b)*0.5 + p.x + p.y + a = 0.133225 + 1.3660254 + 1.1 = 2.5992504;
#     layer (0.1, 0.1, 0.05) -> (0.259925, 0.259925, 0.129963) = (66, 66, 33).
#   layer func @ world (32,18) size 8x8 color 0.1 0.1 0.05.
# Output: tests/fixtures/we-shaderfunc/
# Usage:  pwsh -File tools/make_shaderfunc_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shaderfunc"
}
$frag = @'
uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec2 v_TexCoord;

float luma(vec3 c) {
    return dot(c, vec3(0.299, 0.587, 0.114));
}

vec3 tint(vec3 c, float k) {
    float l = luma(c);
    return mix(vec3(l), c, k);
}

mat2 rot2(float a) {
    float cs = cos(a);
    float sn = sin(a);
    return mat2(cs, sn, -sn, cs);
}

float accum(float base) {
    float s = base;
    for (int i = 1; i <= 3; i++) {
        s += float(i) * 0.1;
    }
    return s;
}

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    vec3 t = tint(c.rgb, u_Amount);
    mat2 r = rot2(0.5235988);
    vec2 p = r * vec2(1.0, 0.0);
    float a = accum(0.5);
    float f = (t.r + t.g + t.b) * 0.5 + p.x + p.y + a;
    gl_FragColor = vec4(c.rgb * f, c.a);
}
'@
$fxDef = '{ "name": "fxfunc", "passes": [ { "shader": "shaders/fxfunc.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "func", "solid": true, "origin": "32 18 0", "size": "8 8", "color": "0.1 0.1 0.05", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxfunc/effect.json", "passes": [ { "constantshadervalues": { "u_Amount": 0.5 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic shader user-function fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/fxfunc/effect.json" $fxDef
Write-Text "shaders/fxfunc.frag" $frag
Write-Output ("wrote shader func fixture in " + $OutDir)
