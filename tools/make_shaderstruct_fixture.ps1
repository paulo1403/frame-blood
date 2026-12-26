# Generates the synthetic M3.4n fixture (loose project files): struct declarations, nested
# struct fields, struct constructors, member reads/writes and struct-returning helpers in a
# custom shader.
#   effect effects/fxstruct (name fxstruct) -> shaders/fxstruct.frag:
#     struct Pair { float a; float b; };  struct ColorData { vec3 rgb; Pair gain; };
#     ColorData makeData(vec3 c, float k) { return ColorData(c, Pair(k, k * 0.5)); }
#     main (u_Amount = 1.0);
#       d = makeData(c.rgb, 1.0)          -> rgb=(0.1,0.1,0.05), gain=(1.0, 0.5)
#       d.gain.a += 0.25                  -> 1.25
#       d.rgb = d.rgb * (d.gain.a + d.gain.b) -> rgb * 1.75 = (0.175, 0.175, 0.0875)
#       Pair p; p.a = 0.5; p.b = d.gain.b + 0.25 (0.75); d.gain = p;
#       f = d.gain.a + d.gain.b = 1.25; gl_FragColor = vec4(d.rgb * f, c.a)
#       -> (0.21875, 0.21875, 0.109375) = (56, 56, 28).
#   layer struct centered at world (32,18) size 8x8 color 0.1 0.1 0.05.
# Output: tests/fixtures/we-shaderstruct/
# Usage:  pwsh -File tools/make_shaderstruct_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-shaderstruct"
}
$frag = @'
uniform sampler2D g_Texture0;
uniform float u_Amount;
varying vec2 v_TexCoord;

struct Pair {
    float a;
    float b;
};

struct ColorData {
    vec3 rgb;
    Pair gain;
};

ColorData makeData(vec3 c, float k) {
    ColorData d = ColorData(c, Pair(k, k * 0.5));
    return d;
}

void main() {
    vec4 c = texture2D(g_Texture0, v_TexCoord);
    ColorData d = makeData(c.rgb, u_Amount);
    d.gain.a += 0.25;
    d.rgb = d.rgb * (d.gain.a + d.gain.b);
    Pair p;
    p.a = 0.5;
    p.b = d.gain.b + 0.25;
    d.gain = p;
    float f = d.gain.a + d.gain.b;
    gl_FragColor = vec4(d.rgb * f, c.a);
}
'@
$fxDef = '{ "name": "fxstruct", "passes": [ { "shader": "shaders/fxstruct.frag", "blending": "normal" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "struct", "solid": true, "origin": "32 18 0", "size": "8 8", "color": "0.1 0.1 0.05", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/fxstruct/effect.json", "passes": [ { "constantshadervalues": { "u_Amount": 1.0 } } ] } ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic shader struct fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/fxstruct/effect.json" $fxDef
Write-Text "shaders/fxstruct.frag" $frag
Write-Output ("wrote shader struct fixture in " + $OutDir)
