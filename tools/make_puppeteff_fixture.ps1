# Generates the synthetic M3.56 puppet-with-effect fixture (loose project files):
# reuses the M3.2n .mdl puppet mesh/skeleton and adds a stock tint effect (0.5x) to
# the puppet layer. Texture 8x4: left half red, right half green.
#
# Output: tests/fixtures/we-puppeteff/
# Usage:  pwsh -File tools/make_puppeteff_fixture.ps1 [-OutDir DIR]
param([string]$OutDir = "")
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path (Split-Path -Parent $PSScriptRoot) "tests\fixtures\we-puppeteff"
}
$baseGen = Join-Path $PSScriptRoot "make_puppet_fixture.ps1"
& $baseGen -OutDir $OutDir
$scenePath = Join-Path $OutDir "scene.json"
$scene = Get-Content $scenePath -Raw | ConvertFrom-Json
$eff = [ordered]@{
    file = "effects/tint/effect.json"
    visible = $true
    passes = @([ordered]@{
        constantshadervalues = [ordered]@{ ui_editor_properties_color = "0.5 0.5 0.5" }
    })
}
$scene.objects[0] | Add-Member -NotePropertyName effects -NotePropertyValue @($eff) -Force
$scene | ConvertTo-Json -Depth 10 | Set-Content -Path $scenePath -NoNewline
Write-Output ("patched puppet effect into " + $scenePath)
