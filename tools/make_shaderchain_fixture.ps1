# Generates the synthetic M3.4c fixture (loose project files): multi-pass custom GLSL-subset
# shader chain with multiple samplers (extra mask texture).
#   effect effects/fxchain (name fxchain):
#     pass 0 shaders/fxpass1.frag: uniform float u_Gain (1.5): gl_FragColor = vec4(c.rgb*u_Gain, c.a)
#     pass 1 shaders/fxpass2.frag: uniforms sampler2D g_Texture0 (pass 0 output), sampler2D
#       g_Texture1 (materials/mask.tex), float u_Mix (0.5):
#       col = mix(c.rgb, m.rgb, u_Mix * m.a); gl_FragColor = vec4(col, c.a)
#     mask.tex 2x2 RGBA: TL(1,0,0,1) TR(0,1,0,1) BL(0,0,1,1) BR(1,1,0,1)
#   layer chain @ world (32,18) 12x6 color 0.8 0.4 0.2:
#     pass0 -> (1.0,0.6,0.3) clamped; pass1 bilinear mask at uv (0.5078,0.5139) ~ (0.5009,0.5156,
#     0.2556,1) -> final ~(191,142,71); transparent background stays clear.
# Output: tests/fixtures/we-shaderchain/
# Usage:  pwsh -File tools/make_shaderchain_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shaderchain"
}
function U32([uint32]$v) { return [BitConverter]::GetBytes($v) }
function Magic9([string]$m) {
    $b = New-Object byte[] 9
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes($m), $b, 8)
    return $b
}
function Put([System.IO.MemoryStream]$ms, [byte[]]$bytes) { $ms.Write($bytes, 0, $bytes.Length) }
$utf8 = New-Object System.Text.UTF8Encoding($false)

# mask.tex: 2x2 opaque RGBA8888, TEXB0001.
$ms = New-Object System.IO.MemoryStream
Put $ms (Magic9 "TEXV0005"); Put $ms (Magic9 "TEXI0001")
Put $ms (U32 0); Put $ms (U32 0)
Put $ms (U32 2); Put $ms (U32 2); Put $ms (U32 2); Put $ms (U32 2); Put $ms (U32 0)
Put $ms (Magic9 "TEXB0001")
Put $ms (U32 1); Put $ms (U32 1); Put $ms (U32 2); Put $ms (U32 2)
$raw = [byte[]]@(
    255, 0, 0, 255,    0, 255, 0, 255,
    0, 0, 255, 255,    255, 255, 0, 255
)
Put $ms (U32 $raw.Length); Put $ms $raw
$maskTex = $ms.ToArray()

$pass1 = @'
uniform sampler2D g_Texture0;
uniform float u_Gain;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    gl_FragColor = vec4(c.rgb * u_Gain, c.a);
}
'@
$pass2 = @'
uniform sampler2D g_Texture0;
uniform sampler2D g_Texture1;
uniform float u_Mix;
varying vec2 v_TexCoord;

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    vec4 m = texture2D(g_Texture1, v_TexCoord);
    vec3 col = mix(c.rgb, m.rgb, u_Mix * m.a);
    gl_FragColor = vec4(col, c.a);
}
'@
$fxDef = @'
{
  "name": "fxchain",
  "passes": [
    { "shader": "shaders/fxpass1.frag", "blending": "normal" },
    { "shader": "shaders/fxpass2.frag", "blending": "normal", "textures": { "g_Texture1": "materials/mask.tex" } }
  ]
}
'@
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "chain", "solid": true, "origin": "32 18 0", "size": "12 6", "color": "0.8 0.4 0.2", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxchain/effect.json", "passes": [
        { "constantshadervalues": { "u_Gain": 1.5 } },
        { "constantshadervalues": { "u_Mix": 0.5 } }
      ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic multi-pass custom shader fixture" }'
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/fxchain/effect.json" $fxDef
Write-Text "shaders/fxpass1.frag" $pass1
Write-Text "shaders/fxpass2.frag" $pass2
$texFull = Join-Path $OutDir "materials/mask.tex"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $texFull) | Out-Null
[System.IO.File]::WriteAllBytes($texFull, $maskTex)
Write-Output ("wrote shader chain fixture in " + $OutDir)
