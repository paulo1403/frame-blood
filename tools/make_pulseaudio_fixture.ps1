# Generates the synthetic M3.76 fixture (loose project files): stock pulse chain with
# audio response + opacity masks + multiple stages.
#   layer (solid color 200,80,40 = 0.784314 0.313725 0.156863) with two pulse effects:
#     1) time pulse (AUDIOPROCESSING 0): amount 1, speed 1, phase pi, power 1, bounds 0 1,
#        tintlow 0.5 1 1, tinthigh 1 1 1, BLENDMODE 9 (add), mask = left half white / right black
#        t=0: k=1 -> albedo = (100,80,40)+(200,80,40) = (255,160,80) where mask=1 (left half);
#        right half mask=0 keeps the base color (200,80,40).
#     2) audio pulse (AUDIOPROCESSING 3): freq 0..5 (bass bins), bounds 0 0.25, exponent 1.5,
#        amount 1, tintlow 1 1 1, tinthigh 0.1 0.1 1, BLENDMODE 9, mask = right half white
#        silence: k=0 -> albedo = rgb*tintlow = rgb (no visible change)
#        audio:   k>0 -> left pixel masked off (stays stage-1 result); right pixel albedo =
#                 rgb + rgb*(0.1,0.1,1)*k (blue channel rises from 40).
#   masks: 8x8 embedded PNG .tex (white/black halves): materials/mask_left.tex, mask_right.tex
# Output: tests/fixtures/we-pulseaudio/
# Usage:  pwsh -File tools/make_pulseaudio_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Drawing
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-pulseaudio"
}
function New-HalfPngBytes([int]$w, [int]$h, [bool]$whiteLeft) {
    $bmp = New-Object System.Drawing.Bitmap $w, $h
    for ($y = 0; $y -lt $h; $y++) {
        for ($x = 0; $x -lt $w; $x++) {
            $white = if ($x -lt ($w / 2)) { $whiteLeft } else { -not $whiteLeft }
            $c = if ($white) { [System.Drawing.Color]::FromArgb(255, 255, 255, 255) }
                 else { [System.Drawing.Color]::FromArgb(255, 0, 0, 0) }
            $bmp.SetPixel($x, $y, $c)
        }
    }
    $ms = New-Object System.IO.MemoryStream
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    $bytes = $ms.ToArray()
    $ms.Dispose()
    return $bytes
}
function New-EmbeddedTex([byte[]]$payload, [uint32]$freeFmt, [int]$w, [int]$h) {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXV0005")); $bw.Write([byte]0)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXI0001")); $bw.Write([byte]0)
    $bw.Write([uint32]0) # format RGBA8888
    $bw.Write([uint32]0) # flags: linear filtering
    $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]$w); $bw.Write([uint32]$h); $bw.Write([uint32]0)
    $bw.Write([Text.Encoding]::ASCII.GetBytes("TEXB0003")); $bw.Write([byte]0)
    $bw.Write([uint32]1) # image count
    $bw.Write([uint32]$freeFmt) # 13 = PNG (FreeImage id)
    $bw.Write([uint32]1) # mip count
    $bw.Write([uint32]$w); $bw.Write([uint32]$h)
    $bw.Write([uint32]0); $bw.Write([uint32]0) # is_lz4, decompressed size
    $bw.Write([uint32]$payload.Length)
    $bw.Write($payload)
    $bw.Flush()
    $bytes = $ms.ToArray()
    $ms.Dispose()
    return $bytes
}
$maskLeft = New-EmbeddedTex (New-HalfPngBytes 8 8 $true) 13 8 8
$maskRight = New-EmbeddedTex (New-HalfPngBytes 8 8 $false) 13 8 8
$fxDef = '{ "name": "pulse", "passes": [ { "material": "materials/effects/pulse.json" } ] }'
$scene = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 }
  },
  "objects": [
    { "id": 1, "name": "pulsed", "solid": true, "origin": "32 18 0", "size": "8 8", "color": "0.784314 0.313725 0.156863", "alpha": 1.0, "visible": true,
      "effects": [
        { "file": "effects/pulse/effect.json", "passes": [ { "combos": {
            "AUDIOPROCESSING": 0, "PULSECOLOR": 1, "PULSEALPHA": 0, "BLENDMODE": 9
          }, "constantshadervalues": {
            "ui_editor_properties_pulse_amount": 1, "ui_editor_properties_pulse_speed": 1,
            "ui_editor_properties_pulse_phase": 3.14159265, "ui_editor_properties_power": 1,
            "ui_editor_properties_pulse_bounds": "0 1",
            "ui_editor_properties_tint_low": "0.5 1 1", "ui_editor_properties_tint_high": "1 1 1",
            "ui_editor_properties_noise_amount": 0
          }, "textures": [null, "util/noise", "materials/mask_left.tex"] } ] },
        { "file": "effects/pulse/effect.json", "passes": [ { "combos": {
            "AUDIOPROCESSING": 3, "PULSECOLOR": 1, "PULSEALPHA": 0, "BLENDMODE": 9
          }, "constantshadervalues": {
            "ui_editor_properties_audio_amount": 1, "ui_editor_properties_audio_bounds": "0 0.25",
            "ui_editor_properties_audio_exponent": 1.5,
            "ui_editor_properties_frequency_min": 0, "ui_editor_properties_frequency_max": 5,
            "ui_editor_properties_pulse_amount": 1, "ui_editor_properties_power": 2,
            "ui_editor_properties_noise_amount": 0.3, "ui_editor_properties_noise_speed": 0.5,
            "ui_editor_properties_tint_low": "1 1 1", "ui_editor_properties_tint_high": "0.1 0.1 1"
          }, "textures": [null, "util/noise", "materials/mask_right.tex"] } ] }
      ] }
  ]
}
'@
$projectJson = '{ "type": "scene", "file": "scene.json", "title": "frame-blood synthetic stock pulse audio/mask/chain fixture" }'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Write-Text([string]$rel, [string]$text) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllText($full, $text, $utf8)
}
function Write-Bytes([string]$rel, [byte[]]$bytes) {
    $full = Join-Path $OutDir $rel
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $full) | Out-Null
    [System.IO.File]::WriteAllBytes($full, $bytes)
}
Write-Text "project.json" $projectJson
Write-Text "scene.json" $scene
Write-Text "effects/pulse/effect.json" $fxDef
Write-Bytes "materials/mask_left.tex" $maskLeft
Write-Bytes "materials/mask_right.tex" $maskRight
Write-Output ("wrote pulseaudio fixture in " + $OutDir)
