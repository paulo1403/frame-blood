# Generates the synthetic M3.2s fixture (loose project files): clean-room puppet state
# machine (model JSON "statemachines") with a 1D blend animation, a blend parameter, request
# and completion transitions, driven from a SceneScript color script.
# MDLV0019 mesh + MDLS0002 root/hand skeleton + MDLA0005 clips:
#   clip 1 "idle"    loop fps 2, 4 frames: hand x = 3 (constant)
#   clip 2 "reachmax" loop fps 2, 4 frames: hand x = 9 (constant)
#   clip 3 "wave"    single fps 2, 2 frames: hand x = 9 (constant)
# Model JSON statemachine "main": initial target "idle" (state idle = blend "idleblend"
# parameter "reach" 0..1 default 0 between clip 1 at 0 and clip 2 at 1); target "wave"
# (state wave = clip 3, loop false); transitions idle->wave on "wave" blend 0.25 and
# wave->idle on "complete" blend 0.25.
#
# Output: tests/fixtures/we-sm/
# Usage:  pwsh -File tools/make_sm_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-sm"
}
function Magic9([string]$m) {
    $b = New-Object byte[] 9
    [Array]::Copy([Text.Encoding]::ASCII.GetBytes($m), $b, 8)
    return $b
}
function Put([System.IO.MemoryStream]$ms, [byte[]]$bytes) { $ms.Write($bytes, 0, $bytes.Length) }
$utf8 = New-Object System.Text.UTF8Encoding($false)

# --- MDLV0019 primary mesh (same as other puppet fixtures) ---
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
Put $ms (Magic9 "MDLV0019")
$bw.Write([uint32]0x01800009); $bw.Write([uint32]1); $bw.Write([uint32]1)
Put $ms ([Text.Encoding]::UTF8.GetBytes("materials/sm.json")); $bw.Write([byte]0)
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

# --- MDLS0002 root/hand (hand default pose 3,2) ---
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

# --- MDLA0005 three clips ---
$ms = New-Object System.IO.MemoryStream
$bw = New-Object System.IO.BinaryWriter($ms)
Put $ms (Magic9 "MDLA0005")
$bw.Write([uint32]0); $bw.Write([uint32]3)
$one = @(1.0,1.0,1.0); $zero = @(0.0,0.0,0.0)
function WriteClip([int]$id, [string]$name, [string]$mode, [double]$fps, [int]$frames, [double]$handX) {
    $bw.Write([uint32]$id); $bw.Write([uint32]0)
    Put $ms ([Text.Encoding]::UTF8.GetBytes($name)); $bw.Write([byte]0)
    Put $ms ([Text.Encoding]::UTF8.GetBytes($mode)); $bw.Write([byte]0)
    $bw.Write([single]$fps); $bw.Write([uint32]$frames); $bw.Write([uint32]0); $bw.Write([uint32]2)
    # root track constant
    $bw.Write([uint32]0); $bw.Write([uint32](($frames + 1) * 36))
    for ($i = 0; $i -le $frames; $i++) {
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $one) { $bw.Write([single]$f) }
    }
    # hand track constant at $handX,2,0
    $bw.Write([uint32]0); $bw.Write([uint32](($frames + 1) * 36))
    for ($i = 0; $i -le $frames; $i++) {
        $bw.Write([single]$handX); $bw.Write([single]2.0); $bw.Write([single]0.0)
        foreach ($f in $zero) { $bw.Write([single]$f) }
        foreach ($f in $one) { $bw.Write([single]$f) }
    }
    $bw.Write([uint32]0) # extra_track_count
    for ($i = 0; $i -lt 30; $i++) { $bw.Write([byte]0) }
}
WriteClip 1 "idle" "loop" 2.0 4 3.0
WriteClip 2 "reachmax" "loop" 2.0 4 9.0
WriteClip 3 "wave" "single" 2.0 2 9.0
$bw.Flush()
$animBytes = $ms.ToArray()
$base = $meshBytes.Length + $skelBytes.Length
[BitConverter]::GetBytes([uint32]($base + $animBytes.Length)).CopyTo($animBytes, 9)
[byte[]]$smMdl = $meshBytes + $skelBytes + $animBytes
$smMdl += [byte]0

# --- TEX 8x4 red|green ---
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
$smTex = $tms.ToArray()

$script = @'
export function update(value) {
    const a = thisLayer.getAnimationLayer(0);
    let ok = true;
    if (engine.runtime < 0.2) {
        const avail = a.getAvailableTargetRequests();
        ok = a.getState() === "idle" && a.getTarget() === "" && a.setBlendParameter("nope", 1) === false && a.getBlendParameter("reach") === 0 && a.setBlendParameter("reach", 0.5) === true;
        if (avail.length !== 1 || avail[0] !== "wave") ok = false;
    } else if (engine.runtime < 0.4) {
        ok = a.getBlendParameter("reach") === 0.5 && a.getState() === "idle" && a.requestTarget("nope") === false && a.requestTarget("wave") === true;
    } else if (engine.runtime < 0.9) {
        ok = a.getState() === "wave" && a.getTarget() === "wave" && a.getBlendParameter("reach") === 0.5;
    } else if (engine.runtime < 1.4) {
        ok = a.getState() === "wave";
    } else {
        if (engine.runtime <= 1.4) {
            ok = a.getState() === "idle" && a.getBlendParameter("reach") === 0.5;
        } else {
            ok = a.getState() === "idle" && a.resetBlendParameter("reach") === true && a.getBlendParameter("reach") === 0 && a.resetBlendParameter("nope") === false;
        }
    }
    return ok ? [1, 1, 1] : [1, 0, 0];
}
'@

$model = @"
{
  "puppet": "models/sm.mdl",
  "width": 12,
  "height": 6,
  "statemachines": {
    "main": {
      "initial": "idle",
      "blendparameters": [ { "name": "reach", "min": 0.0, "max": 1.0, "default": 0.0 } ],
      "blendanimations": {
        "idleblend": {
          "parameter": "reach",
          "samples": [
            { "animation": 1, "threshold": 0.0 },
            { "animation": 2, "threshold": 1.0 }
          ]
        }
      },
      "states": [
        { "name": "idle", "blend": "idleblend", "loop": true, "rate": 1.0 },
        { "name": "wave", "animation": 3, "loop": false, "rate": 1.0 }
      ],
      "targets": [
        { "name": "idle", "entry": "idle" },
        { "name": "wave", "entry": "wave" }
      ],
      "transitions": [
        { "from": "idle", "to": "wave", "on": "wave", "blend": 0.25 },
        { "from": "wave", "to": "idle", "on": "complete", "blend": 0.25 }
      ]
    }
  }
}
"@

$scene = @"
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "mover", "image": "models/sm.json", "origin": "16 18 0", "visible": true,
      "animationlayers": [ { "statemachine": "main", "rate": 1.0, "blend": 1.0, "visible": true, "additive": false, "name": "main" } ],
      "color": { "value": "1 1 1", "script": $(ConvertTo-Json $script) } }
  ]
}
"@
$scene = $scene.Replace('"clearcolor": "0.1 2 0.3"', '"clearcolor": "0.1 0.2 0.3"')
$smMat = '{ "passes": [ { "blending": "translucent", "shader": "genericimage2", "textures": ["materials/sm.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic puppet state machine fixture" }'

function Write-File([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-File "project.json" ($utf8.GetBytes($projectJson))
Write-File "scene.json" ($utf8.GetBytes($scene))
Write-File "models/sm.json" ($utf8.GetBytes($model))
Write-File "models/sm.mdl" $smMdl
Write-File "materials/sm.json" ($utf8.GetBytes($smMat))
Write-File "materials/sm.tex" $smTex
Write-Output ("wrote state machine fixture in " + $OutDir + " (mdl " + $smMdl.Length + " bytes)")
