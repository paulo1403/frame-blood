# Generates the synthetic M3.2q fixture (loose project files): puppet animation layer
# blendin/blendout fades and rate/blend timeline bindings.
# Two puppet objects share models/fade.mdl (MDLV0019 mesh + MDLS0002 root/hand skeleton +
# MDLA0005 clips "fade" (single, fps 2, 4 frames) and "ramp" (loop, fps 2, 4 frames)):
#   fader  @ (14,18): clip "fade" with blendin+blendout, blendtime 0.25, blend 1, rate 1
#   ramper @ (48,18): clip "ramp" with rate 1->2 and blend 0.5->1.0 timelines (fps 10, 20 frames)
# Texture 8x4: left half red, right half green (linear filtering). No WE assets.
#
# Output: tests/fixtures/we-fade/
# Usage:  pwsh -File tools/make_fade_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-fade"
}
function Magic9([string]$m) {
    $b = New-Object byte[] 9
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes($m), $b, 8)
    return $b
}
function Put([System.IO.MemoryStream]$ms, [byte[]]$bytes) { $ms.Write($bytes, 0, $bytes.Length) }
$utf8 = New-Object System.Text.UTF8Encoding($false)

# --- MDLV0019 mesh (8 vertices, 4 triangles, 52-byte stride) ---
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
Put $ms (Magic9 "MDLV0019")
$bw.Write([uint32]0x01800009); $bw.Write([uint32]1); $bw.Write([uint32]1)
Put $ms ([Text.Encoding]::UTF8.GetBytes("materials/fade.json")); $bw.Write([byte]0)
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
$bw.Flush()
$meshBytes = $ms.ToArray()

# --- MDLS0002 skeleton: root (identity) + hand (default pose translate 3,2) ---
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

# --- MDLA0005 clips: "fade" single [6,9,9,6,6] and "ramp" loop [3,6,9,12,15] (hand x, y=2) ---
function WriteTrack([System.IO.BinaryWriter]$bw, [double[]]$xs) {
    $one = @(1.0,1.0,1.0); $zero = @(0.0,0.0,0.0)
    $bw.Write([uint32]0); $bw.Write([uint32]($xs.Count * 36))
    foreach ($hx in $xs) {
        $bw.Write([single]$hx); $bw.Write([single]2.0); $bw.Write([single]0.0)
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $one) { $bw.Write([single]$f) }
    }
}
function WriteRootTrack([System.IO.BinaryWriter]$bw, [int]$count) {
    $one = @(1.0,1.0,1.0); $zero = @(0.0,0.0,0.0)
    $bw.Write([uint32]0); $bw.Write([uint32]($count * 36))
    for ($i = 0; $i -lt $count; $i++) {
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $one) { $bw.Write([single]$f) }
    }
}
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
Put $ms (Magic9 "MDLA0005")
$bw.Write([uint32]0) # placeholder
$bw.Write([uint32]2) # animation_count
# clip 1: fade (single, fps 2, 4 frames)
$bw.Write([uint32]1); $bw.Write([uint32]0)
Put $ms ([Text.Encoding]::UTF8.GetBytes("fade")); $bw.Write([byte]0)
Put $ms ([Text.Encoding]::UTF8.GetBytes("single")); $bw.Write([byte]0)
$bw.Write([single]2.0); $bw.Write([uint32]4); $bw.Write([uint32]0); $bw.Write([uint32]2)
WriteRootTrack $bw 5
WriteTrack $bw @(6.0,9.0,9.0,6.0,6.0)
$bw.Write([uint32]0); for ($i = 0; $i -lt 30; $i++) { $bw.Write([byte]0) }
# clip 2: ramp (loop, fps 2, 4 frames)
$bw.Write([uint32]2); $bw.Write([uint32]0)
Put $ms ([Text.Encoding]::UTF8.GetBytes("ramp")); $bw.Write([byte]0)
Put $ms ([Text.Encoding]::UTF8.GetBytes("loop")); $bw.Write([byte]0)
$bw.Write([single]2.0); $bw.Write([uint32]4); $bw.Write([uint32]0); $bw.Write([uint32]2)
WriteRootTrack $bw 5
WriteTrack $bw @(3.0,6.0,9.0,12.0,15.0)
$bw.Write([uint32]0); for ($i = 0; $i -lt 30; $i++) { $bw.Write([byte]1) }
$bw.Flush()
$animBytes = $ms.ToArray()
[BitConverter]::GetBytes([uint32]$animBytes.Length).CopyTo($animBytes, 9)
$base = $meshBytes.Length + $skelBytes.Length
[BitConverter]::GetBytes([uint32]($base + $animBytes.Length)).CopyTo($animBytes, 9)
[byte[]]$fadeMdl = $meshBytes + $skelBytes + $animBytes
$fadeMdl += [byte]0

# --- TEX 8x4 RGBA8888 linear: left half red, right half green ---
$tms = New-Object System.IO.MemoryStream
Put $tms (Magic9 "TEXV0005"); Put $tms (Magic9 "TEXI0001")
$tbw = New-Object System.IO.BinaryWriter($tms)
$tbw.Write([uint32]0); $tbw.Write([uint32]0)
$tbw.Write([uint32]8); $tbw.Write([uint32]4); $tbw.Write([uint32]8); $tbw.Write([uint32]4); $tbw.Write([uint32]0)
Put $tms (Magic9 "TEXB0001")
$tbw.Write([uint32]1); $tbw.Write([uint32]1); $tbw.Write([uint32]8); $tbw.Write([uint32]4)
$raw = New-Object byte[] (8 * 4 * 4)
for ($y = 0; $y -lt 4; $y++) { for ($x = 0; $x -lt 8; $x++) {
    $o = ($y * 8 + $x) * 4
    if ($x -lt 4) { $raw[$o] = 255 } else { $raw[$o+1] = 255 }
    $raw[$o+3] = 255
} }
$tbw.Write([uint32]$raw.Length); Put $tms $raw; $tbw.Flush()
$fadeTex = $tms.ToArray()

$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "fader", "image": "models/fade.json", "origin": "14 18 0", "visible": true,
      "animationlayers": [
        { "animation": 1, "rate": 1.0, "blend": 1.0, "visible": true, "additive": false,
          "blendin": true, "blendout": true, "blendtime": 0.25, "name": "fade" }
      ] },
    { "id": 2, "name": "ramper", "image": "models/fade.json", "origin": "48 18 0", "visible": true,
      "animationlayers": [
        { "animation": 2, "visible": true, "additive": false, "name": "ramp",
          "rate": { "value": 1.0, "animation": {
            "options": { "fps": 10, "length": 20, "mode": "single" },
            "c0": [
              { "frame": 0, "value": 1.0, "front": { "enabled": false } },
              { "frame": 20, "value": 2.0, "back": { "enabled": false } }
            ] } },
          "blend": { "value": 0.5, "animation": {
            "options": { "fps": 10, "length": 20, "mode": "single" },
            "c0": [
              { "frame": 0, "value": 0.5, "front": { "enabled": false } },
              { "frame": 20, "value": 1.0, "back": { "enabled": false } }
            ] } } }
      ] }
  ]
}
'@
$fadeModel = '{ "puppet": "models/fade.mdl", "width": 12, "height": 6 }'
$fadeMat = '{ "passes": [ { "blending": "translucent", "shader": "genericimage2", "textures": ["materials/fade.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic animation fade/timeline fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-File "models/fade.json" ($utf8.GetBytes($fadeModel))
Write-File "models/fade.mdl" $fadeMdl
Write-File "materials/fade.json" ($utf8.GetBytes($fadeMat))
Write-File "materials/fade.tex" $fadeTex
Write-Output ("wrote fade/timeline fixture in " + $OutDir + " (mdl " + $fadeMdl.Length + " bytes)")
