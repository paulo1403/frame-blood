# Generates the synthetic M3.4f fixture (loose project files): custom shader control flow
# (discard, while, break/continue) + gl_FragCoord.
#   effect effects/fxflow (name fxflow) -> shaders/fxflow.frag:
#     uniform float u_Cutoff (0.5): if (v_TexCoord.x < u_Cutoff) discard;
#     k = 0; n = 0; while (n < 5) { n++; if (n == 2) continue; k += 0.25; if (n == 4) break; }
#     -> k = 0.75; frac = gl_FragCoord.x - floor(gl_FragCoord.x) = 0.5 at pixel centres;
#     gl_FragColor = vec4(c.rgb * k * (frac * 2.0), c.a)
#   layer wide @ world (32,18) size 60x8 color 0.8 0.4 0.2:
#     at 64x36: pixels x < 32 discarded (background), x >= 32 -> 0.75*c = (153,76,38).
# Output: tests/fixtures/we-shaderflow/
# Usage:  pwsh -File tools/make_shaderflow_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shaderflow"
}
$frag = @'
uniform sampler2D g_Texture0;
uniform float u_Cutoff;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    if (v_TexCoord.x < u_Cutoff) {
        discard;
    }
    float k = 0.0;
    int n = 0;
    while (n < 5) {
        n++;
        if (n == 2) {
            continue;
        }
        k += 0.25;
        if (n == 4) {
            break;
        }
    }
    float frac = gl_FragCoord.x - floor(gl_FragCoord.x);
    gl_FragColor = vec4(c.rgb * k * (frac * 2.0), c.a);
}
'@
$fxDef = '{ "name": "fxflow", "passes": [ { "shader": "shaders/fxflow.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "wide", "solid": true, "origin": "32 18 0", "size": "60 8", "color": "0.8 0.4 0.2", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxflow/effect.json", "passes": [ { "constantshadervalues": { "u_Cutoff": 0.5 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic shader control-flow fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/fxflow/effect.json" $fxDef
Write-Text "shaders/fxflow.frag" $frag
Write-Output ("wrote shader flow fixture in " + $OutDir)
