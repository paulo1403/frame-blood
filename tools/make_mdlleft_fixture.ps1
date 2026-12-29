# Generates a synthetic MDLA variant fixture (loose project files):
# MDLV0016 mesh with submesh kind 4 (leftover variant) but no submesh bounds (version-16 variant).
# Unskinned 8x4 quad, solid-red 4x4 texture, clear "0.1 0.2 0.3".
#
# Output: tests/fixtures/we-mdlleft/
# Usage:  pwsh -File tools/make_mdlvar_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-mdlleft"
}
function Magic9([string]$m) {
    $b = New-Object byte[] 9
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes($m), $b, 8)
    return $b
}
function Put([System.IO.MemoryStream]$ms, [byte[]]$bytes) { $ms.Write($bytes, 0, $bytes.Length) }
$utf8 = New-Object System.Text.UTF8Encoding($false)

$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
Put $ms (Magic9 "MDLV0016")
$bw.Write([uint32]0x00000009) # model_flags: pos | uv
$bw.Write([uint32]1)          # material_count
$bw.Write([uint32]1)          # submesh_count
$mat = [Text.Encoding]::UTF8.GetBytes("materials/left.json")
Put $ms $mat; $bw.Write([byte]0)
$bw.Write([uint32]4)          # submesh_kind 4
$bw.Write([uint32]0x00000009) # vertex_flags (version-16 field, no bounds)
$verts = @(
    @(-4.0, -2.0, 0.0, 0.0),
    @( 4.0, -2.0, 1.0, 0.0),
    @( 4.0,  2.0, 1.0, 1.0),
    @(-4.0,  2.0, 0.0, 1.0)
)
$bw.Write([uint32]($verts.Count * 20))
foreach ($v in $verts) {
    $bw.Write([single]$v[0]); $bw.Write([single]$v[1]); $bw.Write([single]0.0)
    $bw.Write([single]$v[2]); $bw.Write([single]$v[3])
}
$idx = @(0, 1, 2, 0, 2, 3)
$bw.Write([uint32]($idx.Count * 2))
foreach ($i in $idx) { $bw.Write([uint16]$i) }
$bw.Flush()
$leftMdl = $ms.ToArray()

# left.tex: 4x4 solid red RGBA8888
$tms = New-Object System.IO.MemoryStream
Put $tms (Magic9 "TEXV0005"); Put $tms (Magic9 "TEXI0001")
$tbw = New-Object System.IO.BinaryWriter($tms)
$tbw.Write([uint32]0); $tbw.Write([uint32]0)
$tbw.Write([uint32]4); $tbw.Write([uint32]4); $tbw.Write([uint32]4); $tbw.Write([uint32]4); $tbw.Write([uint32]0)
Put $tms (Magic9 "TEXB0001")
$tbw.Write([uint32]1); $tbw.Write([uint32]1); $tbw.Write([uint32]4); $tbw.Write([uint32]4)
$raw = New-Object byte[] (4 * 4 * 4)
for ($i = 0; $i -lt $raw.Length; $i += 4) { $raw[$i] = 255; $raw[$i+1] = 0; $raw[$i+2] = 0; $raw[$i+3] = 255 }
$tbw.Write([uint32]$raw.Length); Put $tms $raw; $tbw.Flush()
$leftTex = $tms.ToArray()

$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic mdl variant fixture" }'
$sceneJson = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "var", "image": "models/left.json", "origin": "32 18 0", "visible": true }
  ]
}
'@
$varModel = '{ "puppet": "models/left.mdl", "width": 8, "height": 4 }'
$varMat = '{ "passes": [ { "blending": "translucent", "shader": "genericimage2", "textures": ["materials/left.tex"], "combos": {}, "constantshadervalues": {} } ] }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($sceneJson))
Write-File "models/left.json" ($utf8.GetBytes($varModel))
Write-File "models/left.mdl" $leftMdl
Write-File "materials/left.json" ($utf8.GetBytes($varMat))
Write-File "materials/left.tex" $leftTex
Write-Output ("wrote mdlvar fixture in " + $OutDir + " (mdl " + $leftMdl.Length + " bytes)")
