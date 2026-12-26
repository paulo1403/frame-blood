# Generates the synthetic M3.4i fixture (loose project files): mat3/mat4 matrix type and
# matrix uniforms (cbuffer rows -> local float3x3/float4x4) in a custom effect pass.
#   effect effects/fxxform (name fxxform) -> shaders/fxxform.frag:
#     uniform mat3 u_Tint;  columns (1,0,0), (0,0.5,0), (0.25,0,0.5)
#     uniform mat4 u_UV;    columns (0.5,0,0,0), (0,0.25,0,0), (0,0,0,0), (0.25,0.5,0,1)
#     q = u_UV * (1,2,0,1) = (0.75,1,0,1)
#     rgb = u_Tint * c.rgb  (c = layer color 0.1 0.1 0.05) = (0.1125, 0.05, 0.025)
#     rot = mat3(0,1,0,-1,0,0,0,0,1); v = rot*c.rgb = (-0.1,0.1,0.05); w = c.rgb*rot = (0.1,-0.1,0.05)
#     m = rot * u_Tint; m[2] = (0,0.25,0.5)
#     vs = (mat3(0.5) * mat3(1.0)) * (4,2,0) = (2,1,0); q2 = (mat4(1.0) * mat4(0.5)) * (4,2,0,0) = (2,1,0,0)
#     factor = q.x + q.y + v.y + w.x + m[2].y + m[2].z + vs.x + q2.x = 6.7
#     output rgb * factor = (0.75375, 0.335, 0.1675) -> (192, 85, 43)
#   layer xform @ world (32,18) size 8x8 color 0.1 0.1 0.05.
# Output: tests/fixtures/we-shaderxform/
# Usage:  pwsh -File tools/make_shaderxform_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shaderxform"
}
$frag = @'
uniform sampler2D g_Texture0;
uniform mat3 u_Tint;
uniform mat4 u_UV;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    vec4 q = u_UV * vec4(1.0, 2.0, 0.0, 1.0);
    vec3 rgb = u_Tint * c.rgb;
    mat3 rot = mat3(0.0, 1.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 1.0);
    vec3 v = rot * c.rgb;
    vec3 w = c.rgb * rot;
    mat3 m = rot * u_Tint;
    mat3 s3 = mat3(0.5);
    mat3 id3 = mat3(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), vec3(0.0, 0.0, 1.0));
    vec3 vs = (s3 * id3) * vec3(4.0, 2.0, 0.0);
    mat4 t4 = mat4(1.0);
    mat4 s4 = mat4(0.5);
    mat4 p4 = t4 * s4;
    vec4 q2 = p4 * vec4(4.0, 2.0, 0.0, 0.0);
    float factor = q.x + q.y + v.y + w.x + m[2].y + m[2].z + vs.x + q2.x;
    gl_FragColor = vec4(rgb * factor, c.a);
}
'@
$fxDef = '{ "name": "fxxform", "passes": [ { "shader": "shaders/fxxform.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "xform", "solid": true, "origin": "32 18 0", "size": "8 8", "color": "0.1 0.1 0.05", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxxform/effect.json", "passes": [ { "constantshadervalues": {
        "u_Tint": [1.0, 0.0, 0.0, 0.0, 0.5, 0.0, 0.25, 0.0, 0.5],
        "u_UV": [0.5, 0.0, 0.0, 0.0, 0.0, 0.25, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.25, 0.5, 0.0, 1.0]
      } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic shader mat3/mat4 fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/fxxform/effect.json" $fxDef
Write-Text "shaders/fxxform.frag" $frag
Write-Output ("wrote shader xform fixture in " + $OutDir)
