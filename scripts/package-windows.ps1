[CmdletBinding()]
param(
    [string]$BuildDirectory = "$PSScriptRoot/../build/windows-msvc",
    [string]$OutputDirectory = "$PSScriptRoot/../output/installers",
    [string]$WixDirectory,
    [string]$VCRedistDirectory
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot/..").Path
$build = (Resolve-Path $BuildDirectory).Path
$version = (Get-Content "$build/editor-version.txt" -Raw).Trim()
$exe = Get-Item -LiteralPath (Get-Content "$build/editor-path-Release.txt" -Raw).Trim()
if ($exe.Name -ne 'rawdev_editor.exe' -or $exe.VersionInfo.ProductName -ne 'Raw Processing') {
    throw 'Use the Windows release editor for MSI packaging. Disable RAWDEV_WINDOWS_LAB first.'
}
if ($version -notmatch '^\d+\.\d+\.\d+$' -or $exe.VersionInfo.ProductVersion -ne $version) {
    throw 'Build the Release editor before packaging. Its embedded version must match the configured version.'
}
$installed = $exe.DirectoryName
$output = (New-Item -ItemType Directory -Force -Path $OutputDirectory).FullName
$job = (New-Item -ItemType Directory -Path (Join-Path $build ('msi-' + [guid]::NewGuid().ToString('N')))).FullName
$stage = (New-Item -ItemType Directory -Path "$job/payload").FullName
function Cache-Path([string]$name) {
    $line = Select-String -LiteralPath "$build/CMakeCache.txt" -Pattern "^$name\:PATH=(.+)$" | Select-Object -First 1
    if (!$line) { throw "Missing $name in CMake cache" }
    $line.Matches[0].Groups[1].Value
}
function Run-Tool([string]$program, [string[]]$arguments) {
    & $program @arguments
    if ($LASTEXITCODE -ne 0) { throw "$program exited with $LASTEXITCODE" }
}
if (!$WixDirectory) {
    $WixDirectory = "$repo/.deps/wix3141"
    if (!(Test-Path "$WixDirectory/light.exe")) {
        New-Item -ItemType Directory -Force -Path $WixDirectory | Out-Null
        $zip = "$WixDirectory/wix314-binaries.zip"
        Invoke-WebRequest 'https://github.com/wixtoolset/wix3/releases/download/wix3141rtm/wix314-binaries.zip' -OutFile $zip
        if ((Get-FileHash $zip).Hash -ne '6AC824E1642D6F7277D0ED7EA09411A508F6116BA6FAE0AA5F2C7DAA2FF43D31') {
            throw 'WiX compiler archive checksum mismatch'
        }
        Expand-Archive -LiteralPath $zip -DestinationPath $WixDirectory -Force
    }
}
if (!$VCRedistDirectory) {
    $vswhere = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $redist = Get-ChildItem "$vs/VC/Redist/MSVC" -Directory |
        Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' } |
        Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
    $VCRedistDirectory = Join-Path $redist.FullName 'x64'
}
try {
    Copy-Item -LiteralPath $exe.FullName -Destination $stage
    $processing = Cache-Path RAWDEV_PROCESSING_ROOT
    foreach ($dll in Get-ChildItem "$processing/bin/*.dll") {
        Copy-Item -LiteralPath "$installed/$($dll.Name)" -Destination $stage
    }
    foreach ($file in 'onnxruntime.dll','onnxruntime_providers_shared.dll','DirectML.dll') {
        Copy-Item -LiteralPath "$installed/$file" -Destination $stage
    }
    foreach ($folder in 'licenses','lensfun') {
        Copy-Item -LiteralPath "$installed/$folder" -Destination "$stage/$folder" -Recurse
    }
    $bayer = New-Item -ItemType Directory -Path "$stage/models/rawnind-bayer-v1"
    foreach ($file in 'model_bayer.onnx','LICENSE','NOTICE') {
        Copy-Item -LiteralPath "$installed/models/rawnind-bayer-v1/$file" -Destination $bayer.FullName
    }
    if ((Get-FileHash -LiteralPath "$($bayer.FullName)/model_bayer.onnx").Hash -ne '5111f19a66a9377002e2ff4ca87de8e3303085b33e6dc11746e42ce811bf6cc1') {
        throw 'RawNIND Bayer v1 payload checksum mismatch'
    }
    $graphs = New-Item -ItemType Directory -Path "$stage/models/sam2-base-plus"
    foreach ($file in 'encoder.onnx','decoder.onnx','manifest.json','NOTICE.txt') {
        Copy-Item -LiteralPath "$installed/models/sam2-base-plus/$file" -Destination $graphs.FullName
    }
    # Graph and attribution only. The separately verified weights are opt-in.
    $matte = New-Item -ItemType Directory -Path "$stage/models/vitmatte-base"
    foreach ($file in 'alpha.onnx','alpha-fp16-dml.onnx','NOTICE.txt') {
        Copy-Item -LiteralPath "$installed/models/vitmatte-base/$file" -Destination $matte.FullName
    }
    if ((Get-FileHash -LiteralPath "$($matte.FullName)/alpha.onnx").Hash -ne 'e12032c4b25c5378a42b71fe30b9d783d5e4bfd733b3f898af731693b2a4e6e6') {
        throw 'ViTMatte graph checksum mismatch'
    }
    if ((Get-FileHash -LiteralPath "$($matte.FullName)/alpha-fp16-dml.onnx").Hash -ne '59ab9c160fc6ed8810eb6ffc7af501af1f53cd7b658bec61f2424104562e8212') {
        throw 'ViTMatte FP16 graph checksum mismatch'
    }
    # The project icon already contains PNG frames. Package these losslessly
    # in ICO format so the Windows package needs no separate artwork or tools.
    $icns = [IO.File]::ReadAllBytes("$repo/assets/icons/RawProject.icns")
    function Read-IconLength([int]$offset) {
        [byte[]]$word=$icns[$offset..($offset+3)]
        [Array]::Reverse($word)
        return [BitConverter]::ToUInt32($word,0)
    }
    $frames=@{}
    for ($i=8; $i+8 -le $icns.Length; $i+=$size) {
        $size=Read-IconLength ($i+4)
        if ($size -lt 8 -or $size -gt $icns.Length-$i) { throw 'Invalid project icon chunk' }
        if ($size -lt 32 -or (Read-IconLength ($i+8)) -ne 2303741511) { continue }
        $side=[int](Read-IconLength ($i+24))
        if ($side -in 32,64,128,256 -and $side -eq (Read-IconLength ($i+28))) {
            $frames[$side]=[byte[]]$icns[($i+8)..($i+$size-1)]
        }
    }
    if ($frames.Count -ne 4) { throw 'Project icon requires 32, 64, 128 and 256 pixel PNG frames' }
    $writer=[IO.BinaryWriter]::new([IO.File]::Create("$stage/project.ico"))
    try {
        $writer.Write([uint16]0)
        $writer.Write([uint16]1)
        $writer.Write([uint16]$frames.Count)
        $offset=6+16*$frames.Count
        foreach ($side in 32,64,128,256) {
            $writer.Write([byte]($side % 256))
            $writer.Write([byte]($side % 256))
            $writer.Write([uint16]0)
            $writer.Write([uint16]1)
            $writer.Write([uint16]32)
            $writer.Write([uint32]$frames[$side].Length)
            $writer.Write([uint32]$offset)
            $offset+=$frames[$side].Length
        }
        foreach ($side in 32,64,128,256) { $writer.Write([byte[]]$frames[$side]) }
    } finally { $writer.Dispose() }
    $qtRoot = (Resolve-Path "$(Cache-Path Qt6_DIR)/../../..").Path
    Run-Tool "$qtRoot/bin/windeployqt.exe" @('--release','--no-opengl-sw','--no-translations','--no-compiler-runtime',"$stage/rawdev_editor.exe")
    $crtFiles = @(Get-ChildItem "$VCRedistDirectory/Microsoft.VC*.CRT/*.dll")
    if (!$crtFiles.Count) { throw "No x64 VC redistributable runtime found in $VCRedistDirectory" }
    $crtFiles | Copy-Item -Destination $stage
    Get-ChildItem "$VCRedistDirectory/Microsoft.VC*.OpenMP/*.dll" | Copy-Item -Destination $stage
    Copy-Item -LiteralPath "$repo/docs/dependencies.md" -Destination "$stage/licenses/dependencies.md"
    foreach ($notice in 'THIRD-PARTY-NOTICES.md','LICENSE-MIT') {
        if (Test-Path -LiteralPath "$repo/$notice") {
            Copy-Item -LiteralPath "$repo/$notice" -Destination "$stage/licenses/$notice"
        }
    }
    if (Test-Path "$qtRoot/sbom/qtbase-6.12.0.cdx.json") {
        Copy-Item -LiteralPath "$qtRoot/sbom/qtbase-6.12.0.cdx.json" -Destination "$stage/licenses"
    }

    # Each relative path has a stable component identity across releases. MSI owns
    # individual application files and removes obsolete components on major upgrade.
    $xml = [xml]'<Wix xmlns="http://schemas.microsoft.com/wix/2006/wi"><Fragment><DirectoryRef Id="INSTALLFOLDER"/><ComponentGroup Id="Payload"/></Fragment></Wix>'
    function Add-Node($parent,[string]$tag,$attributes) {
        $node=$xml.CreateElement($tag,$xml.DocumentElement.NamespaceURI)
        foreach ($key in $attributes.Keys) { $node.SetAttribute($key,[string]$attributes[$key]) }
        [void]$parent.AppendChild($node)
        return ,$node
    }
    $hash=[Security.Cryptography.SHA256]::Create()
    function Path-Id([string]$path) {
        $bytes=[Text.Encoding]::UTF8.GetBytes('RawProcessing-UI/windows/x64/'+$path.ToLowerInvariant())
        return [BitConverter]::ToString($hash.ComputeHash($bytes)).Replace('-','').Substring(0,32)
    }
    $dirs=@{''=$xml.Wix.Fragment.DirectoryRef}
    $group=$xml.Wix.Fragment.ComponentGroup
    foreach ($item in Get-ChildItem -LiteralPath $stage -Recurse | Sort-Object FullName) {
        $rel=$item.FullName.Substring($stage.Length+1)
        $parentRel=[IO.Path]::GetDirectoryName($rel)
        $id=Path-Id $rel
        if ($item.PSIsContainer) {
            $dirs[$rel]=Add-Node $dirs[$parentRel] Directory @{Id="D$id";Name=$item.Name}
            continue
        }
        $component=Add-Node $dirs[$parentRel] Component @{Id="C$id";Guid=([guid]::ParseExact($id,'N')).ToString('B');Win64='yes'}
        [void](Add-Node $component File @{Id="F$id";Source=$item.FullName;Name=$item.Name})
        [void](Add-Node $component RegistryValue @{Root='HKCU';Key='Software\RawProcessing UI\Installer\Files';Name=$id;Type='integer';Value='1';KeyPath='yes'})
        [void](Add-Node $group ComponentRef @{Id="C$id"})
    }
    # Remove only empty, installer-owned directories. User data lives outside this tree.
    foreach ($rel in $dirs.Keys) {
        $dir=$dirs[$rel]
        $id=Path-Id ("directory/"+$rel)
        $component=Add-Node $dir Component @{Id="C$id";Guid=([guid]::ParseExact($id,'N')).ToString('B');Win64='yes'}
        [void](Add-Node $component RemoveFolder @{Id="R$id";On='uninstall'})
        [void](Add-Node $component RegistryValue @{Root='HKCU';Key='Software\RawProcessing UI\Installer\Directories';Name=$id;Type='integer';Value='1';KeyPath='yes'})
        [void](Add-Node $group ComponentRef @{Id="C$id"})
    }
    $xml.Save("$job/Payload.wxs")
    $license=(Get-Content -Raw -LiteralPath "$repo/LICENSE").Replace('\','\\').Replace('{','\{').Replace('}','\}') -replace '\r?\n','\par '
    [IO.File]::WriteAllText("$job/license.rtf",('{\rtf1\ansi\fs18 '+$license+'}'),[Text.Encoding]::ASCII)
    Run-Tool "$WixDirectory/candle.exe" @('-nologo','-arch','x64',"-dAppVersion=$version","-dAppIcon=$repo/assets/icons/bayer.ico","-dLicenseRtf=$job/license.rtf",'-out',"$job\","$repo/packaging/windows/Product.wxs","$job/Payload.wxs")
    $name="Raw Processing-$version-windows-x64.msi"
    Run-Tool "$WixDirectory/light.exe" @('-nologo','-ext','WixUIExtension','-cultures:en-us','-out',"$job/$name","$job/Product.wixobj","$job/Payload.wixobj")
    Copy-Item -LiteralPath "$job/$name" -Destination "$output/$name" -Force
    Get-FileHash -LiteralPath "$output/$name"
} finally {
    $resolved=(Resolve-Path -LiteralPath $job).Path
    if ([IO.Path]::GetDirectoryName($resolved) -eq $build -and [IO.Path]::GetFileName($resolved) -match '^msi-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
