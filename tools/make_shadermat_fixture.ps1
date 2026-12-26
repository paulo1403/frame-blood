# Generates the synthetic M3.4h fixture (loose project files): mat2 matrix type in the
# custom shader subset (constructors, m * vec, vec * m, m * m, m[i] column access).
#   effect effects/fxmat (name fxmat) -> shaders/fxmat.frag:
#     u_Angle = pi/2 -> rot = mat2(cos,sin,-sin,cos) = [[0,-1],[1,0]];
#     sc = mat2(vec2(2,0), vec2(0,0.5)) = diag(2,0.5); m = rot * sc = [[0,-0.5],[2,0]];
#     p = (1,1): m*p = (-0.5,2); p*m = (2,-0.5); m[0] = (0,2); m[1] = (-0.5,0);
#     factor = sum of all 8 components = 4.5 -> layer (0.1,0.05,0.025) -> (0.45,0.225,0.1125) = (115,57,29).
#   layer mat @ world (32,18) size 8x8 color 0.1 0.05 0.025.
# Output: tests/fixtures/we-shadermat/
# Usage:  pwsh -File tools/make_shadermat_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shadermat"
}
$frag = @'
uniform sampler2D g_Texture0;
uniform float u_Angle;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float cs = cos(u_Angle);
    float sn = sin(u_Angle);
    mat2 rot = mat2(cs, sn, -sn, cs);
    mat2 sc = mat2(vec2(2.0, 0.0), vec2(0.0, 0.5));
    mat2 m = rot * sc;
    vec2 p = vec2(1.0, 1.0);
    vec2 a = m * p;
    vec2 b = p * m;
    vec2 c0 = m[0];
    vec2 c1 = m[1];
    float factor = a.x + a.y + b.x + b.y + c0.x + c0.y + c1.x + c1.y;
    gl_FragColor = vec4(c.rgb * factor, c.a);
}
'@
$fxDef = '{ "name": "fxmat", "passes": [ { "shader": "shaders/fxmat.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "mat", "solid": true, "origin": "32 18 0", "size": "8 8", "color": "0.1 0.05 0.025", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxmat/effect.json", "passes": [ { "constantshadervalues": { "u_Angle": 1.5707963 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic shader mat2 fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/fxmat/effect.json" $fxDef
Write-Text "shaders/fxmat.frag" $frag
Write-Output ("wrote shader mat fixture in " + $OutDir)
