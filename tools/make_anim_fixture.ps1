# Generates the synthetic M3.2p SceneScript animation-layer fixture (loose project files):
# a puppet (MDLV0019 mesh + MDLS0002 root/hand skeleton) with one MDLA0005 loop clip
# "slide" (fps 2, 4 frames: hand x = 3,6,9,6,3) driven by a layer color script that calls
# thisLayer.getAnimationLayer(0) .pause/.play/.stop/.setFrame/.getFrame/.isPlaying and
# sets .blend/.rate. The script returns white when its self-checks pass, red otherwise.
#
# Output: tests/fixtures/we-anim/
# Usage:  pwsh -File tools/make_anim_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-anim"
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
Put $ms (Magic9 "MDLV0019")
$bw.Write([uint32]0x01800009); $bw.Write([uint32]1); $bw.Write([uint32]1)
Put $ms ([Text.Encoding]::UTF8.GetBytes("materials/slide.json")); $bw.Write([byte]0)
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

$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
Put $ms (Magic9 "MDLA0005")
$endPos = $ms.Position
$bw.Write([uint32]0); $bw.Write([uint32]1) # animation_count 1
$one = @(1.0,1.0,1.0); $zero = @(0.0,0.0,0.0)
$bw.Write([uint32]1); $bw.Write([uint32]0)
Put $ms ([Text.Encoding]::UTF8.GetBytes("slide")); $bw.Write([byte]0)
Put $ms ([Text.Encoding]::UTF8.GetBytes("loop")); $bw.Write([byte]0)
$bw.Write([single]2.0); $bw.Write([uint32]4); $bw.Write([uint32]0); $bw.Write([uint32]2)
$bw.Write([uint32]0); $bw.Write([uint32]((4+1)*36))
for ($i = 0; $i -le 4; $i++) { foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $one) { $bw.Write([single]$f) } }
$bw.Write([uint32]0); $bw.Write([uint32]((4+1)*36))
foreach ($hx in @(3.0,6.0,9.0,6.0,3.0)) { $bw.Write([single]$hx); $bw.Write([single]2.0); $bw.Write([single]0.0); foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $one) { $bw.Write([single]$f) } }
$bw.Write([uint32]0); for ($i = 0; $i -lt 30; $i++) { $bw.Write([byte]0) }
$bw.Flush()
$animBytes = $ms.ToArray()
[BitConverter]::GetBytes([uint32]$animBytes.Length).CopyTo($animBytes, $endPos)
$base = $meshBytes.Length + $skelBytes.Length
[BitConverter]::GetBytes([uint32]($base + $animBytes.Length)).CopyTo($animBytes, 9)
[byte[]]$slideMdl = $meshBytes + $skelBytes + $animBytes
$slideMdl += [byte]0

# 8x4 RGBA8888 linear texture: left half red, right half green.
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
$slideTex = $tms.ToArray()

$script = @'
export function update(value) {
    const a = thisLayer.getAnimationLayer(0);
    let ok = true;
    if (engine.runtime < 0.2) {
        a.pause(); a.setFrame(1);
        ok = a.frameCount === 4 && a.fps === 2 && a.duration === 2 && a.blend === 1 && a.rate === 1 && a.getFrame() === 1 && a.isPlaying() === false;
    } else if (engine.runtime < 0.4) {
        a.play();
        ok = a.isPlaying() === true;
    } else if (engine.runtime < 0.6) {
        a.setFrame(2);
        ok = a.getFrame() === 2 && a.isPlaying() === true;
    } else if (engine.runtime < 0.8) {
        a.stop();
        ok = a.getFrame() === 0 && a.isPlaying() === false;
    } else if (engine.runtime < 1.4) {
        a.play();
        ok = a.isPlaying() === true;
    } else if (engine.runtime < 1.7) {
        a.stop(); a.setFrame(2); a.blend = 0.5;
        ok = a.blend === 0.5 && a.getFrame() === 2 && a.isPlaying() === false;
    } else if (engine.runtime < 1.9) {
        a.blend = 1; a.rate = 2; a.stop(); a.setFrame(0); a.play();
        ok = a.rate === 2 && a.blend === 1 && a.isPlaying() === true;
    } else {
        if (!a.isPlaying()) a.play();
    }
    return ok ? [1, 1, 1] : [1, 0, 0];
}
'@

$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "mover", "image": "models/slide.json", "origin": "14 18 0", "visible": true,
      "animationlayers": [ { "animation": 1, "rate": 1.0, "blend": 1.0, "visible": true, "additive": false, "name": "slide" } ],
      "color": { "value": "1 1 1", "script": $(ConvertTo-Json $script) } }
  ]
}
"@
$slideModel = '{ "puppet": "models/slide.mdl", "width": 12, "height": 6 }'
$slideMat = '{ "passes": [ { "blending": "translucent", "shader": "genericimage2", "textures": ["materials/slide.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic SceneScript animation fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-File "models/slide.json" ($utf8.GetBytes($slideModel))
Write-File "models/slide.mdl" $slideMdl
Write-File "materials/slide.json" ($utf8.GetBytes($slideMat))
Write-File "materials/slide.tex" $slideTex
Write-Output ("wrote SceneScript animation fixture in " + $OutDir + " (mdl " + $slideMdl.Length + " bytes)")
