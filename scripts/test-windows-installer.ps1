# Exercise a real major upgrade on a clean Windows test account.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Installer, [string]$LegacyInstaller, [string]$WixDirectory="$PSScriptRoot/../.deps/wix3141")
$ErrorActionPreference='Stop'
$repo=(Resolve-Path "$PSScriptRoot/..").Path
$msi=(Resolve-Path -LiteralPath $Installer).Path
$engine=New-Object -ComObject WindowsInstaller.Installer
function Msi-Property([string]$package,[string]$name) {
    $db=$engine.OpenDatabase($package,0)
    $view=$db.OpenView(('SELECT `Value` FROM `Property` WHERE `Property` = ''{0}''' -f $name))
    [void]$view.Execute()
    $record=$view.Fetch()
    $value=$record.StringData(1)
    [void]$view.Close()
    return $value
}
$upgrade=Msi-Property $msi UpgradeCode
if ($upgrade -ne '{B058F566-5CAD-460B-9C5C-FD10725F73EA}') {throw 'Expected the RawProcessing release MSI.'}
$realCode=Msi-Property $msi ProductCode
$version=Msi-Property $msi ProductVersion
$defaultDir=Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'RawProcessing UI/Editor'
$link=Join-Path ([Environment]::GetFolderPath('Programs')) 'Raw Processing.lnk'
$locationKey='HKCU:/Software/RawProcessing UI/Installer'
if ($engine.RelatedProducts($upgrade).Count -or (Test-Path -LiteralPath $link) -or
    (Test-Path -LiteralPath $defaultDir) -or (Test-Path $locationKey) -or (Test-Path "$env:ProgramFiles/RawProcessing UI")) {
    throw 'Use a clean test account. An existing application, shortcut, or installer registration was found.'
}
$legacyCode=$null
if ($LegacyInstaller) {
    $LegacyInstaller=(Resolve-Path -LiteralPath $LegacyInstaller).Path
    $legacyUpgrade=Msi-Property $LegacyInstaller UpgradeCode
    if ($legacyUpgrade -ne '{E754BCE7-A7AB-46FE-B3B3-6BA5F9830841}' -or
        ([version](Msi-Property $LegacyInstaller ProductVersion)).Major -ne 0) {
        throw 'Expected a classic RawProcessing 0.x installer.'
    }
    if ($engine.RelatedProducts($legacyUpgrade).Count -or
        (Test-Path (Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'RawProcessing/Editor')) -or
        (Test-Path (Join-Path ([Environment]::GetFolderPath('Programs')) 'RawProcessing.lnk'))) {
        throw 'Use a clean test account; a classic installation or shortcut was found.'
    }
    $legacyCode=Msi-Property $LegacyInstaller ProductCode
}
$run=(New-Item -ItemType Directory -Path "$repo/build/installer-test-$([guid]::NewGuid().ToString('N'))").FullName
$old=Join-Path $run 'prior.msi'
function Install-Step([string]$action,[string]$target,[string]$name) {
    $log=Join-Path $run "$name.log"
    $p=Start-Process -FilePath "$env:SystemRoot/System32/msiexec.exe" -ArgumentList @($action,('"{0}"' -f $target),'/qn','/norestart','/l*v',('"{0}"' -f $log)) -WindowStyle Hidden -Wait -PassThru
    return $p.ExitCode
}
function Assert-Step($ok,[string]$message) {if (!$ok){throw "$message (logs in $run)"}}
function Registered($code) { return $engine.ProductState($code) -eq 5 }
# The earlier package contains one owned file that does not exist in the new release.
$priorVersion=if(([version]$version).Minor -gt 0){"$(([version]$version).Major).$(([version]$version).Minor-1).0"}else{'0.0.1'}
Set-Content -LiteralPath "$run/obsolete.txt" -Value 'Earlier release fixture'
Set-Content -LiteralPath "$run/license.rtf" -Value '{\rtf1\ansi RawProcessing installer test}'
$oldPayload=@'
<Wix xmlns="http://schemas.microsoft.com/wix/2006/wi"><Fragment>
  <DirectoryRef Id="INSTALLFOLDER"><Component Id="OldFile" Guid="{E7081088-D08F-45B2-8977-D5A5EAF93635}" Win64="yes">
    <File Id="OldPayload" Name="rawprocessing-obsolete-test.txt" Source="$(var.Marker)"/>
    <RegistryValue Root="HKCU" Key="Software\RawProcessing UI\Installer" Name="QA" Type="integer" Value="1" KeyPath="yes"/>
    <RemoveFolder Id="OldDir" On="uninstall"/>
  </Component></DirectoryRef>
  <ComponentGroup Id="Payload"><ComponentRef Id="OldFile"/></ComponentGroup>
</Fragment></Wix>
'@
Set-Content -LiteralPath "$run/PreviousPayload.wxs" -Value $oldPayload -Encoding utf8
& "$WixDirectory/candle.exe" -nologo -arch x64 "-dAppVersion=$priorVersion" "-dAppIcon=$repo/assets/icons/bayer.ico" "-dLicenseRtf=$run/license.rtf" "-dMarker=$run/obsolete.txt" -out "$run\" "$repo/packaging/windows/Product.wxs" "$run/PreviousPayload.wxs"
Assert-Step ($LASTEXITCODE -eq 0) 'Could not compile previous-version fixture'
& "$WixDirectory/light.exe" -nologo -ext WixUIExtension '-cultures:en-us' -out $old "$run/Product.wixobj" "$run/PreviousPayload.wixobj"
Assert-Step ($LASTEXITCODE -eq 0) 'Could not link previous-version fixture'
$oldCode=Msi-Property $old ProductCode
$app=$null
try {
    Assert-Step ((Install-Step /i $old initial) -eq 0) 'Initial per-user installation failed'
    Assert-Step (Registered $oldCode) 'Initial release was not registered'
    Assert-Step (Test-Path "$defaultDir/rawprocessing-obsolete-test.txt") 'Unexpected default installation location'
    if ($legacyCode) {
        Assert-Step ((Install-Step /i $LegacyInstaller classic) -eq 0) 'Classic fixture installation failed'
        Assert-Step (Registered $legacyCode) 'Classic editor did not register'
    }
    Assert-Step ((Install-Step /i $msi upgrade) -eq 0) 'Upgrade failed'
    Assert-Step ((Registered $realCode) -and !(Registered $oldCode)) 'Upgrade registration failed'
    if ($legacyCode) {
        Assert-Step (!(Registered $legacyCode)) 'Classic editor was still registered after migration'
        Assert-Step (!(Test-Path (Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'RawProcessing/Editor/rawdev_editor.exe'))) 'Classic editor executable remained'
        Assert-Step (!(Test-Path (Join-Path ([Environment]::GetFolderPath('Programs')) 'RawProcessing.lnk'))) 'Classic shortcut remained'
    }
    Assert-Step (!(Test-Path "$defaultDir/rawprocessing-obsolete-test.txt")) 'Upgrade retained an obsolete file'
    $exe=Get-Item -LiteralPath "$defaultDir/rawdev_editor.exe"
    Assert-Step ($exe.VersionInfo.ProductVersion -eq $version) 'Installed executable version mismatch'
    $shortcut=(New-Object -ComObject WScript.Shell).CreateShortcut($link)
    Assert-Step ($shortcut.TargetPath -eq $exe.FullName) 'Start menu shortcut target mismatch'
    # MSI publishes per-user products through its product catalog. A mirrored
    # Uninstall registry key is not present on every Windows configuration.
    Assert-Step ($engine.ProductInfo($realCode,'InstalledProductName') -eq 'Raw Processing' -and
                 $engine.ProductInfo($realCode,'VersionString') -eq $version -and
                 $engine.ProductInfo($realCode,'AssignmentType') -eq '0') 'Per-user product registration mismatch'
    $app=Start-Process -FilePath $exe.FullName -WorkingDirectory $defaultDir -WindowStyle Hidden -PassThru
    Assert-Step ($app.WaitForInputIdle(30000) -and !$app.HasExited) 'Installed editor did not start'
    $app.Refresh()
    if ($app.CloseMainWindow()) { [void]$app.WaitForExit(5000) }
    if (!$app.HasExited) { $app.Kill(); $app.WaitForExit() }
    Assert-Step ((Install-Step /i $old downgrade) -ne 0) 'Older installer allowed a downgrade'
    Assert-Step ((Registered $realCode) -and !(Registered $oldCode)) 'Downgrade changed the installed release'
    Assert-Step ((Install-Step /x $realCode uninstall) -eq 0) 'Uninstall failed'
    Assert-Step (!(Registered $realCode) -and !(Test-Path $link) -and !(Test-Path -LiteralPath $defaultDir)) 'Uninstall left application files or registration'
    Write-Output "Verified per-user installation, major upgrade, Start menu, launch, downgrade protection and uninstall. Logs: $run"
} finally {
    if ($app -and !$app.HasExited) { $app.Kill(); $app.WaitForExit() }
    # Only these exact package codes are eligible; both were absent before the test.
    foreach ($code in @($realCode,$oldCode,$legacyCode)) {
        if ($code -and (Registered $code)) {
            $rc=Install-Step /x $code cleanup
            if($rc -ne 0){Write-Warning "Test package cleanup failed ($rc). Logs: $run"}
        }
    }
}
