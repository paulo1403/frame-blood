# Generates the synthetic M3.4l fixture (loose project files): real vertex stage in a custom
# effect pass (attribute/gl_Position/varying, position + UV transform via matrix/vector uniforms).
#   effect effects/fxvert (name fxvert) -> vertex shaders/fxvert.vert + fragment shaders/fxvert.frag:
#     VS: gl_Position = vec4(a_Position * u_PosScale + u_PosBias, 0, 1);
#         v_TexCoord  = a_TexCoord * u_UVScale + u_UVBias;
#       u_PosScale = (0.5, 0.5), u_PosBias = (0.5, -0.27777778) -> the quad covers screen x in
#       [32,64) px and y in [14,32) px (right half, middle band of a 64x36 frame).
#       u_UVScale = (0.5, 0.5), u_UVBias = (0.25, 0.25) -> samples source uv in [0.25,0.75]^2.
#     FS: c = texture2D(g_Texture0, v_TexCoord); gl_FragColor = vec4(c.rgb * u_Amount, c.a)
#       with u_Amount = 2.0.
#   layer vert centered at world (32,18) size 8x8 color (0.1, 0.1, 0.05): covers source canvas
#     px x 28..35, py 14..21 (uv x [0.4375,0.5625), y [0.3889,0.6111)) which the VS maps to
#     output px x 44..51, py 19..26: (48,23) -> (0.2, 0.2, 0.1) = (51, 51, 26); (40,20) inside the
#     transformed quad but sampling transparent source -> bg; (16,18) outside the quad -> bg.
# Output: tests/fixtures/we-shadervert/
# Usage:  pwsh -File tools/make_shadervert_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shadervert"
}
$vert = @'
attribute vec2 a_Position;
attribute vec2 a_TexCoord;
uniform vec2 u_PosScale;
uniform vec2 u_PosBias;
uniform vec2 u_UVScale;
uniform vec2 u_UVBias;
varying vec2 v_TexCoord;

void main() {
    gl_Position = vec4(a_Position * u_PosScale + u_PosBias, 0.0, 1.0);
    v_TexCoord = a_TexCoord * u_UVScale + u_UVBias;
}
'@
$frag = @'
uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    gl_FragColor = vec4(c.rgb * u_Amount, c.a);
}
'@
$fxDef = '{ "name": "fxvert", "passes": [ { "vertexshader": "shaders/fxvert.vert", "shader": "shaders/fxvert.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "vert", "solid": true, "origin": "32 18 0", "size": "8 8", "color": "0.1 0.1 0.05", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxvert/effect.json", "passes": [ { "constantshadervalues": {
        "u_PosScale": [0.5, 0.5],
        "u_PosBias": [0.5, -0.27777778],
        "u_UVScale": [0.5, 0.5],
        "u_UVBias": [0.25, 0.25],
        "u_Amount": 2.0
      } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic shader vertex-stage fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/fxvert/effect.json" $fxDef
Write-Text "shaders/fxvert.vert" $vert
Write-Text "shaders/fxvert.frag" $frag
Write-Output ("wrote shader vert fixture in " + $OutDir)
