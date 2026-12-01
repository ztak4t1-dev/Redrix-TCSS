param([ValidateSet('Install','Check','Undo')][string]$Action)
$ErrorActionPreference='Stop'
$pc=Get-CimInstance Win32_ComputerSystem
if ($pc.Manufacturer -ne 'Google' -or $pc.Model -ne 'Redrix') { throw 'Run on the Google Redrix PC.' }
$admin=[Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $admin.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run the CMD as administrator.' }
$work=Join-Path $env:ProgramFiles 'REDRIX-TCSS-Trial'
$params='HKLM:\SYSTEM\CurrentControlSet\Services\RedrixTcss\Parameters'
$stateFile=Join-Path $work 'ownership.json'
$thumb='__LEAF__'
$infHash='__INFHASH__'
$manifestHash='__MANIFEST__'
$results=Join-Path $PSScriptRoot ('result-'+$Action+'-'+(Get-Date -Format 'yyyyMMdd-HHmmss')+'.txt')
$pkg=Join-Path $PSScriptRoot 'package'
function Packages {
    @(Get-WindowsDriver -Online | Where-Object {
        $_.ProviderName -eq 'REDRIX local development' -and
        [IO.Path]::GetFileName($_.OriginalFileName) -eq 'RedrixTcss.inf' -and
        $_.Driver -match '^oem\d+\.inf$' -and
        (Get-FileHash -LiteralPath $_.OriginalFileName).Hash -eq $infHash
    })
}
function UndoTrial {
    if (!(Test-Path -LiteralPath $stateFile)) { throw 'No local installation record was found.' }
    $state=Get-Content -Raw -LiteralPath $stateFile | ConvertFrom-Json
    if ($state.Thumbprint -ne $thumb) { throw 'Installation record differs from this release.' }
    if (Test-Path $params) { Set-ItemProperty -LiteralPath $params -Name ControlEnabled -Value 0 }
    if ($state.OwnPackage) {
        foreach ($item in @(Packages)) {
            & pnputil.exe /delete-driver $item.Driver /uninstall | Out-Host
            if ($LASTEXITCODE -notin 0,3010) { throw 'Windows could not remove the package. Restart and run Undo again.' }
        }
    }
    foreach ($store in @('TrustedPublisher','Root')) {
        $key="Cert:\LocalMachine\$store\$thumb"
        if ($store -in $state.AddStores -and (Test-Path $key)) { Remove-Item -LiteralPath $key }
    }
    Remove-Item -LiteralPath $stateFile
    Write-Host 'Trial removed. Restart REDRIX and reconnect the monitor.'
}
function Report {
    if (Test-Path $params) {
        $r=Get-ItemProperty $params
        $stages=@('Starting','EC port count','EC features','Left EC port status','Left Intel port status','Right EC port status','Right Intel port status','Intel controller busy check','Ready')
        if ($null -ne $r.ProbeStage -and $r.ProbeStage -lt $stages.Count) { Write-Host ('Probe step: '+$stages[$r.ProbeStage]) }
        $r | Select-Object PmcBiosAttempts,PmcBiosStatus,IomBiosAttempts,IomBiosStatus,ProbeReady,ProbeStatus,ProbeStage,ProbeRawRoles,ProbeRawConnection,ControlEnabled,LeftStatus,LeftMux,LeftIom,LeftPartner,LeftModeRequest,RightStatus,RightMux,RightIom,RightPartner,RightModeRequest | Format-List | Out-Host
    }
    Get-PnpDevice -PresentOnly | Where-Object {
        $_.Class -in 'Monitor','USB','USB4' -or $_.InstanceId -match '^ACPI\\(INTC1079|INTC1026|GOOG0014)'
    } | Select-Object Status,Class,FriendlyName,InstanceId | Format-Table -AutoSize | Out-Host
}
Start-Transcript -Path $results | Out-Null
try {
    if ($Action -eq 'Undo') { UndoTrial; return }
    if ($Action -eq 'Check') { Report; return }
    if ((Get-CimInstance Win32_BIOS).SMBIOSBIOSVersion -ne 'MrChromebox-2609.3') { throw 'Firmware does not match reviewed REDRIX configuration.' }
    if ([int](Get-CimInstance Win32_OperatingSystem).BuildNumber -lt 26100) { throw 'Windows build 26100 or newer required.' }
    $boot=(& bcdedit.exe /enum '{current}') -join [Environment]::NewLine
    if ($boot -notmatch '(?im)^\s*testsigning\s+(yes|\u306f\u3044)\s*$') { throw 'This build requires existing Windows test signing; stopped before installation.' }
    $manifestFile=Join-Path $PSScriptRoot 'package-hashes.json'
    if ((Get-FileHash -LiteralPath $manifestFile).Hash -ne $manifestHash) { throw 'Manifest hash mismatch.' }
    foreach ($f in (Get-Content -Raw $manifestFile | ConvertFrom-Json)) {
        if ((Get-FileHash -LiteralPath (Join-Path $pkg $f.Name)).Hash -ne $f.Hash) { throw ('File hash mismatch: '+$f.Name) }
    }
    foreach ($id in 'INTC1026','INTC1079') {
        $dev=@(Get-PnpDevice -PresentOnly | Where-Object InstanceId -like "ACPI\$id\*")
        if ($dev.Count -ne 1) { throw "Expected one $id device." }
        $bound=(Get-PnpDeviceProperty -InstanceId $dev[0].InstanceId -KeyName 'DEVPKEY_Device_Service' -ErrorAction SilentlyContinue).Data
        if ($bound -and $bound -ne 'RedrixTcss') { throw "A driver is already active on $id ($bound). Stopped." }
    }
    if (Test-Path $work) {
        if ((Get-Item -LiteralPath $work).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Unexpected install directory.' }
    } else { New-Item -ItemType Directory $work | Out-Null }
    $sameDir=[IO.Path]::GetFullPath($PSScriptRoot) -eq [IO.Path]::GetFullPath($work)
    if (!$sameDir) {
        foreach ($f in 'Target.ps1','02-Check.cmd','03-Undo.cmd') { Copy-Item -LiteralPath (Join-Path $PSScriptRoot $f) -Destination $work -Force }
    }
    if (!(Test-Path $stateFile)) {
        $missing=@(@('Root','TrustedPublisher') | Where-Object { !(Test-Path "Cert:\LocalMachine\$_\$thumb") })
        $own=(@(Packages).Count -eq 0)
        if (!$own) { throw 'This package is already staged without a trial record; stopped before changing it.' }
        @{Thumbprint=$thumb; AddStores=$missing; OwnPackage=$own} | ConvertTo-Json | Set-Content -Encoding ASCII -LiteralPath $stateFile
    } else {
        if ((Get-Content -Raw $stateFile | ConvertFrom-Json).Thumbprint -ne $thumb) { throw 'Undo earlier trial first.' }
    }
    try {
        $certFile=Join-Path $pkg 'RedrixTcss.cer'
        if ((New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($certFile)).Thumbprint -ne $thumb) { throw 'Certificate mismatch.' }
        foreach ($store in 'Root','TrustedPublisher') {
            if (!(Test-Path "Cert:\LocalMachine\$store\$thumb")) { Import-Certificate -FilePath $certFile -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null }
        }
        foreach ($f in 'RedrixTcss.sys','RedrixTcss.cat') {
            $sig=Get-AuthenticodeSignature -LiteralPath (Join-Path $pkg $f)
            if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Thumbprint -ne $thumb) { throw "Invalid $f signature." }
        }
        if (Test-Path $params) { Set-ItemProperty $params ControlEnabled 0 }
        & pnputil.exe /add-driver (Join-Path $pkg 'RedrixTcss.inf') /install | Out-Host
        if ($LASTEXITCODE -eq 3010) { Write-Host 'Restart REDRIX and run 01-Install.cmd again to complete the hardware probe.'; return }
        if ($LASTEXITCODE -ne 0) { throw 'Windows rejected the package.' }
        $deadline=(Get-Date).AddSeconds(45)
        do {
            $probe=Get-ItemProperty $params -ErrorAction SilentlyContinue
            $ready=$probe.ProbeReady -eq 1 -and $probe.ProbeStatus -eq 0 -and
                $probe.PmcBiosAttempts -gt 0 -and $probe.PmcBiosStatus -eq 0 -and
                $probe.IomBiosAttempts -gt 0 -and $probe.IomBiosStatus -eq 0
            if ($ready) { break }
            Start-Sleep -Seconds 1
        } while ((Get-Date) -lt $deadline)
        foreach ($id in 'INTC1026','INTC1079') {
            $dev=Get-PnpDevice -PresentOnly | Where-Object InstanceId -like "ACPI\$id\*"
            $service=(Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName 'DEVPKEY_Device_Service').Data
            $version=(Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName 'DEVPKEY_Device_DriverVersion').Data
            if ($service -ne 'RedrixTcss' -or $version -ne '0.1.2.0' -or $dev.Status -ne 'OK') { throw "$id did not start with version 0.1.2.0." }
        }
        if (!$ready) { throw 'BIOS validation or the port hardware probe failed. See the status fields below.' }
        Set-ItemProperty $params ControlEnabled 1
        Start-Sleep -Seconds 6
        Report
        Write-Host 'Port control enabled. Reconnect 439P9H and confirm video and hub. Run 02-Check.cmd while connected.'
    } catch {
        Write-Host $_.Exception.Message
        try { Report } catch { Write-Warning 'Could not collect all devices.' }
        UndoTrial
        throw
    }
} finally { Stop-Transcript | Out-Null }
