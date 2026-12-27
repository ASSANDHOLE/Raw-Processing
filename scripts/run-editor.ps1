param([string]$PhotoOrProject)
$ErrorActionPreference = 'Stop'
$root = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$executable = Join-Path $root 'build/windows-msvc/Release/rawdev_editor.exe'
$configuredPath = Join-Path $root 'build/windows-msvc/editor-path-Release.txt'
if (Test-Path -LiteralPath $configuredPath) { $executable = (Get-Content -LiteralPath $configuredPath -Raw).Trim() }
if (!(Test-Path -LiteralPath $executable)) { throw 'Build the desktop editor first; see README.md.' }
if ($PhotoOrProject) { $PhotoOrProject = (Resolve-Path -LiteralPath $PhotoOrProject).Path }
Push-Location -LiteralPath $root
try {
    if ($PhotoOrProject) { & $executable $PhotoOrProject }
    else { & $executable }
} finally { Pop-Location }
