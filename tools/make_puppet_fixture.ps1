# Generates the synthetic M3.2n puppet fixture (loose project files):
# MDLV0019 skinned quad-pair mesh (8 vertices, 4 triangles) + MDLS0002 two-bone skeleton
# ("root" and its child "hand"). All vertices are bound with identity bind matrices;
# the default assembled pose translates the "hand" bone by (+3,+2,0) while "root" stays
# put, so the right half (weighted to hand) moves up/right and the left half stays.
# Texture 8x4: left half red, right half green (linear filtering). No WE assets.
#
# Output: tests/fixtures/we-puppet/
# Usage:  pwsh -File tools/make_puppet_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-puppet"
}
function Magic9([string]$m) {
    $b = New-Object byte[] 9
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes($m), $b, 8)
    return $b
}
function Put([System.IO.MemoryStream]$ms, [byte[]]$bytes) { $ms.Write($bytes, 0, $bytes.Length) }
$utf8 = New-Object System.Text.UTF8Encoding($false)

function MdlMesh {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    Put $ms (Magic9 "MDLV0019")
    $bw.Write([uint32]0x01800009) # model_flags
    $bw.Write([uint32]1)          # material_count
    $bw.Write([uint32]1)          # submesh_count
    $mat = [Text.Encoding]::UTF8.GetBytes("materials/pup.json")
    Put $ms $mat; $bw.Write([byte]0)
    $bw.Write([uint32]0)          # submesh_kind 0
    for ($i = 0; $i -lt 6; $i++) { $bw.Write([single]0) } # aabb
    $bw.Write([uint32]0x01800009) # vertex_flags: pos | blend indices | blend weights | uv
    $verts = @(
        @(-6.0, -3.0, 0, 0.0, 1.0),
        @( 0.0, -3.0, 0, 0.5, 1.0),
        @( 0.0,  3.0, 0, 0.5, 0.0),
        @(-6.0,  3.0, 0, 0.0, 0.0),
        @( 0.0, -3.0, 1, 0.5, 1.0),
        @( 6.0, -3.0, 1, 1.0, 1.0),
        @( 6.0,  3.0, 1, 1.0, 0.0),
        @( 0.0,  3.0, 1, 0.5, 0.0)
    )
    $bw.Write([uint32]($verts.Count * 52))
    foreach ($v in $verts) {
        $bw.Write([single]$v[0]); $bw.Write([single]$v[1]); $bw.Write([single]0)
        $bw.Write([uint32]$v[2]); $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
        $bw.Write([single]1); $bw.Write([single]0); $bw.Write([single]0); $bw.Write([single]0)
        $bw.Write([single]$v[3]); $bw.Write([single]$v[4])
    }
    $idx = @(0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7)
    $bw.Write([uint32]($idx.Count * 2))
    foreach ($i in $idx) { $bw.Write([uint16]$i) }
    $bw.Flush()
    return $ms.ToArray()
}

function MdlSkeleton {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    Put $ms (Magic9 "MDLS0002")
    $endPos = $ms.Position
    $bw.Write([uint32]0)          # section_end placeholder
    $bw.Write([uint32]2)          # bone_count
    $ident = @(1.0,0.0,0.0,0.0, 0.0,1.0,0.0,0.0, 0.0,0.0,1.0,0.0, 0.0,0.0,0.0,1.0)
    # bone 0: root, parent -1
    Put $ms ([Text.Encoding]::UTF8.GetBytes("root")); $bw.Write([byte]0)
    $bw.Write([uint32]0); $bw.Write([int32]-1); $bw.Write([uint32]64)
    foreach ($f in $ident) { $bw.Write([single]$f) }
    Put $ms ([Text.Encoding]::UTF8.GetBytes("{}")); $bw.Write([byte]0)
    # bone 1: hand, parent 0
    Put $ms ([Text.Encoding]::UTF8.GetBytes("hand")); $bw.Write([byte]0)
    $bw.Write([uint32]0); $bw.Write([int32]0); $bw.Write([uint32]64)
    foreach ($f in $ident) { $bw.Write([single]$f) }
    Put $ms ([Text.Encoding]::UTF8.GetBytes("{}")); $bw.Write([byte]0)
    # flags 0,0 + has_default_pose = 1
    $bw.Write([byte]0); $bw.Write([byte]0); $bw.Write([byte]1)
    foreach ($f in $ident) { $bw.Write([single]$f) } # root default pose: identity
    $hand = @(1.0,0.0,0.0,0.0, 0.0,1.0,0.0,0.0, 0.0,0.0,1.0,0.0, 3.0,2.0,0.0,1.0)
    foreach ($f in $hand) { $bw.Write([single]$f) }
    $bw.Flush()
    $bytes = $ms.ToArray()
    [BitConverter]::GetBytes([uint32]$bytes.Length).CopyTo($bytes, $endPos)
    return $bytes
}

function MdlAttachments {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    Put $ms (Magic9 "MDAT0001")
    $endPos = $ms.Position
    $bw.Write([uint32]0)          # section_end placeholder (local length)
    $bw.Write([uint16]1)          # attachment_count
    $bw.Write([uint16]1)          # bone_index -> "hand"
    Put $ms ([Text.Encoding]::UTF8.GetBytes("handtip")); $bw.Write([byte]0)
    $att = @(1.0,0.0,0.0,0.0, 0.0,1.0,0.0,0.0, 0.0,0.0,1.0,0.0, 6.0,0.0,0.0,1.0)
    foreach ($f in $att) { $bw.Write([single]$f) }
    $bw.Flush()
    $bytes = $ms.ToArray()
    [BitConverter]::GetBytes([uint32]$bytes.Length).CopyTo($bytes, $endPos)
    return $bytes
}

function MdlAnimation {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    Put $ms (Magic9 "MDLA0005")
    $endPos = $ms.Position
    $bw.Write([uint32]0)          # section_end placeholder (local length)
    $bw.Write([uint32]2)          # animation_count
    $one = @(1.0,1.0,1.0)
    $zero = @(0.0,0.0,0.0)
    # clip 1: "wave", loop, fps 2, 4 frames (5 keys): hand x = 3,6,9,6,3 (y=2)
    $bw.Write([uint32]1); $bw.Write([uint32]0)
    Put $ms ([Text.Encoding]::UTF8.GetBytes("wave")); $bw.Write([byte]0)
    Put $ms ([Text.Encoding]::UTF8.GetBytes("loop")); $bw.Write([byte]0)
    $bw.Write([single]2.0); $bw.Write([uint32]4); $bw.Write([uint32]0); $bw.Write([uint32]2)
    # track 0: root constant
    $bw.Write([uint32]0); $bw.Write([uint32]((4 + 1) * 36))
    for ($i = 0; $i -le 4; $i++) {
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $one) { $bw.Write([single]$f) }
    }
    # track 1: hand
    $bw.Write([uint32]0); $bw.Write([uint32]((4 + 1) * 36))
    $waveX = @(3.0, 6.0, 9.0, 6.0, 3.0)
    foreach ($hx in $waveX) {
        $bw.Write([single]$hx); $bw.Write([single]2.0); $bw.Write([single]0.0)
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $one) { $bw.Write([single]$f) }
    }
    $bw.Write([uint32]0)          # extra_track_count
    for ($i = 0; $i -lt 30; $i++) { $bw.Write([byte]0) }
    # clip 2: "kick", mirror, fps 4, 2 frames (3 keys): hand x = 3,1,3 (additive delta -2 at frame 1)
    $bw.Write([uint32]2); $bw.Write([uint32]0)
    Put $ms ([Text.Encoding]::UTF8.GetBytes("kick")); $bw.Write([byte]0)
    Put $ms ([Text.Encoding]::UTF8.GetBytes("mirror")); $bw.Write([byte]0)
    $bw.Write([single]4.0); $bw.Write([uint32]2); $bw.Write([uint32]0); $bw.Write([uint32]2)
    $bw.Write([uint32]0); $bw.Write([uint32]((2 + 1) * 36))
    for ($i = 0; $i -le 2; $i++) {
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $one) { $bw.Write([single]$f) }
    }
    $bw.Write([uint32]0); $bw.Write([uint32]((2 + 1) * 36))
    foreach ($hx in @(3.0, 1.0, 3.0)) {
        $bw.Write([single]$hx); $bw.Write([single]2.0); $bw.Write([single]0.0)
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $one) { $bw.Write([single]$f) }
    }
    $bw.Write([uint32]0)
    for ($i = 0; $i -lt 30; $i++) { $bw.Write([byte]0) }
    $bw.Flush()
    $bytes = $ms.ToArray()
    [BitConverter]::GetBytes([uint32]$bytes.Length).CopyTo($bytes, $endPos)
    return $bytes
}

$meshBytes = MdlMesh
$skelBytes = MdlSkeleton
$attBytes = MdlAttachments
$animBytes = MdlAnimation
# Each section stores its own length at offset 9; convert to absolute file offsets.
$base = 0
foreach ($secRef in @($meshBytes, $skelBytes, $attBytes, $animBytes)) {
    if ($secRef -ne $meshBytes) {
        $len = [BitConverter]::ToUInt32($secRef, 9)
        [BitConverter]::GetBytes([uint32]($base + $len)).CopyTo($secRef, 9)
    }
    $base += $secRef.Length
}
[byte[]]$pupMdl = @()
foreach ($sec in @($meshBytes, $skelBytes, $attBytes, $animBytes)) { $pupMdl += $sec }
$pupMdl += [byte]0

# pup.tex: 8x4 RGBA8888 linear: columns 0..3 red, 4..7 green.
$tms = New-Object System.IO.MemoryStream
Put $tms (Magic9 "TEXV0005"); Put $tms (Magic9 "TEXI0001")
$tbw = New-Object System.IO.BinaryWriter($tms)
$tbw.Write([uint32]0); $tbw.Write([uint32]0) # RGBA8888, linear
$tbw.Write([uint32]8); $tbw.Write([uint32]4); $tbw.Write([uint32]8); $tbw.Write([uint32]4); $tbw.Write([uint32]0)
Put $tms (Magic9 "TEXB0001")
$tbw.Write([uint32]1); $tbw.Write([uint32]1); $tbw.Write([uint32]8); $tbw.Write([uint32]4)
$raw = New-Object byte[] (8 * 4 * 4)
for ($y = 0; $y -lt 4; $y++) {
    for ($x = 0; $x -lt 8; $x++) {
        $o = ($y * 8 + $x) * 4
        if ($x -lt 4) { $raw[$o] = 255; $raw[$o+1] = 0; $raw[$o+2] = 0 } else { $raw[$o] = 0; $raw[$o+1] = 255; $raw[$o+2] = 0 }
        $raw[$o+3] = 255
    }
}
$tbw.Write([uint32]$raw.Length); Put $tms $raw; $tbw.Flush()
$pupTex = $tms.ToArray()

$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic puppet fixture" }'
$sceneJson = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "pup", "image": "models/pup.json", "origin": "32 18 0", "visible": true,
      "animationlayers": [
        { "animation": 1, "rate": 1.0, "blend": 1.0, "visible": true, "additive": false, "name": "wave" },
        { "animation": 2, "rate": 1.0, "blend": 0.5, "visible": true, "additive": true, "name": "kick" }
      ] },
    { "id": 2, "name": "tip", "parent": 1, "attachment": "handtip", "solid": true, "origin": "0 0 0", "size": "2 2", "color": "1 1 0", "alpha": 1.0, "visible": true }
  ]
}
'@
$pupModel = '{ "puppet": "models/pup.mdl", "width": 12, "height": 6 }'
$pupMat = '{ "passes": [ { "blending": "translucent", "shader": "genericimage2", "textures": ["materials/pup.tex"], "combos": {}, "constantshadervalues": {} } ] }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($sceneJson))
Write-File "models/pup.json" ($utf8.GetBytes($pupModel))
Write-File "models/pup.mdl" $pupMdl
Write-File "materials/pup.json" ($utf8.GetBytes($pupMat))
Write-File "materials/pup.tex" $pupTex
Write-Output ("wrote puppet fixture in " + $OutDir + " (mdl " + $pupMdl.Length + " bytes)")
