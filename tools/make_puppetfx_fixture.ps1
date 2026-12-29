# Generates the synthetic M3.61 puppet-with-spatial-effect fixture (loose project files):
# reuses the M3.2n .mdl puppet mesh/skeleton and adds a stock waterwaves effect.
#
# Output: tests/fixtures/we-puppetfx/
# Usage:  pwsh -File tools/make_puppetfx_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-puppetfx"
}
$baseGen = Join-Path $PSScriptRoot "make_puppet_fixture.ps1"
& $baseGen -OutDir $OutDir
$scenePath = Join-Path $OutDir "scene.json"
$scene = Get-Content $scenePath -Raw | ConvertFrom-Json
$eff = [ordered]@{
    file = "effects/waterwaves/effect.json"
    visible = $true
    passes = @([ordered]@{
        constantshadervalues = [ordered]@{ strength = "0.5"; speed = "1.0"; scale = "0.01"; exponent = "1.0"; direction = "0.0" }
    })
}
$scene.objects[0] | Add-Member -NotePropertyName effects -NotePropertyValue @($eff) -Force
$scene | ConvertTo-Json -Depth 10 | Set-Content -Path $scenePath -NoNewline
Write-Output ("patched puppet waterwaves effect into " + $scenePath)