param([int]$Jobs = 12)
$ErrorActionPreference = 'Stop'
$projectRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$commit = '9e593bb18ea69cc5095e012465dcd675a822ed0d'
$dependencyRoot = Join-Path $projectRoot '.deps'
$archive = Join-Path $dependencyRoot 'vcpkg-9e593bb.tar.gz'
$unpackedRoot = Join-Path $dependencyRoot "vcpkg-$commit"
$vcpkgRoot = Join-Path $dependencyRoot 'vcpkg'
$installRoot = Join-Path $dependencyRoot 'processing-installed'
New-Item -ItemType Directory -Force -Path $dependencyRoot | Out-Null
if (!(Test-Path -LiteralPath $archive)) {
    Invoke-WebRequest -Uri "https://codeload.github.com/microsoft/vcpkg/tar.gz/$commit" -OutFile $archive
}
if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne 'E9255B62719C659F224FCC639B1BF4A6226E4996AD3FB006E18E1533CAD77725') {
    throw 'vcpkg source checksum mismatch'
}
if (!(Test-Path -LiteralPath $vcpkgRoot)) {
    if (!(Test-Path -LiteralPath $unpackedRoot)) {
        Push-Location -LiteralPath $dependencyRoot
        try { cmake -E tar xzf $archive; if ($LASTEXITCODE) { throw 'vcpkg extraction failed' } }
        finally { Pop-Location }
    }
    $resolvedSource = (Resolve-Path -LiteralPath $unpackedRoot).Path
    $resolvedDestination = [System.IO.Path]::GetFullPath($vcpkgRoot)
    if (!$resolvedSource.StartsWith($dependencyRoot + '\') -or !$resolvedDestination.StartsWith($dependencyRoot + '\')) {
        throw 'Dependency move escapes the project dependency directory'
    }
    Move-Item -LiteralPath $resolvedSource -Destination $resolvedDestination
    Set-Content -LiteralPath (Join-Path $vcpkgRoot '.rawdev-source-commit') -Value $commit
}
if ((Get-Content -LiteralPath (Join-Path $vcpkgRoot '.rawdev-source-commit') -Raw).Trim() -ne $commit) { throw 'Unexpected vcpkg source revision' }
$env:VCPKG_DISABLE_METRICS = '1'
$env:VCPKG_DOWNLOADS = Join-Path $vcpkgRoot 'downloads'
$env:VCPKG_BINARY_SOURCES = "clear;files,$dependencyRoot/vcpkg-binarycache,readwrite"
$env:VCPKG_MAX_CONCURRENCY = "$Jobs"
if (!(Test-Path -LiteralPath (Join-Path $vcpkgRoot 'vcpkg.exe'))) {
    & (Join-Path $vcpkgRoot 'bootstrap-vcpkg.bat') -disableMetrics
    if ($LASTEXITCODE) { throw 'vcpkg bootstrap failed' }
}
& (Join-Path $vcpkgRoot 'vcpkg.exe') install --triplet x64-windows --x-manifest-root=$projectRoot --x-install-root=$installRoot --overlay-ports=$projectRoot/cmake/ports --disable-metrics
if ($LASTEXITCODE) { throw 'Processing dependency build failed' }
foreach ($dependency in @('exiv2', 'expat', 'inih', 'libheif', 'x265', 'libde265')) {
    Copy-Item -LiteralPath (Join-Path $installRoot "x64-windows/share/$dependency/copyright") `
        -Destination (Join-Path $projectRoot "licenses/$dependency-COPYRIGHT.txt") -Force
}
