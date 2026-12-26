# Generates the synthetic M3.4a fixture (loose project files): clean-room custom GLSL-subset
# post-effect shaders (effects/fxone, effects/fxtwo -> shaders/fxone.frag, fxtwo.frag).
#   one @ world (16,18) 4x8 color 0.8 0.6 0.4, fxone (uniform vec4 u_Tint, float u_Amount):
#     luma of c; col = mix(c, vec3(l), Amount); col = mix(col, u_Tint.rgb * l, Amount*0.5)
#     constants u_Tint="0.2 0.9 0.3 1", u_Amount=0.5 -> (146, 155, 111)
#   two @ world (44,18) 4x8 color 0.9 0.5 0.2, fxtwo (uniform float u_Strength=1):
#     radial vignette v = clamp(1 - length(uv-0.5)*2.8*Strength, 0.15, 1); if (c.a > 0.01)
#     gl_FragColor = vec4(c.rgb*v, c.a) else c -> at (44,18) ~ (104, 58, 23)
# Output: tests/fixtures/we-glslfx/
# Usage:  pwsh -File tools/make_glslfx_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-glslfx"
}
$fxoneFrag = @'
uniform sampler2D g_Texture0;
uniform vec4 u_Tint;
uniform float u_Amount;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    float l = dot(c.rgb, vec3(0.299, 0.587, 0.114));
    vec3 col = mix(c.rgb, vec3(l), u_Amount);
    col = mix(col, u_Tint.rgb * l, u_Amount * 0.5);
    gl_FragColor = vec4(col, c.a);
}
'@
$fxtwoFrag = @'
uniform sampler2D g_Texture0;
uniform float u_Strength;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    vec2 d = v_TexCoord - vec2(0.5, 0.5);
    float r = length(d) * 2.8 * u_Strength;
    float v = clamp(1.0 - r, 0.15, 1.0);
    if (c.a > 0.01) {
        gl_FragColor = vec4(c.rgb * v, c.a);
    } else {
        gl_FragColor = c;
    }
}
'@
$fxoneDef = '{ "name": "fxone", "passes": [ { "shader": "shaders/fxone.frag", "blending": "normal" } ] }'
$fxtwoDef = '{ "name": "fxtwo", "passes": [ { "shader": "shaders/fxtwo.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "one", "solid": true, "origin": "16 18 0", "size": "4 8", "color": "0.8 0.6 0.4", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxone/effect.json", "passes": [ { "constantshadervalues": { "u_Tint": "0.2 0.9 0.3 1", "u_Amount": 0.5 } } ] } ] },
    { "id": 2, "name": "two", "solid": true, "origin": "44 18 0", "size": "4 8", "color": "0.9 0.5 0.2", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxtwo/effect.json", "passes": [ { "constantshadervalues": { "u_Strength": 1.0 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic custom GLSL shader fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-File([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-File "project.json" $projectJson
Write-File "scene.json" $scene
Write-File "effects/fxone/effect.json" $fxoneDef
Write-File "effects/fxtwo/effect.json" $fxtwoDef
Write-File "shaders/fxone.frag" $fxoneFrag
Write-File "shaders/fxtwo.frag" $fxtwoFrag
Write-Output ("wrote custom shader fixture in " + $OutDir)
