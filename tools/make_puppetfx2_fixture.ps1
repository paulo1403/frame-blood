# Generates the synthetic M3.62 puppet-with-non-spatial-effect fixture (loose project files):
# reuses the M3.2n .mdl puppet mesh/skeleton and adds a stock edgedetection effect.
#
# Output: tests/fixtures/we-puppetfx2/
# Usage:  pwsh -File tools/make_puppetfx2_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-puppetfx2"
}
$baseGen = Join-Path $PSScriptRoot "make_puppet_fixture.ps1"
& $baseGen -OutDir $OutDir
$scenePath = Join-Path $OutDir "scene.json"
$scene = Get-Content $scenePath -Raw | ConvertFrom-Json
$eff = [ordered]@{
    file = "effects/edgedetection/effect.json"
    visible = $true
    passes = @([ordered]@{
        combos = [ordered]@{ BLENDMODE = 0 }
        constantshadervalues = [ordered]@{
            alpha = "1.0"
            brightness = "1.0"
            outlinecolor = "1 0 0"
            outlinecolorbg = "1 1 1"
            detectthreshold = "0.3"
            detectmultiply = "1.5"
            size = "1.0"
        }
    })
}
$scene.objects[0] | Add-Member -NotePropertyName effects -NotePropertyValue @($eff) -Force
$scene | ConvertTo-Json -Depth 10 | Set-Content -Path $scenePath -NoNewline
$effDir = Join-Path $OutDir "effects\edgedetection"
New-Item -ItemType Directory -Force -Path $effDir | Out-Null
Set-Content -Path (Join-Path $effDir "effect.json") -Value '{ "name": "edgedetection", "passes": [ { "material": "materials/effects/edgedetection.json" } ] }' -NoNewline
Write-Output ("patched puppet edgedetection effect into " + $scenePath)
