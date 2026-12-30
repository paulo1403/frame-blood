# Generates the M3.63 fixture (loose project files): an embedded MP4 texture (clip.tex)
# wrapping a small 64x64 MP4, plus scene/model/material files.
# Output: tests/fixtures/we-mp4tex/
# Usage:  pwsh -File tools/make_mp4tex_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path $root "tests\fixtures\we-mp4tex"
}
$mp4Src = Join-Path $root "tests\fixtures\we-video\materials\clip.mp4"
if (-not (Test-Path $mp4Src)) { throw "source mp4 not found: $mp4Src" }
New-Item -ItemType Directory -Force -Path (Join-Path $OutDir "materials") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $OutDir "models") | Out-Null

$nodeScript = @"
const fs=require('fs');
const mp4=fs.readFileSync(process.argv[1]);
const outDir=process.argv[2];
function u32(x){const b=Buffer.alloc(4); b.writeUInt32LE(x>>>0,0); return b;}
function str(s){return Buffer.from(s,'latin1');}
const chunks=[];
chunks.push(str('TEXV0005\0'));
chunks.push(str('TEXI0001\0'));
chunks.push(u32(0)); chunks.push(u32(34)); chunks.push(u32(64)); chunks.push(u32(64));
chunks.push(u32(64)); chunks.push(u32(64)); chunks.push(u32(0));
chunks.push(str('TEXB0003\0'));
chunks.push(u32(1)); chunks.push(u32(0xFFFFFFFF));
chunks.push(u32(1)); chunks.push(u32(64)); chunks.push(u32(64));
chunks.push(u32(0)); chunks.push(u32(0));
chunks.push(u32(mp4.length)); chunks.push(mp4);
fs.writeFileSync(outDir+'/materials/clip.tex', Buffer.concat(chunks));
"@
$tmp = Join-Path $env:TEMP "make_mp4tex.js"
Set-Content -Path $tmp -Value $nodeScript -Encoding UTF8
& node $tmp $mp4Src $OutDir
Remove-Item $tmp -ErrorAction SilentlyContinue

$project = @{ type="scene"; file="scene.json"; title="frame-blood synthetic embedded MP4 texture fixture" } | ConvertTo-Json
Set-Content -Path (Join-Path $OutDir "project.json") -Value $project
$scene = @{
  version=1
  general=@{ clearenabled=$true; clearcolor="0.1 0.2 0.3"; orthogonalprojection=@{ width=64; height=36 } }
  objects=@(@{ id=1; name="clip"; image="models/clip.json"; origin="32 18 0"; size="16 16"; alpha=1.0; visible=$true })
} | ConvertTo-Json -Depth 5
Set-Content -Path (Join-Path $OutDir "scene.json") -Value $scene
$mat = @{ passes=@(@{ blending="normal"; shader="genericimage2"; textures=@("materials/clip.tex"); combos=@{}; constantshadervalues=@{} }) } | ConvertTo-Json -Depth 5
Set-Content -Path (Join-Path $OutDir "materials\clip.json") -Value $mat
$model = @{ material="materials/clip.json"; autosize=$false; width=64; height=64 } | ConvertTo-Json
Set-Content -Path (Join-Path $OutDir "models\clip.json") -Value $model
Write-Host "Fixture written to $OutDir"
