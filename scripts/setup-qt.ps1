param([string]$SevenZip = 'C:\Program Files\7-Zip\7z.exe')
$ErrorActionPreference = 'Stop'
$root = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$cache = Join-Path $root '.deps'
$sdk = Join-Path $cache 'qt'
$archive = Join-Path $cache 'qtbase-6.12.0-msvc2022.7z'
$sha256 = '219D1B86DEF3BE418E31D704572BC4ACC91B2EC373C65595C9FB12B42BF098DC'
$url = 'https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/qt6_6120/qt6_6120_msvc2022_64/qt.qt6.6120.win64_msvc2022_64/6.12.0-0-202609280346qtbase-Windows-Windows_11_24H2-MSVC2022-Windows-Windows_11_24H2-X86_64.7z'
if (!(Test-Path -LiteralPath $SevenZip -PathType Leaf)) {
    $command = Get-Command 7z -ErrorAction SilentlyContinue
    if (!$command) { throw '7-Zip is required. Pass -SevenZip with its executable path.' }
    $SevenZip = $command.Source
}
New-Item -ItemType Directory -Force -Path $cache | Out-Null
if (!(Test-Path -LiteralPath $archive)) { Invoke-WebRequest -Uri $url -OutFile $archive }
if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $sha256) { throw 'Qt archive SHA-256 mismatch; SDK was not extracted.' }
if (!(Test-Path -LiteralPath (Join-Path $sdk 'lib/cmake/Qt6/Qt6Config.cmake'))) {
    & $SevenZip x $archive "-o$sdk" -y -bso0 -bsp0
    if ($LASTEXITCODE -ne 0) { throw 'Qt archive extraction failed' }
}
$version = & (Join-Path $sdk 'bin/qmake.exe') -query QT_VERSION
if ($LASTEXITCODE -ne 0 -or $version.Trim() -ne '6.12.0') { throw 'The local Qt SDK does not match the pinned 6.12.0 version.' }
Write-Host "Qt 6.12.0 MSVC x64 SDK ready: $sdk"
