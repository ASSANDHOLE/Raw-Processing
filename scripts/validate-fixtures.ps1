param(
    [string]$Executable = "$PSScriptRoot/../build/windows-msvc/Release/rawdev.exe",
    [string]$Fixtures = "$PSScriptRoot/../TestImages",
    [string]$Output = "$PSScriptRoot/../output/validation-$(Get-Date -Format 'yyyyMMdd-HHmmss')"
)
$ErrorActionPreference = 'Stop'
$exe = (Resolve-Path -LiteralPath $Executable).Path
$files = @(Get-ChildItem -LiteralPath $Fixtures -File -Filter '*.ARW' | Sort-Object Name)
if ($files.Count -eq 0) { throw 'No ARW fixtures found' }
if (Test-Path -LiteralPath $Output) { throw 'Output directory must be new' }
New-Item -ItemType Directory -Path $Output | Out-Null
$summary = @()
foreach ($file in $files) {
    $before = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
    $directory = Join-Path $Output $file.BaseName
    & $exe develop $file.FullName --out $directory --algorithms amaze,rcd,lmmse --reference |
        Out-File -LiteralPath (Join-Path $Output ($file.BaseName + '.stdout.json')) -Encoding utf8
    if ($LASTEXITCODE -ne 0) { throw "Development failed: $($file.Name)" }
    $report = Get-Content -LiteralPath (Join-Path $directory 'report.json') -Raw | ConvertFrom-Json
    if (!$report.complete -or $report.raw.camera_model -ne 'ILCE-7CM2') { throw 'Incomplete or unexpected camera fixture' }
    foreach ($algorithm in @('amaze','rcd','lmmse')) {
        $result = $report.algorithms.$algorithm
        if (!$result.statistics.all_finite) { throw 'Non-finite processing output' }
        if ($result.statistics.width -ne $report.raw.width -or $result.statistics.height -ne $report.raw.height) {
            throw 'Resolution was changed'
        }
        if ($result.export_roundtrip.max_absolute_error -ne 0) { throw 'EXR did not round-trip exactly' }
        if ($result.reference_comparison.selected_pixels -lt 1000) { throw 'Insufficient unclipped reference pixels' }
        foreach ($errorValue in $result.reference_comparison.mean_absolute_error_linear_srgb) {
            if ($errorValue -gt 0.02) { throw "Large reference color/tonal discrepancy: $algorithm" }
        }
    }
    if ($report.algorithms.rcd.difference_from_amaze.changed_pixels -le 1000 -or
        $report.algorithms.lmmse.difference_from_amaze.changed_pixels -le 1000) {
        throw 'Algorithms failed to produce measurably distinct reconstructions'
    }
    $after = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
    if ($before -ne $after) { throw 'RAW source changed' }
    $summary += [pscustomobject]@{
        file = $file.Name; sha256 = $before; camera = $report.raw.camera_model
        decoder = $report.raw.decoder; sonyRawFileType = $report.raw.sony_raw_file_type
        width = $report.raw.width; height = $report.raw.height
        rcdVsAmaze = $report.algorithms.rcd.difference_from_amaze
        lmmseVsAmaze = $report.algorithms.lmmse.difference_from_amaze
        aboveWhiteSamples = $report.algorithms.amaze.statistics.samples_above_one
        sourceUnchanged = $true; floatExrRoundtripExact = $true
    }
    Write-Host "Verified $($file.Name)"
}
$summary | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $Output 'summary.json') -Encoding utf8
Write-Host "Validation complete: $Output"
