# Generates the synthetic Wallpaper Engine scene fixture used by M3.0 smoke tests.
# Everything here is original/synthetic (solid colors, flat quads, tiny hand-made textures);
# no Wallpaper Engine art or stock assets are included.
#
# Output: tests/fixtures/we-scene/project.json and scene.pkg (or -OutDir).
# Usage:  pwsh -File tools/make_scene_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")

$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-scene"
}

function U32([uint32]$v) { return [BitConverter]::GetBytes($v) }
function U16([uint16]$v) { return [BitConverter]::GetBytes($v) }

# 8 ASCII characters + NUL terminator = 9 bytes (TEX section magic).
function Magic9([string]$m) {
    $b = New-Object byte[] 9
    $a = [Text.Encoding]::ASCII.GetBytes($m)
    [Array]::Copy($a, $b, 8)
    return $b
}

function Put([System.IO.MemoryStream]$ms, [byte[]]$bytes) {
    if ($bytes.Length -gt 0) { $ms.Write($bytes, 0, $bytes.Length) }
}

# Minimal deterministic LZ4 raw block encoder (greedy match search, valid for small inputs).
function ConvertTo-Lz4Block([byte[]]$src) {
    $ms = New-Object System.IO.MemoryStream
    $n = $src.Length
    $emit = {
        param([int]$litLen, [int]$srcStart, [int]$offset, [int]$matchLen)
        $tokLit = [Math]::Min($litLen, 15)
        $tokMatch = 0
        if ($matchLen -gt 0) { $tokMatch = [Math]::Min($matchLen - 4, 15) }
        $ms.WriteByte([byte](($tokLit -shl 4) -bor $tokMatch))
        if ($litLen -ge 15) {
            $x = $litLen - 15
            while ($x -ge 255) { $ms.WriteByte(255); $x -= 255 }
            $ms.WriteByte([byte]$x)
        }
        if ($litLen -gt 0) { $ms.Write($src, $srcStart, $litLen) }
        if ($matchLen -gt 0) {
            $ms.WriteByte([byte]($offset -band 0xFF))
            $ms.WriteByte([byte](($offset -shr 8) -band 0xFF))
            $ml = $matchLen - 4
            if ($ml -ge 15) {
                $y = $ml - 15
                while ($y -ge 255) { $ms.WriteByte(255); $y -= 255 }
                $ms.WriteByte([byte]$y)
            }
        }
    }
    $i = 0
    $litStart = 0
    while ($i -lt $n) {
        $bestLen = 0
        $bestOff = 0
        $maxOff = [Math]::Min($i, 65535)
        for ($off = 1; $off -le $maxOff; $off++) {
            $l = 0
            $maxL = $n - $i
            while ($l -lt $maxL -and $src[$i + $l] -eq $src[$i - $off + $l]) { $l++ }
            if ($l -gt $bestLen) {
                $bestLen = $l
                $bestOff = $off
                if ($bestLen -ge 259) { break }
            }
        }
        # Keep at least 5 trailing literals so the block obeys the LZ4 end-of-block rules.
        if ($bestLen -ge 4 -and ($n - ($i + $bestLen)) -ge 5) {
            & $emit ($i - $litStart) $litStart $bestOff $bestLen
            $i += $bestLen
            $litStart = $i
        } else {
            $i++
        }
    }
    if ($litStart -lt $n) { & $emit ($n - $litStart) $litStart 0 0 }
    return $ms.ToArray()
}

function ColorBlockIndices([uint16]$c0, [uint16]$c1, [byte[]]$indices) {
    $ms = New-Object System.IO.MemoryStream
    Put $ms (U16 $c0)
    Put $ms (U16 $c1)
    for ($i = 0; $i -lt 16; $i += 4) {
        $b = [byte](($indices[$i] -band 3) -bor (($indices[$i + 1] -band 3) -shl 2) -bor (($indices[$i + 2] -band 3) -shl 4) -bor (($indices[$i + 3] -band 3) -shl 6))
        $ms.WriteByte($b)
    }
    return $ms.ToArray()
}

function New-Tex {
    param(
        [uint32]$Format, [uint32]$Flags, [uint32]$TexW, [uint32]$TexH, [uint32]$ImgW, [uint32]$ImgH,
        [int]$Ver, [uint32]$MipW, [uint32]$MipH, [byte[]]$Payload, [uint32]$Decomp, [bool]$Lz4
    )
    $ms = New-Object System.IO.MemoryStream
    Put $ms (Magic9 "TEXV0005")
    Put $ms (Magic9 "TEXI0001")
    Put $ms (U32 $Format); Put $ms (U32 $Flags)
    Put $ms (U32 $TexW); Put $ms (U32 $TexH); Put $ms (U32 $ImgW); Put $ms (U32 $ImgH); Put $ms (U32 0)
    Put $ms (Magic9 ("TEXB000" + $Ver))
    Put $ms (U32 1) # image_count
    if ($Ver -ge 3) { Put $ms (U32 ([uint32]::MaxValue)) } # free_image_format = -1 (raw GPU pixels)
    if ($Ver -ge 4) { Put $ms (U32 0) } # is_video_mp4 = 0
    Put $ms (U32 1) # mip_count
    Put $ms (U32 $MipW); Put $ms (U32 $MipH)
    if ($Ver -ge 2) {
        if ($Lz4) { Put $ms (U32 1) } else { Put $ms (U32 0) }
        Put $ms (U32 $Decomp)
    }
    Put $ms (U32 $Payload.Length)
    Put $ms $Payload
    return $ms.ToArray()
}

function New-Pkg([object[]]$Entries) {
    $ms = New-Object System.IO.MemoryStream
    Put $ms (U32 8)
    Put $ms ([Text.Encoding]::ASCII.GetBytes("PKGV0002"))
    Put $ms (U32 $Entries.Count)
    $offset = 0
    $datas = @()
    foreach ($e in $Entries) {
        $pb = [Text.Encoding]::UTF8.GetBytes($e.Path)
        Put $ms (U32 $pb.Length)
        Put $ms $pb
        Put $ms (U32 $offset)
        Put $ms (U32 $e.Data.Length)
        $offset += $e.Data.Length
        $datas += ,$e.Data
    }
    foreach ($d in $datas) { Put $ms $d }
    return $ms.ToArray()
}

$utf8 = New-Object System.Text.UTF8Encoding($false)
function JsonBytes([string]$text) { return $utf8.GetBytes($text.Replace("`r`n", "`n")) }

# --- textures ---
# checker: 8x8 BC1 (format 7), TEXB0002 + LZ4 raw block.
#   Texel quadrants: top-left red, top-right green, bottom-left blue, bottom-right white.
$zero16 = New-Object byte[] 16
$rawChecker = New-Object System.IO.MemoryStream
$b = ColorBlockIndices ([uint16]0xF800) ([uint16]0xF800) $zero16 # red
Put $rawChecker $b
$b = ColorBlockIndices ([uint16]0x07E0) ([uint16]0x07E0) $zero16 # green
Put $rawChecker $b
$b = ColorBlockIndices ([uint16]0x001F) ([uint16]0x001F) $zero16 # blue
Put $rawChecker $b
$b = ColorBlockIndices ([uint16]0xFFFF) ([uint16]0xFFFF) $zero16 # white
Put $rawChecker $b
$checkerRaw = $rawChecker.ToArray()
$checkerLz4 = ConvertTo-Lz4Block $checkerRaw
$checkerTex = New-Tex -Format 7 -Flags 0 -TexW 8 -TexH 8 -ImgW 8 -ImgH 8 -Ver 2 -MipW 8 -MipH 8 -Payload $checkerLz4 -Decomp $checkerRaw.Length -Lz4 $true

# tint: 4x4 RGBA8888 (format 0), TEXB0001. Left half opaque white, right half white with alpha 128.
$tintPx = New-Object System.IO.MemoryStream
for ($y = 0; $y -lt 4; $y++) {
    for ($x = 0; $x -lt 4; $x++) {
        $a = if ($x -lt 2) { 255 } else { 128 }
        Put $tintPx ([byte[]]@(255, 255, 255, $a))
    }
}
$tintRaw = $tintPx.ToArray()
$tintTex = New-Tex -Format 0 -Flags 0 -TexW 4 -TexH 4 -ImgW 4 -ImgH 4 -Ver 1 -MipW 4 -MipH 4 -Payload $tintRaw -Decomp $tintRaw.Length -Lz4 $false

# bar: 2x2 solid yellow RGBA8888, TEXB0003 (free_image_format = -1).
$barRaw = New-Object byte[] 16
for ($i = 0; $i -lt 4; $i++) { $barRaw[$i * 4 + 0] = 255; $barRaw[$i * 4 + 1] = 255; $barRaw[$i * 4 + 2] = 0; $barRaw[$i * 4 + 3] = 255 }
$barTex = New-Tex -Format 0 -Flags 0 -TexW 2 -TexH 2 -ImgW 2 -ImgH 2 -Ver 3 -MipW 2 -MipH 2 -Payload $barRaw -Decomp $barRaw.Length -Lz4 $false

function New-SpriteTex {
    # M3.1b: animated texture, two RGBA8888 images (red frame 0, green frame 1) + TEXS0002 frame table.
    $ms = New-Object System.IO.MemoryStream
    Put $ms (Magic9 "TEXV0005")
    Put $ms (Magic9 "TEXI0001")
    Put $ms (U32 0); Put $ms (U32 4) # RGBA8888, flags IS_GIF
    Put $ms (U32 4); Put $ms (U32 2); Put $ms (U32 4); Put $ms (U32 2); Put $ms (U32 0)
    Put $ms (Magic9 "TEXB0002")
    Put $ms (U32 2) # image_count
    foreach ($rgb in @(@(220, 30, 30), @(30, 200, 60))) {
        Put $ms (U32 1); Put $ms (U32 4); Put $ms (U32 2)
        Put $ms (U32 0); Put $ms (U32 0); Put $ms (U32 32) # raw, decomp unused, 32 bytes
        for ($i = 0; $i -lt 8; $i++) { $ms.WriteByte([byte]$rgb[0]); $ms.WriteByte([byte]$rgb[1]); $ms.WriteByte([byte]$rgb[2]); $ms.WriteByte(255) }
    }
    Put $ms (Magic9 "TEXS0002")
    Put $ms (U32 2) # frame_count
    foreach ($img in 0, 1) {
        Put $ms (U32 $img)
        Put $ms ([BitConverter]::GetBytes([single]0.5)) # 0.5s per frame
        foreach ($v in 0.0, 0.0, 4.0, 0.0, 0.0, 2.0) { Put $ms ([BitConverter]::GetBytes([single]$v)) }
    }
    return $ms.ToArray()
}
$spriteTex = New-SpriteTex

# --- scene JSON (64 x 36 ortho scene, origin bottom-left, angles in radians) ---
$sceneJson = @'
{
  "version": 1,
  "general": {
    "clearenabled": true,
    "clearcolor": "0.1 0.2 0.3",
    "orthogonalprojection": { "width": 64, "height": 36 },
    "cameraparallax": true,
    "cameraparallaxamount": 1.0,
    "cameraparallaxdelay": 0.0,
    "cameraparallaxmouseinfluence": 1.0
  },
  "objects": [
    { "id": 1, "name": "panel", "solid": true, "origin": "52 10 0", "size": "20 12", "color": "0.2 0.4 0.6", "alpha": 1.0, "visible": true },
    { "id": 2, "name": "checker-bc1", "image": "models/checker.json", "origin": "12 18 0", "size": "16 16", "scale": "1 1 1", "angles": "0 0 0", "color": "1 1 1", "alpha": 1.0, "visible": true },
    { "id": 3, "name": "tint-rgba", "image": "models/tint.json", "origin": "48 22 0", "size": "8 8", "scale": "1 1 1", "angles": "0 0 0", "alpha": 0.5, "color": "1 0.5 0.5", "visible": { "user": "show_tint", "value": true } },
    { "id": 4, "name": "rot-bar", "image": "models/bar.json", "origin": "32 18 0", "size": "8 2", "angles": "0 0 1.5707963267948966", "visible": true },
    { "id": 5, "name": "dust", "particle": "particles/dust.json", "visible": true,
      "instanceoverride": { "count": 1.25, "rate": 0.5, "lifetime": 1.1, "size": 1.4, "alpha": 1.0, "speed": 0.8, "colorn": "1 0.85 0.95" } },
    { "id": 6, "name": "hidden", "image": "models/checker.json", "origin": "32 18 0", "size": "64 36", "visible": false },
    { "id": 7, "name": "missing", "image": "models/missing.json", "origin": "0 0 0", "size": "4 4", "visible": true },
    { "id": 8, "name": "parent-green", "solid": true, "origin": "56 30 0", "size": "4 4", "color": "0 1 0", "alpha": 1.0, "visible": true },
    { "id": 9, "name": "child-magenta", "solid": true, "parent": 8, "origin": "2 -4 0", "size": "4 4", "color": "1 0 1", "alpha": 1.0, "visible": true },
    { "id": 10, "name": "parallax-marker", "solid": true, "origin": "10 4 0", "size": "4 4", "color": "1 0.5 0", "alpha": 1.0, "visible": true, "parallaxDepth": [0.1, 0] },
    { "id": 11, "name": "mover", "solid": true, "origin": { "value": "6 30 0", "animation": {
        "options": { "fps": 10, "length": 10, "mode": "loop", "wraploop": false },
        "c0": [
          { "frame": 0, "value": 6, "front": { "enabled": false } },
          { "frame": 10, "value": 22, "back": { "enabled": false } }
        ] } }, "size": "4 4", "color": "1 0.4 0.2", "alpha": 1.0, "visible": true },
    { "id": 12, "name": "sprite-check", "image": "models/sprite.json", "origin": "44 30 0", "size": "8 4", "visible": true },
    { "id": 13, "name": "fade", "solid": true, "origin": "30 28 0", "size": "4 4", "color": "0.2 0.6 1", "alpha": { "value": 1.0, "animation": {
        "options": { "fps": 10, "length": 10, "mode": "loop" },
        "c0": [
          { "frame": 0, "value": 1.0, "front": { "enabled": false } },
          { "frame": 10, "value": 0.25, "back": { "enabled": false } }
        ] } }, "visible": true },
    { "id": 14, "name": "fx-gpu", "image": "models/checker.json", "origin": "26 6 0", "size": "8 8", "visible": true,
      "effects": [
        { "file": "effects/tint/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_color": "0.5 1 0.9" } } ] },
        { "file": "effects/opacity/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_opacity": 0.75 } } ] },
        { "file": "effects/scroll/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_speed": "0.01 0", "ui_editor_properties_repeat": "1 1" } } ] }
      ] },
    { "id": 15, "name": "sparks", "particle": "particles/sparks.json", "visible": true },
    { "id": 16, "name": "fx-blur-gpu", "solid": true, "origin": "52 30 0", "size": "4 4", "color": "1 0 0", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/blur/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_scale": "0.5 0.5" } } ] } ] },
    { "id": 17, "name": "swirl", "particle": "particles/swirl.json", "visible": true },
    { "id": 18, "name": "script-dot", "solid": true, "origin": { "value": "24 6 0", "script": "export function update(value) { return [value[0] + (engine.runtime - Math.floor(engine.runtime)) * 2.0, value[1], 0]; }" }, "size": "2 2", "color": "1 0.8 0.2", "alpha": 1.0, "visible": true },
    { "id": 19, "name": "comet", "particle": "particles/comet.json", "visible": true,
      "instanceoverride": { "size": { "value": 1.0, "script": "export function update(value) { return 0.8 + 0.3 * Math.sin(engine.runtime * 4.0); }" } } },
    { "id": 20, "name": "script-prop", "solid": true, "origin": { "value": "60 4 0", "script": "export function update(value) { const k = thisScene.width / 640; return [thisLayer.origin[0] + k, thisLayer.origin[1], 0]; }" }, "size": "2 2", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/tint/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_color": { "value": "1 1 1", "script": "export function update(value) { const p = userProperties.accent; const a = 0.6 + 0.4 * audio.level; return [p[0] / 255 * a, p[1] / 255 * a, p[2] / 255 * a]; }" } } } ] } ] },
    { "id": 21, "name": "puppet", "image": "models/twist.json", "origin": "50 10 0", "visible": true,
      "animationlayers": [
        { "animation": 1, "rate": 1.0, "blend": 1.0, "visible": true, "additive": false, "blendin": true, "blendtime": 0.25, "name": "wave" },
        { "animation": 2, "rate": 1.0, "visible": true, "additive": true, "name": "kick",
          "blend": { "value": 0.5, "animation": { "options": { "fps": 10, "length": 20, "mode": "single" }, "c0": [ { "frame": 0, "value": 0.25, "front": { "enabled": false } }, { "frame": 20, "value": 0.5, "back": { "enabled": false } } ] } } },
        { "statemachine": "main", "rate": 1.0, "blend": 0.5, "visible": true, "additive": false, "name": "sm" }
      ],
      "color": { "value": "1 1 1", "script": "export function update(value) { const a = thisLayer.getAnimationLayer(0); if (engine.runtime < 0.3) { a.pause(); a.setFrame(1); } else if (engine.runtime < 1.0) { a.play(); } else { a.setFrame(3); a.play(); } const b = thisLayer.getAnimationLayer(2); if (engine.runtime < 0.4) { b.setBlendParameter(\"reach\", 0.75); } else { b.requestTarget(\"wave\"); } return value; }" } },
    { "id": 22, "name": "puppet-tip", "parent": 21, "attachment": "handtip", "solid": true, "origin": "0 0 0", "size": "2 2", "color": "1 1 0", "alpha": 1.0, "visible": true },
    { "id": 23, "name": "fx-color", "solid": true, "origin": "62 22 0", "size": "4 4", "color": "0.8 0.2 0.4", "alpha": 1.0, "visible": true,
      "effects": [
        { "file": "effects/saturation/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_saturation": 0.0 } } ] },
        { "file": "effects/contrast/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_contrast": 1.5 } } ] },
        { "file": "effects/hue/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_hue": 30.0 } } ] },
        { "file": "effects/colorize/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_color": "1 0.6 0.2", "ui_editor_properties_strength": 0.5 } } ] },
        { "file": "effects/vibrance/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_vibrance": 0.6 } } ] },
        { "file": "effects/levels/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_black": 0.1, "ui_editor_properties_white": 0.9 } } ] },
        { "file": "effects/invert/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_amount": 0.25 } } ] },
        { "file": "effects/sepia/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_amount": 0.3 } } ] },
        { "file": "effects/temperature/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_temperature": 0.2, "ui_editor_properties_tint": 0.1 } } ] },
        { "file": "effects/posterize/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_levels": 6.0 } } ] }
      ] },
    { "id": 24, "name": "fx-dirblur", "solid": true, "origin": "58 29 0", "size": "4 4", "color": "0.9 0.4 0.2", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/directionalblur/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_angle": 30.0, "ui_editor_properties_length": 1.5 } } ] } ] },
    { "id": 25, "name": "fx-glow", "solid": true, "origin": "58 6 0", "size": "4 4", "color": "0.9 0.8 0.3", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/glow/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_scale": "1 1", "ui_editor_properties_intensity": 0.8 } } ] } ] },
    { "id": 26, "name": "fx-bloom", "solid": true, "origin": "58 24 0", "size": "4 4", "color": "0.9 0.9 0.9", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/bloom/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_scale": "1 1", "ui_editor_properties_intensity": 0.7, "ui_editor_properties_threshold": 0.5 } } ] } ] },
    { "id": 27, "name": "fx-pixel", "image": "models/checker.json", "origin": "48 8 0", "size": "16 8", "visible": true,
      "effects": [ { "file": "effects/pixelate/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_scale": "1 1" } } ] } ] },
    { "id": 28, "name": "fx-chroma", "solid": true, "origin": "34 26 0", "size": "4 4", "color": "1 1 1", "alpha": 1.0, "visible": true,
      "effects": [ { "file": "effects/chromaticaberration/effect.json", "passes": [ { "constantshadervalues": { "ui_editor_properties_strength": 0.2 } } ] } ] }
  ]
}
'@

$checkerModel = '{ "material": "materials/checker.json", "autosize": false, "width": 8, "height": 8 }'
$tintModel = '{ "material": "materials/tint.json", "autosize": false, "width": 4, "height": 4 }'
$barModel = '{ "material": "materials/bar.json", "autosize": false, "width": 2, "height": 2 }'
$spriteModel = '{ "material": "materials/sprite.json", "autosize": false, "width": 4, "height": 2 }'

$checkerMat = '{ "passes": [ { "blending": "normal", "shader": "genericimage2", "textures": ["materials/checker.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$tintMat = '{ "passes": [ { "blending": "translucent", "shader": "genericimage2", "textures": ["materials/tint.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$barMat = '{ "passes": [ { "blending": "normal", "shader": "genericimage2", "textures": ["materials/bar.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$spriteMat = '{ "passes": [ { "blending": "normal", "shader": "genericimage2", "textures": ["materials/sprite.tex"], "combos": { "SPRITESHEET": 1 }, "constantshadervalues": {} } ] }'

# --- M3.1c particle assets: 2x2 RGBA dust sprite (TEXB0001) + particle system ---
$dustMs = New-Object System.IO.MemoryStream
Put $dustMs (Magic9 "TEXV0005"); Put $dustMs (Magic9 "TEXI0001")
Put $dustMs (U32 0); Put $dustMs (U32 0) # RGBA8888, linear
Put $dustMs (U32 2); Put $dustMs (U32 2); Put $dustMs (U32 2); Put $dustMs (U32 2); Put $dustMs (U32 0)
Put $dustMs (Magic9 "TEXB0001")
Put $dustMs (U32 1); Put $dustMs (U32 1); Put $dustMs (U32 2); Put $dustMs (U32 2)
$dustRaw = New-Object byte[] 16
for ($i = 0; $i -lt 4; $i++) { $dustRaw[$i * 4 + 0] = 255; $dustRaw[$i * 4 + 1] = 220; $dustRaw[$i * 4 + 2] = 120; $dustRaw[$i * 4 + 3] = 255 }
Put $dustMs (U32 $dustRaw.Length); Put $dustMs $dustRaw
$dustTex = $dustMs.ToArray()

$dustJson = @'
{
  "material": "materials/dust.json",
  "maxcount": 64,
  "starttime": 0.6,
  "flags": 0,
  "emitter": [
    { "name": "boxrandom", "rate": 22, "origin": "32 18 0", "distancemin": "0 0 0", "distancemax": "1.2 1.2 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 0.7, "max": 1.1 },
    { "name": "sizerandom", "min": 0.7, "max": 1.2 },
    { "name": "colorrandom", "min": "255 200 90", "max": "255 240 170" },
    { "name": "velocityrandom", "min": "-2.2 -1.5 0", "max": "2.2 1.5 0" }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 -0.4 0", "drag": 0.1 },
    { "name": "alphafade", "fadeintime": 0.1, "fadeouttime": 0.3 },
    { "name": "oscillatesize", "frequencymin": 0.8, "frequencymax": 1.6, "scalemin": 0.8, "scalemax": 1.3, "phasemin": 0, "phasemax": 6.2831853, "blendinstart": 0, "blendinend": 0.15, "blendoutstart": 0.85, "blendoutend": 1.0 },
    { "name": "oscillateposition", "frequencymin": 0.5, "frequencymax": 1.0, "scalemin": 0.4, "scalemax": 0.9, "phasemin": 0, "phasemax": 6.2831853, "mask": "1 1 0", "blendinstart": 0, "blendinend": 0.1, "blendoutstart": 0.9, "blendoutend": 1.0 }
  ],
  "renderer": [ { "name": "sprite" } ]
}
'@
$dustMat = '{ "passes": [ { "blending": "translucent", "shader": "genericparticle", "textures": ["materials/dust.tex"], "combos": {}, "constantshadervalues": { "ui_editor_properties_overbright": 1.0 } } ] }'

# sparks: additive cyan particle system (sphererandom emitter, movement + alphafade + sizechange)
$sparksMs = New-Object System.IO.MemoryStream
Put $sparksMs (Magic9 "TEXV0005"); Put $sparksMs (Magic9 "TEXI0001")
Put $sparksMs (U32 0); Put $sparksMs (U32 0)
Put $sparksMs (U32 2); Put $sparksMs (U32 2); Put $sparksMs (U32 2); Put $sparksMs (U32 2); Put $sparksMs (U32 0)
Put $sparksMs (Magic9 "TEXB0001")
Put $sparksMs (U32 1); Put $sparksMs (U32 1); Put $sparksMs (U32 2); Put $sparksMs (U32 2)
$sparksRaw = New-Object byte[] 16
for ($i = 0; $i -lt 4; $i++) { $sparksRaw[$i * 4 + 0] = 120; $sparksRaw[$i * 4 + 1] = 240; $sparksRaw[$i * 4 + 2] = 255; $sparksRaw[$i * 4 + 3] = 255 }
Put $sparksMs (U32 $sparksRaw.Length); Put $sparksMs $sparksRaw
$sparksTex = $sparksMs.ToArray()

$sparksJson = @'
{
  "material": "materials/sparks.json",
  "maxcount": 48,
  "starttime": 0.4,
  "flags": 0,
  "emitter": [
    { "name": "sphererandom", "rate": 16, "origin": "36 33 0", "distancemin": 0.3, "distancemax": 1.2, "directions": "1 1 0", "speedmin": 0.4, "speedmax": 1.1 }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 0.4, "max": 0.8 },
    { "name": "sizerandom", "min": 0.8, "max": 1.6 },
    { "name": "colorrandom", "min": "80 220 255", "max": "160 255 255" }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 -0.2 0", "drag": 0.3 },
    { "name": "alphafade", "fadeintime": 0.05, "fadeouttime": 0.5 },
    { "name": "sizechange", "starttime": 0, "endtime": 1, "startvalue": 1.0, "endvalue": 0.4 },
    { "name": "oscillatealpha", "frequencymin": 1.0, "frequencymax": 1.5, "scalemin": 0.7, "scalemax": 1.0, "phasemin": 0, "phasemax": 6.2831853, "blendinstart": 0, "blendinend": 0.1, "blendoutstart": 0.9, "blendoutend": 1.0 }
  ],
  "renderer": [ { "name": "spritetrail", "length": 0.15, "minlength": 0.6, "maxlength": 1.6 } ]
}
'@
$sparksMat = '{ "passes": [ { "blending": "additive", "shader": "genericparticle", "textures": ["materials/sparks.tex"], "combos": {}, "constantshadervalues": { "ui_editor_properties_overbright": 1.0 } } ] }'

$swirlJson = @'
{
  "material": "materials/dust.json",
  "maxcount": 48,
  "starttime": 0.4,
  "flags": 0,
  "controlpoint": [ { "id": 0, "offset": "6 12 0" } ],
  "emitter": [
    { "name": "boxrandom", "rate": 14, "origin": "6 12 0", "distancemin": "0 0 0", "distancemax": "0.5 0.5 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 0.8, "max": 1.2 },
    { "name": "sizerandom", "min": 0.9, "max": 1.5 },
    { "name": "colorrandom", "min": "180 255 180", "max": "255 255 220" },
    { "name": "velocityrandom", "min": "-0.3 -0.3 0", "max": "0.3 0.3 0" },
    { "name": "turbulentvelocityrandom", "forward": "1 0 0", "offset": 0, "scale": 0.6, "speedmin": 3, "speedmax": 5, "phasemin": 0, "phasemax": 1, "timescale": 1.0 }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 0 0", "drag": 0.2 },
    { "name": "turbulence", "scale": 0.12, "timescale": 1.0, "speedmin": 8, "speedmax": 14, "phasemin": 0, "phasemax": 0.5, "mask": "1 1 0", "blendinstart": 0, "blendinend": 0.1, "blendoutstart": 0.9, "blendoutend": 1.0 },
    { "name": "controlpointattract", "controlpoint": 0, "origin": "0 0 0", "scale": 4, "threshold": 20, "blendinstart": 0, "blendinend": 0.1, "blendoutstart": 0.9, "blendoutend": 1.0 }
  ],
  "children": [ { "name": "particles/swirlkid.json", "type": "static", "origin": "6 12 0", "angles": "0 0 0.5", "scale": "1.1 1.1 1" } ],
  "renderer": [ { "name": "sprite" } ]
}
'@

$swirlKidJson = @'
{
  "material": "materials/dust.json",
  "maxcount": 8,
  "starttime": 0,
  "flags": 0,
  "emitter": [ { "name": "boxrandom", "rate": 0, "origin": "0 0 0", "distancemin": "0 0 0", "distancemax": "0.3 0.3 0", "directions": "1 1 0", "instantaneous": 3 } ],
  "initializer": [
    { "name": "lifetimerandom", "min": 5, "max": 5 },
    { "name": "sizerandom", "min": 0.9, "max": 1.3 },
    { "name": "colorrandom", "min": "200 255 255", "max": "255 255 255" }
  ],
  "operator": [ { "name": "movement", "gravity": "0 0 0", "drag": 0 } ],
  "renderer": [ { "name": "sprite" } ]
}
'@

$cometJson = @'
{
  "material": "materials/dust.json",
  "maxcount": 24,
  "starttime": 0.3,
  "flags": 0,
  "emitter": [
    { "name": "boxrandom", "rate": 5, "origin": "58 20 0", "distancemin": "0 0 0", "distancemax": "0.3 0.3 0", "directions": "1 1 0" }
  ],
  "initializer": [
    { "name": "lifetimerandom", "min": 0.8, "max": 1.2 },
    { "name": "sizerandom", "min": 1.6, "max": 2.2 },
    { "name": "colorrandom", "min": "200 235 255", "max": "255 255 255" },
    { "name": "velocityrandom", "min": "-7 -0.5 0", "max": "-4 1.5 0" }
  ],
  "operator": [
    { "name": "movement", "gravity": "0 0 0", "drag": 0.1 },
    { "name": "alphafade", "fadeintime": 0.05, "fadeouttime": 0.2 }
  ],
  "renderer": [ { "name": "ropetrail", "length": 0.5 } ]
}
'@

$projectJson = @'
{
  "type": "scene",
  "file": "scene.json",
  "title": "frame-blood synthetic scene fixture",
  "description": "Synthetic M3.1c test scene (solid fills, BC1+LZ4, RGBA8888, rotation, parent transform, parallax, linear origin timeline, alpha timeline, TEXS sprite sheet with SPRITESHEET combo, dust particle system, tint/opacity/scroll effects on fx-gpu). No Wallpaper Engine assets.",
  "version": 1,
  "general": {
    "properties": {
      "accent": { "value": "30 200 255" }
    }
  }
}
'@

# M3.2n/o puppet: MDLV0019 mesh + MDLS0002 two-bone skeleton (root + hand default pose +3,+2),
# MDAT0001 "handtip" attachment on the hand bone, MDLA0005 clips "wave" (loop override) and
# "kick" (mirror additive) with material materials/twist.json and an 8x4 red/green texture.
function TwistAttAnim {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    Put $ms (Magic9 "MDAT0001")
    $endPos = $ms.Position
    $bw.Write([uint32]0); $bw.Write([uint16]1); $bw.Write([uint16]1)
    Put $ms ([Text.Encoding]::UTF8.GetBytes("handtip")); $bw.Write([byte]0)
    foreach ($f in @(1.0,0.0,0.0,0.0, 0.0,1.0,0.0,0.0, 0.0,0.0,1.0,0.0, 6.0,0.0,0.0,1.0)) { $bw.Write([single]$f) }
    $bw.Flush()
    $att = $ms.ToArray()
    [BitConverter]::GetBytes([uint32]$att.Length).CopyTo($att, $endPos)
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    Put $ms (Magic9 "MDLA0005")
    $endPos = $ms.Position
    $bw.Write([uint32]0); $bw.Write([uint32]2)
    $one = @(1.0,1.0,1.0); $zero = @(0.0,0.0,0.0)
    $bw.Write([uint32]1); $bw.Write([uint32]0)
    Put $ms ([Text.Encoding]::UTF8.GetBytes("wave")); $bw.Write([byte]0)
    Put $ms ([Text.Encoding]::UTF8.GetBytes("loop")); $bw.Write([byte]0)
    $bw.Write([single]2.0); $bw.Write([uint32]4); $bw.Write([uint32]0); $bw.Write([uint32]2)
    $bw.Write([uint32]0); $bw.Write([uint32]((4+1)*36))
    for ($i = 0; $i -le 4; $i++) { foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $one) { $bw.Write([single]$f) } }
    $bw.Write([uint32]0); $bw.Write([uint32]((4+1)*36))
    foreach ($hx in @(3.0,6.0,9.0,6.0,3.0)) { $bw.Write([single]$hx); $bw.Write([single]2.0); $bw.Write([single]0.0); foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $one) { $bw.Write([single]$f) } }
    # extra track 0 (channel overlay blend weights per frame)
    $bw.Write([uint32]1); $bw.Write([uint32]0); $bw.Write([uint32](5*4))
    foreach ($val in @(0.0,1.0,0.0,1.0,0.3)) { $bw.Write([single]$val) }
    for ($i = 0; $i -lt 30; $i++) { $bw.Write([byte]0) }
    $bw.Write([uint32]2); $bw.Write([uint32]0)
    Put $ms ([Text.Encoding]::UTF8.GetBytes("kick")); $bw.Write([byte]0)
    Put $ms ([Text.Encoding]::UTF8.GetBytes("mirror")); $bw.Write([byte]0)
    $bw.Write([single]4.0); $bw.Write([uint32]2); $bw.Write([uint32]0); $bw.Write([uint32]2)
    $bw.Write([uint32]0); $bw.Write([uint32]((2+1)*36))
    for ($i = 0; $i -le 2; $i++) { foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $one) { $bw.Write([single]$f) } }
    $bw.Write([uint32]0); $bw.Write([uint32]((2+1)*36))
    foreach ($hx in @(3.0,1.0,3.0)) { $bw.Write([single]$hx); $bw.Write([single]2.0); $bw.Write([single]0.0); foreach ($f in $zero) { $bw.Write([single]$f) }; foreach ($f in $one) { $bw.Write([single]$f) } }
    $bw.Write([uint32]0); for ($i = 0; $i -lt 30; $i++) { $bw.Write([byte]0) }
    $bw.Flush()
    $anim = $ms.ToArray()
    [BitConverter]::GetBytes([uint32]$anim.Length).CopyTo($anim, $endPos)
    return @{ Att = $att; Anim = $anim }
}
function TwistMdl([string]$mat) {
    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)
    Put $ms (Magic9 "MDLV0019")
    $bw.Write([uint32]0x01800009); $bw.Write([uint32]1); $bw.Write([uint32]2)
    Put $ms ([Text.Encoding]::UTF8.GetBytes($mat)); $bw.Write([byte]0)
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
    # M3.2r channelmap submesh (kind 2, rigid hand bone, uv4 first pair) - fractional quad off pixel grid
    Put $ms ([Text.Encoding]::UTF8.GetBytes("materials/channelov.json")); $bw.Write([byte]0)
    $bw.Write([uint32]2); $bw.Write([uint32]1)
    for ($i = 0; $i -lt 6; $i++) { $bw.Write([single]0) }
    $bw.Write([uint32]0x00800021)
    $och = @(
        @(0.3,-2.1, 0.0,1.0), @(6.2,-2.1, 1.0,1.0), @(6.2,2.3, 1.0,0.0), @(0.3,2.3, 0.0,0.0)
    )
    $bw.Write([uint32]($och.Count * 44))
    foreach ($v in $och) {
        $bw.Write([single]$v[0]); $bw.Write([single]$v[1]); $bw.Write([single]0)
        $bw.Write([uint32]1); $bw.Write([uint32]0); $bw.Write([uint32]0); $bw.Write([uint32]0)
        $bw.Write([single]$v[2]); $bw.Write([single]$v[3]); $bw.Write([single]0); $bw.Write([single]0)
    }
    $bw.Write([uint32](6 * 2))
    foreach ($i in @(0,1,2, 0,2,3)) { $bw.Write([uint16]$i) }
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
    $hand = @(1.0,0.0,0.0,0.0, 0.0,1.0,0.0,0.0, 0.0,0.0,1.0,0.0, 3.0,2.0,0.0,1.0)
    foreach ($f in $hand) { $bw.Write([single]$f) }
    $bw.Flush()
    $skelBytes = $ms.ToArray()
    [BitConverter]::GetBytes([uint32]($meshBytes.Length + $skelBytes.Length)).CopyTo($skelBytes, 9)
    $aa = TwistAttAnim
    $attBytes = $aa.Att
    $animBytes = $aa.Anim
    $base = $meshBytes.Length + $skelBytes.Length
    [BitConverter]::GetBytes([uint32]($base + $attBytes.Length)).CopyTo($attBytes, 9)
    $base += $attBytes.Length
    [BitConverter]::GetBytes([uint32]($base + $animBytes.Length)).CopyTo($animBytes, 9)
    [byte[]]$all = $meshBytes + $skelBytes + $attBytes + $animBytes
    $all += [byte]0
    return $all
}
$twistMdl = TwistMdl "materials/twist.json"
$twistModel = @'
{
  "puppet": "models/twist.mdl",
  "width": 12,
  "height": 6,
  "statemachines": {
    "main": {
      "initial": "run",
      "blendparameters": [ { "name": "reach", "min": 0.0, "max": 1.0, "default": 0.25 } ],
      "blendanimations": {
        "runblend": {
          "parameter": "reach",
          "samples": [
            { "animation": 1, "threshold": 0.0 },
            { "animation": 2, "threshold": 1.0 }
          ]
        }
      },
      "states": [
        { "name": "run", "blend": "runblend", "loop": true, "rate": 1.0 },
        { "name": "wave2", "animation": 1, "loop": false, "rate": 1.0 }
      ],
      "targets": [
        { "name": "run", "entry": "run" },
        { "name": "wave", "entry": "wave2" }
      ],
      "transitions": [
        { "from": "run", "to": "wave2", "on": "wave", "blend": 0.25 },
        { "from": "wave2", "to": "run", "on": "complete", "blend": 0.25 }
      ]
    }
  }
}
'@
$twistMat = '{ "passes": [ { "blending": "translucent", "shader": "genericimage2", "textures": ["materials/twist.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$tms = New-Object System.IO.MemoryStream
Put $tms (Magic9 "TEXV0005"); Put $tms (Magic9 "TEXI0001")
$tbw = New-Object System.IO.BinaryWriter($tms)
$tbw.Write([uint32]0); $tbw.Write([uint32]0)
$tbw.Write([uint32]8); $tbw.Write([uint32]4); $tbw.Write([uint32]8); $tbw.Write([uint32]4); $tbw.Write([uint32]0)
Put $tms (Magic9 "TEXB0001")
$tbw.Write([uint32]1); $tbw.Write([uint32]1); $tbw.Write([uint32]8); $tbw.Write([uint32]4)
$traw = New-Object byte[] (8 * 4 * 4)
for ($y = 0; $y -lt 4; $y++) { for ($x = 0; $x -lt 8; $x++) {
    $o = ($y * 8 + $x) * 4
    if ($x -lt 4) { $traw[$o] = 255 } else { $traw[$o+1] = 255 }
    $traw[$o+3] = 255
} }
$tbw.Write([uint32]$traw.Length); Put $tms $traw; $tbw.Flush()
$twistTex = $tms.ToArray()
# M3.2r channel overlay material + 2x2 blue texture
$ovMat = '{ "passes": [ { "blending": "translucent", "shader": "puppettexturechannels", "textures": ["materials/channelov.tex"], "combos": {}, "constantshadervalues": {} } ] }'
$oms = New-Object System.IO.MemoryStream
Put $oms (Magic9 "TEXV0005"); Put $oms (Magic9 "TEXI0001")
$obw = New-Object System.IO.BinaryWriter($oms)
$obw.Write([uint32]0); $obw.Write([uint32]0)
$obw.Write([uint32]2); $obw.Write([uint32]2); $obw.Write([uint32]2); $obw.Write([uint32]2); $obw.Write([uint32]0)
Put $oms (Magic9 "TEXB0001")
$obw.Write([uint32]1); $obw.Write([uint32]1); $obw.Write([uint32]2); $obw.Write([uint32]2)
$oraw = New-Object byte[] 16
for ($i = 0; $i -lt 4; $i++) { $oraw[$i*4+2] = 255; $oraw[$i*4+3] = 255 }
$obw.Write([uint32]$oraw.Length); Put $oms $oraw; $obw.Flush()
$ovTex = $oms.ToArray()

$entries = @(
    @{ Path = "scene.json"; Data = (JsonBytes $sceneJson) },
    @{ Path = "models/checker.json"; Data = (JsonBytes $checkerModel) },
    @{ Path = "materials/checker.json"; Data = (JsonBytes $checkerMat) },
    @{ Path = "materials/checker.tex"; Data = $checkerTex },
    @{ Path = "models/tint.json"; Data = (JsonBytes $tintModel) },
    @{ Path = "materials/tint.json"; Data = (JsonBytes $tintMat) },
    @{ Path = "materials/tint.tex"; Data = $tintTex },
    @{ Path = "models/bar.json"; Data = (JsonBytes $barModel) },
    @{ Path = "materials/bar.json"; Data = (JsonBytes $barMat) },
    @{ Path = "materials/bar.tex"; Data = $barTex },
    @{ Path = "models/sprite.json"; Data = (JsonBytes $spriteModel) },
    @{ Path = "materials/sprite.json"; Data = (JsonBytes $spriteMat) },
    @{ Path = "materials/sprite.tex"; Data = $spriteTex },
    @{ Path = "particles/dust.json"; Data = (JsonBytes $dustJson) },
    @{ Path = "materials/dust.json"; Data = (JsonBytes $dustMat) },
    @{ Path = "materials/dust.tex"; Data = $dustTex },
    @{ Path = "particles/sparks.json"; Data = (JsonBytes $sparksJson) },
    @{ Path = "materials/sparks.json"; Data = (JsonBytes $sparksMat) },
    @{ Path = "materials/sparks.tex"; Data = $sparksTex },
    @{ Path = "particles/swirl.json"; Data = (JsonBytes $swirlJson) },
    @{ Path = "particles/swirlkid.json"; Data = (JsonBytes $swirlKidJson) },
    @{ Path = "particles/comet.json"; Data = (JsonBytes $cometJson) },
    @{ Path = "models/twist.json"; Data = (JsonBytes $twistModel) },
    @{ Path = "models/twist.mdl"; Data = $twistMdl },
    @{ Path = "materials/twist.json"; Data = (JsonBytes $twistMat) },
    @{ Path = "materials/twist.tex"; Data = $twistTex },
    @{ Path = "materials/channelov.json"; Data = (JsonBytes $ovMat) },
    @{ Path = "materials/channelov.tex"; Data = $ovTex }
)
$pkg = New-Pkg $entries

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
[System.IO.File]::WriteAllBytes((Join-Path $OutDir "project.json"), (JsonBytes $projectJson))
[System.IO.File]::WriteAllBytes((Join-Path $OutDir "scene.pkg"), $pkg)
Write-Output ("wrote " + (Join-Path $OutDir "project.json") + " and scene.pkg (" + $pkg.Length + " bytes)")
