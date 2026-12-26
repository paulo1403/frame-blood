# Generates the synthetic M3.2r fixture (loose project files): MDLV kind-2 channelmap
# submesh (puppettexturechannels subset) overlaid on a skinned puppet.
# MDLV0019 has two submeshes:
#   submesh 0: primary skinned quad-pair (flags 0x01800009), material materials/body.json
#   submesh 1: kind 2 blend-overlay quad (blend_channel_count 1, flags 0x00800021:
#              position + blend indices (rigid bone 0) + uv4 first pair), material
#              materials/overlay.json (solid blue 2x2 texture), local x -5..-1, y -2..2
# MDLS0002 root/hand skeleton (hand default pose translate 3,2); MDLA0005 clip "blink"
# (loop, fps 2, 4 frames): constant bones + extra track 0 weights [0,0,1,1,0] per frame.
#
# Output: tests/fixtures/we-channel/
# Usage:  pwsh -File tools/make_channel_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-channel"
}
function Magic9([string]$m) {
    $b = New-Object byte[] 9
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes($m), $b, 8)
    return $b
}
function Put([System.IO.MemoryStream]$ms, [byte[]]$bytes) { $ms.Write($bytes, 0, $bytes.Length) }
$utf8 = New-Object System.Text.UTF8Encoding($false)

# --- MDLV0019 with 2 submeshes ---
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
Put $ms (Magic9 "MDLV0019")
$bw.Write([uint32]0x01800009); $bw.Write([uint32]1); $bw.Write([uint32]2)
# submesh 0 (primary)
Put $ms ([Text.Encoding]::UTF8.GetBytes("materials/body.json")); $bw.Write([byte]0)
$bw.Write([uint32]0)
for ($i = 0; $i -lt 6; $i++) { $bw.Write([single]0) }
$bw.Write([uint32]0x01800009)
$verts = @(
    @(-6.0,-3.0,0,0.0,1.0), @(0.0,-3.0,0,0.5,1.0), @(0.0,3.0,0,0.5,0.0), @(-6.0,3.0,0,0.0,0.0),
    @(0.0,-3.0,1,0.5,1.0), @(6.0,-3.0,1,1.0,1.0), @(6.0,3.0,1,1.0,0.0), @(0.0,3.0,1,0.5,0.0)
)
$bw.Write([uint32]($verts.Count * 52))
foreach ($v in $verts) {
    $bw.Write([single]$v[0]); $bw.Write([single]$v[1]); $bw.Write([single]0)
    $bw.Write([uint32]$v[2]); $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
    $bw.Write([single]1); $bw.Write([single]0); $bw.Write([single]0); $bw.Write([single]0)
    $bw.Write([single]$v[3]); $bw.Write([single]$v[4])
}
$idx = @(0,1,2, 0,2,3, 4,5,6, 4,6,7)
$bw.Write([uint32]($idx.Count * 2))
foreach ($i in $idx) { $bw.Write([uint16]$i) }
# submesh 1 (kind 2 channelmap overlay)
Put $ms ([Text.Encoding]::UTF8.GetBytes("materials/overlay.json")); $bw.Write([byte]0)
$bw.Write([uint32]2)   # submesh_kind
$bw.Write([uint32]1)   # blend_channel_count
for ($i = 0; $i -lt 6; $i++) { $bw.Write([single]0) }
$bw.Write([uint32]0x00800021) # position | blend indices | texcoord vec4
$och = @(
    @(-5.0,-2.0, 0, 0.0,1.0,0.0,0.0),
    @(-1.0,-2.0, 0, 1.0,1.0,0.0,0.0),
    @(-1.0, 2.0, 0, 1.0,0.0,0.0,0.0),
    @(-5.0, 2.0, 0, 0.0,0.0,0.0,0.0)
)
$bw.Write([uint32]($och.Count * 44))
foreach ($v in $och) {
    $bw.Write([single]$v[0]); $bw.Write([single]$v[1]); $bw.Write([single]0)
    $bw.Write([uint32]$v[2]); $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
    $bw.Write([single]$v[3]); $bw.Write([single]$v[4]); $bw.Write([single]$v[5]); $bw.Write([single]$v[6])
}
$oidx = @(0,1,2, 0,2,3)
$bw.Write([uint32]($oidx.Count * 2))
foreach ($i in $oidx) { $bw.Write([uint16]$i) }
$bw.Flush()
$meshBytes = $ms.ToArray()

# --- MDLS0002 root/hand ---
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
Put $ms (Magic9 "MDLS0002")
$bw.Write([uint32]0); $bw.Write([uint32]2)
$ident = @(1.0,0.0,0.0,0.0, 0.0,1.0,0.0,0.0, 0.0,0.0,1.0,0.0, 0.0,0.0,0.0,1.0)
Put $ms ([Text.Encoding]::UTF8.GetBytes("root")); $bw.Write([byte]0)
$bw.Write([uint32]0); $bw.Write([int32]-1); $bw.Write([uint32]64)
foreach ($f in $ident) { $bw.Write([single]$f) }
Put $ms ([Text.Encoding]::UTF8.GetBytes("{}")); $bw.Write([byte]0)
Put $ms ([Text.Encoding]::UTF8.GetBytes("hand")); $bw.Write([byte]0)
$bw.Write([uint32]0); $bw.Write([int32]0); $bw.Write([uint32]64)
foreach ($f in $ident) { $bw.Write([single]$f) }
Put $ms ([Text.Encoding]::UTF8.GetBytes("{}")); $bw.Write([byte]0)
$bw.Write([byte]0); $bw.Write([byte]0); $bw.Write([byte]1)
foreach ($f in $ident) { $bw.Write([single]$f) }
foreach ($f in @(1.0,0.0,0.0,0.0, 0.0,1.0,0.0,0.0, 0.0,0.0,1.0,0.0, 3.0,2.0,0.0,1.0)) { $bw.Write([single]$f) }
$bw.Flush()
$skelBytes = $ms.ToArray()
[BitConverter]::GetBytes([uint32]($meshBytes.Length + $skelBytes.Length)).CopyTo($skelBytes, 9)

# --- MDLA0005 clip "blink" (loop, fps 2, 4 frames) with extra track 0 [0,0,1,1,0] ---
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
Put $ms (Magic9 "MDLA0005")
$bw.Write([uint32]0); $bw.Write([uint32]1)
$bw.Write([uint32]1); $bw.Write([uint32]0)
Put $ms ([Text.Encoding]::UTF8.GetBytes("blink")); $bw.Write([byte]0)
Put $ms ([Text.Encoding]::UTF8.GetBytes("loop")); $bw.Write([byte]0)
$bw.Write([single]2.0); $bw.Write([uint32]4); $bw.Write([uint32]0); $bw.Write([uint32]2)
$one = @(1.0,1.0,1.0); $zero = @(0.0,0.0,0.0)
# root track (constant)
$bw.Write([uint32]0); $bw.Write([uint32]((4+1)*36))
for ($i = 0; $i -le 4; $i++) { foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $one) { $bw.Write([single]$f) } }
# hand track (constant at 3,2,0 - matches default pose)
$bw.Write([uint32]0); $bw.Write([uint32]((4+1)*36))
for ($i = 0; $i -le 4; $i++) {
    $bw.Write([single]3.0); $bw.Write([single]2.0); $bw.Write([single]0.0)
    foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $one) { $bw.Write([single]$f) }
}
# extra_track_count = 1: unknown, byte_len 20, 5 floats [0,0,1,1,0]
$bw.Write([uint32]1)
$bw.Write([uint32]0); $bw.Write([uint32](5*4))
foreach ($val in @(0.0,0.0,1.0,1.0,0.0)) { $bw.Write([single]$val) }
for ($i = 0; $i -lt 30; $i++) { $bw.Write([byte]0) }
$bw.Flush()
$animBytes = $ms.ToArray()
[BitConverter]::GetBytes([uint32]($animBytes.Length + $meshBytes.Length + $skelBytes.Length)).CopyTo($animBytes, 9)
$base = $meshBytes.Length + $skelBytes.Length
[BitConverter]::GetBytes([uint32]($base + $animBytes.Length)).CopyTo($animBytes, 9)
[byte[]]$chanMdl = $meshBytes + $skelBytes + $animBytes
$chanMdl += [byte]0

# --- textures: body.tex 8x4 red|green; overlay.tex 2x2 blue ---
function MakeTex([int]$w, [int]$h, [scriptblock]$pixel) {
    $tms = New-Object System.IO.MemoryStream
    Put $tms (Magic9 "TEXV0005"); Put $tms (Magic9 "TEXI0001")
    $tbw = New-Object System.IO.BinaryWriter($tms)
    $tbw.Write([uint32]0); $tbw.Write([uint32]0)
    $tbw.Write([uint32]$w); $tbw.Write([uint32]$h); $tbw.Write([uint32]$w); $tbw.Write([uint32]$h); $tbw.Write([uint32]0)
    Put $tms (Magic9 "TEXB0001")
    $tbw.Write([uint32]1); $tbw.Write([uint32]1); $tbw.Write([uint32]$w); $tbw.Write([uint32]$h)
    $raw = New-Object byte[] ($w * $h * 4)
    for ($y = 0; $y -lt $h; $y++) { for ($x = 0; $x -lt $w; $x++) {
        $o = ($y * $w + $x) * 4
        $rgb = & $pixel $x $y
        $raw[$o] = $rgb[0]; $raw[$o+1] = $rgb[1]; $raw[$o+2] = $rgb[2]; $raw[$o+3] = 255
    } }
    $tbw.Write([uint32]$raw.Length); Put $tms $raw; $tbw.Flush()
    return $tms.ToArray()
}
$bodyTex = MakeTex 8 4 { param($x,$y) if ($x -lt 4) { @(255,0,0) } else { @(0,255,0) } }
$overlayTex = MakeTex 2 2 { param($x,$y) @(0,0,255) }

$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "pup", "image": "models/chan.json", "origin": "32 18 0", "visible": true,
      "animationlayers": [
        { "animation": 1, "rate": 1.0, "blend": 1.0, "visible": true, "additive": false, "name": "blink" }
      ] }
  ]
}
'@
$chanModel = '{ "puppet": "models/chan.mdl", "width": 12, "height": 6 }'
$bodyMat = '{ "passes": [ { "blending": "translucent", "shader": "genericimage2", "textures": ["materials/body.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$overlayMat = '{ "passes": [ { "blending": "translucent", "shader": "puppettexturechannels", "textures": ["materials/overlay.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic puppet channelmap fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-File "models/chan.json" ($utf8.GetBytes($chanModel))
Write-File "models/chan.mdl" $chanMdl
Write-File "materials/body.json" ($utf8.GetBytes($bodyMat))
Write-File "materials/body.tex" $bodyTex
Write-File "materials/overlay.json" ($utf8.GetBytes($overlayMat))
Write-File "materials/overlay.tex" $overlayTex
Write-Output ("wrote channelmap fixture in " + $OutDir + " (mdl " + $chanMdl.Length + " bytes)")
