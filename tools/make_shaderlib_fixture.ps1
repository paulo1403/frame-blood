# Generates the synthetic M3.4g fixture (loose project files): uniform arrays and extended
# shader math builtins in a custom effect pass.
#   effect effects/fxlib (name fxlib) -> shaders/fxlib.frag:
#     uniform float u_Kernel[3] from constantshadervalues [0.1, 0.2, 0.3];
#     k = sum(u_Kernel[i] * (i+1)) = 0.1 + 0.4 + 0.9 = 1.4;
#     math checks each evaluate to 1.0: atan(1,1), atan(1), normalize(3,4,0).x/0.6,
#     distance(0,n)=1, reflect((1,-1,0),(0,1,0)).x=1, exp/exp2, log/log2, mod(7.5,2)/1.5,
#     sign(-3)^2, round(1.6)/2, cos(tan(0))+sin(0), acos(1)+asin(0)+1.
#   layer lib @ world (32,18) 8x8 color 0.4 0.3 0.2 -> (0.56,0.42,0.28) = (143,107,71)
# Output: tests/fixtures/we-shaderlib/
# Usage:  pwsh -File tools/make_shaderlib_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shaderlib"
}
$frag = @'
uniform sampler2D g_Texture0;
uniform float u_Kernel[3];
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float k = 0.0;
    for (int i = 0; i < 3; i++) {
        k += u_Kernel[i] * float(i + 1);
    }
    float at1 = atan(1.0, 1.0) * 4.0 / 3.14159265358979;
    float at2 = atan(1.0) * 4.0 / 3.14159265358979;
    vec3 n = normalize(vec3(3.0, 4.0, 0.0));
    float dist = distance(vec3(0.0, 0.0, 0.0), n);
    vec3 rf = reflect(vec3(1.0, -1.0, 0.0), vec3(0.0, 1.0, 0.0));
    float ex = exp(0.0) * exp2(2.0) / 4.0;
    float lg = log(1.0) + log2(8.0) / 3.0;
    float md = mod(7.5, 2.0) / 1.5;
    float sg = sign(-3.0) * sign(-3.0);
    float rd = round(1.6) / 2.0;
    float tn = cos(tan(0.0)) + sin(0.0);
    float ac = acos(1.0) + asin(0.0) + 1.0;
    float factor = k * at1 * at2 * n.x / 0.6 * dist * rf.x * ex * lg * md * sg * rd * tn * ac;
    gl_FragColor = vec4(c.rgb * factor, c.a);
}
'@
$fxDef = '{ "name": "fxlib", "passes": [ { "shader": "shaders/fxlib.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "lib", "solid": true, "origin": "32 18 0", "size": "8 8", "color": "0.4 0.3 0.2", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxlib/effect.json", "passes": [ { "constantshadervalues": { "u_Kernel": [0.1, 0.2, 0.3] } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic shader uniform-array/math fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/fxlib/effect.json" $fxDef
Write-Text "shaders/fxlib.frag" $frag
Write-Output ("wrote shader lib fixture in " + $OutDir)
