# Generates the M3.67 preview fixture (loose files).
# Output: tests/fixtures/we-preview/
# Usage: pwsh -File tools/make_preview_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path $root "tests\fixtures\we-preview"
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# scene project: clear color 0.1 0.2 0.3, no objects
$project = @{ type = "scene"; file = "scene.json"; title = "frame-blood preview fixture" } | ConvertTo-Json
Set-Content -Path (Join-Path $OutDir "project.json") -Value $project -Encoding UTF8
$scene = @{
    version = 1
    general = @{
        clearenabled = $true
        clearcolor = "0.1 0.2 0.3"
        orthogonalprojection = @{ width = 64; height = 36 }
    }
    objects = @()
} | ConvertTo-Json -Depth 5
Set-Content -Path (Join-Path $OutDir "scene.json") -Value $scene -Encoding UTF8

# red.png 64x36 solid red
Add-Type -AssemblyName System.Drawing
$bmp = New-Object System.Drawing.Bitmap 64, 36
$g = [System.Drawing.Graphics]::FromImage($bmp)
$g.Clear([System.Drawing.Color]::Red)
$g.Dispose()
$bmp.Save((Join-Path $OutDir "red.png"), [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()

# clip.mp4 copy
$mp4Src = Join-Path $root "tests\fixtures\we-video\materials\clip.mp4"
if (Test-Path $mp4Src) {
    Copy-Item -Path $mp4Src -Destination (Join-Path $OutDir "clip.mp4") -Force
} else {
    throw "source mp4 not found: $mp4Src"
}
Write-Host "Fixture written to $OutDir"