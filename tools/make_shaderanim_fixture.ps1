# Generates the synthetic M3.4b fixture (loose project files): custom GLSL-subset shader with
# timeline-animated and SceneScript-bound uniforms (constantshadervalues objects).
#   band @ world (16,18) 8x8 color 0.8 0.6 0.4 with effect effects/fxanim:
#     uniform float u_Amount: timeline fps=10 length=10 single, c0 frame0=0.0 -> frame10=1.0
#     uniform float u_Scale : script 0.5 + engine.runtime * 0.5 (value 0.5)
#     uniform vec4  u_Tint  : static "0.2 0.9 0.3 1"
#     shader: col = mix(c.rgb, vec3(l), clamp(u_Amount,0,1)); col *= u_Scale;
#             col = mix(col, u_Tint.rgb, (1-clamp(u_Amount,0,1))*0.25); out = vec4(col, c.a)
#     Expected at pixel (16,18): t=0 -> (89,115,57); t=0.5 -> (127,132,96); t=1.0 -> (162,162,162)
# Output: tests/fixtures/we-shaderanim/
# Usage:  pwsh -File tools/make_shaderanim_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shaderanim"
}
$fxFrag = @'
uniform sampler2D g_Texture0;
uniform float u_Amount;
uniform float u_Scale;
uniform vec4 u_Tint;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float l = dot(c.rgb, vec3(0.299, 0.587, 0.114));
    float a = clamp(u_Amount, 0.0, 1.0);
    vec3 col = mix(c.rgb, vec3(l), a);
    col = col * u_Scale;
    col = mix(col, u_Tint.rgb, (1.0 - a) * 0.25);
    gl_FragColor = vec4(col, c.a);
}
'@
$fxDef = '{ "name": "fxanim", "passes": [ { "shader": "shaders/fxanim.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "band", "solid": true, "origin": "16 18 0", "size": "8 8", "color": "0.8 0.6 0.4", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxanim/effect.json", "passes": [ { "constantshadervalues": {
        "u_Amount": { "value": 0.0,
          "animation": { "options": { "fps": 10, "length": 10, "mode": "single" },
            "c0": [ { "frame": 0, "value": 0.0, "front": { "enabled": false } }, { "frame": 10, "value": 1.0, "back": { "enabled": false } } ] } },
        "u_Scale": { "value": 0.5, "script": "export function update(value) { return 0.5 + engine.runtime * 0.5; }" },
        "u_Tint": "0.2 0.9 0.3 1"
      } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic animated custom shader fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-File "project.json" $projectJson
Write-File "scene.json" $scene
Write-File "effects/fxanim/effect.json" $fxDef
Write-File "shaders/fxanim.frag" $fxFrag
Write-Output ("wrote animated custom shader fixture in " + $OutDir)
