param([Parameter(Mandatory)][ValidateSet('Install','Check','Undo')][string]$Action)

$ErrorActionPreference = 'Stop'
$thumb = '__LEAF__'
$infHash = '__INFHASH__'
$manifestHash = '__MANIFEST__'
$pkg = Join-Path $PSScriptRoot 'package'
$work = Join-Path $env:ProgramFiles 'REDRIX-TCSS-Mux'
$stateFile = Join-Path $work 'ownership.json'
$parameters = 'HKLM:\SYSTEM\CurrentControlSet\Services\RedrixTcss\Parameters'
$stores = @('Root', 'TrustedPublisher')
$restartRequired = $false

function Get-FileDigest($Path) {
    (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash
}

function Read-Manifest {
    $path = Join-Path $PSScriptRoot 'package-hashes.json'
    if ((Get-FileDigest $path) -ne $manifestHash) { throw 'Mux manifest hash mismatch.' }
    $expected = @('RedrixTcssMux.inf','RedrixTcssMux.cat','RedrixTcssMux.cer')
    $files = Get-Content -Raw -LiteralPath $path | ConvertFrom-Json
    $digests = @{}
    foreach ($file in $files) {
        if ($file.Name -notin $expected -or $digests.ContainsKey($file.Name)) { throw 'Invalid mux manifest file list.' }
        $actual = Get-FileDigest (Join-Path $pkg $file.Name)
        if ($actual -ne $file.Hash) { throw "Hash mismatch for $($file.Name)." }
        $digests[$file.Name] = $actual
    }
    if ($digests.Count -ne $expected.Count -or $digests['RedrixTcssMux.inf'] -ne $infHash) { throw 'Unexpected mux package contents.' }
    $cert = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2((Join-Path $pkg 'RedrixTcssMux.cer'))
    try {
        if ($cert.Thumbprint -ne $thumb) { throw 'Mux certificate thumbprint mismatch.' }
    } finally { $cert.Reset() }
    return $digests['RedrixTcssMux.cat']
}

function Read-Device($Id) {
    $devices = @(Get-PnpDevice -PresentOnly -InstanceId "ACPI\$Id\*")
    if ($devices.Count -ne 1) { throw "Expected one present $Id device." }
    $fields = 'HardwareIds','Parent','BiosDeviceName','ProblemCode','Service','DriverVersion','DriverInfPath'
    $keys = @($fields | ForEach-Object { "DEVPKEY_Device_$_" })
    $data = @{ InstanceId = $devices[0].InstanceId }
    foreach ($property in Get-PnpDeviceProperty -InstanceId $devices[0].InstanceId -KeyName $keys) {
        $data[$property.KeyName.Substring('DEVPKEY_Device_'.Length)] = $property.Data
    }
    if ("ACPI\$Id" -notin $data.HardwareIds -or $null -eq $data.ProblemCode) { throw "Incomplete $Id hardware identity or problem status." }
    return $data
}

function Get-CheckedChild {
    $system = Get-CimInstance Win32_ComputerSystem
    $firmware = (Get-CimInstance Win32_BIOS).SMBIOSBIOSVersion
    if ($system.Manufacturer -ne 'Google' -or $system.Model -ne 'Redrix' -or $firmware -ne 'MrChromebox-2609.3') {
        throw 'This package requires Google Redrix with MrChromebox-2609.3 firmware.'
    }
    $pmc = Read-Device 'INTC1026'
    $iom = Read-Device 'INTC1079'
    $child = Read-Device 'INTC105C'
    if ($pmc.BiosDeviceName -ne '\_SB.PCI0.PMC' -or $iom.BiosDeviceName -ne '\_SB.IOM' -or
        $child.BiosDeviceName -ne '\_SB.PCI0.PMC.MUX' -or $child.Parent -ne $pmc.InstanceId) {
        throw 'Unexpected ACPI mux or parent topology.'
    }
    foreach ($parent in $pmc, $iom) {
        if ($parent.Service -ne 'RedrixTcss' -or $parent.DriverVersion -ne '0.1.2.0' -or $parent.ProblemCode -ne 0) {
            throw "$($parent.InstanceId) requires a working RedrixTcss 0.1.2.0 driver."
        }
    }
    $probe = Get-ItemProperty -LiteralPath $parameters
    if ($probe.ControlEnabled -ne 1 -or $probe.ProbeReady -ne 1 -or $probe.ProbeStatus -ne 0) {
        throw 'RedrixTcss 0.1.2 port control or its hardware probe is not ready. Retry when the parent is ready.'
    }
    return $child
}

# DISM identifies the actual Driver Store folder, independently of the OEM number.
function Get-MuxPackages($CatalogHash) {
    foreach ($entry in Get-WindowsDriver -Online) {
        if ($entry.Driver -notmatch '^oem\d+\.inf$' -or [IO.Path]::GetFileName($entry.OriginalFileName) -ne 'RedrixTcssMux.inf') { continue }
        if ((Get-FileDigest $entry.OriginalFileName) -ne $infHash) { continue }
        $cat = Join-Path ([IO.Path]::GetDirectoryName($entry.OriginalFileName)) 'RedrixTcssMux.cat'
        if ((Get-FileDigest $cat) -ne $CatalogHash) { throw "Mux catalog differs in $($entry.Driver). Stopped." }
        $entry.Driver
    }
}

function Test-Binding($Child, $Published) {
    return ($Child.DriverInfPath -in $Published -and $Child.DriverVersion -eq '0.1.3.0' -and
        !$Child.Service -and $Child.ProblemCode -eq 0)
}

function Read-Ownership {
    if (!(Test-Path -LiteralPath $stateFile)) { return }
    if ((Get-Item -LiteralPath $stateFile).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Unexpected mux ownership path.' }
    $record = Get-Content -Raw -LiteralPath $stateFile | ConvertFrom-Json
    if ($record.Thumbprint -ne $thumb -or $record.InfHash -ne $infHash -or $record.CatalogHash -notmatch '^[0-9a-f]{64}$' -or
        $record.OwnPackage -isnot [bool] -or @($record.AddStores | Where-Object { $_ -notin $stores }).Count) {
        throw 'The mux ownership record differs from this release.'
    }
    return $record
}

function Write-Ownership($Record) {
    # First commit is atomic. No machine changes precede it.
    $temp = Join-Path $work ([IO.Path]::GetRandomFileName())
    try {
        [IO.File]::WriteAllText($temp, ($Record | ConvertTo-Json -Depth 3))
        [IO.File]::Move($temp, $stateFile)
    } finally { if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp } }
}

function Remove-Owned($Record) {
    if ($Record.OwnPackage) {
        foreach ($published in @(Get-MuxPackages $Record.CatalogHash)) {
            & pnputil.exe /delete-driver $published /uninstall | Out-Host
            if ($LASTEXITCODE -eq 3010) { $script:restartRequired = $true }
            elseif ($LASTEXITCODE -ne 0) { throw "Could not remove $published. Ownership retained for another Undo." }
        }
        if ($script:restartRequired) {
            Write-Host 'Restart and run Undo again to finish removing the mux package.'
            return
        }
        if (@(Get-MuxPackages $Record.CatalogHash).Count) { throw 'Mux package still staged. Restart and run Undo again.' }
    } else { Write-Host 'The mux package was already staged before Install and is being retained.' }
    foreach ($store in $Record.AddStores) {
        $certPath = "Cert:\LocalMachine\$store\$thumb"
        if (Test-Path -LiteralPath $certPath) { Remove-Item -LiteralPath $certPath }
    }
    Remove-Item -LiteralPath $stateFile
    Write-Host 'Removed the entries owned by this mux installer.'
}

function Invoke-MuxAction {
    if ($Action -eq 'Undo') {
        $record = Read-Ownership
        if ($record) { Remove-Owned $record } else { Write-Host 'No owned mux installation to remove.' }
        return
    }
    $catHash = Read-Manifest
    $child = Get-CheckedChild
    $published = @(Get-MuxPackages $catHash)
    if ($Action -eq 'Check') {
        if (!(Test-Binding $child $published)) { throw "Mux check failed: $($child.InstanceId), INF '$($child.DriverInfPath)', problem $($child.ProblemCode)." }
        Write-Host "Mux verified: $($child.InstanceId), $($child.DriverInfPath), problem 0. PMC and IOM ready."
        return
    }
    $record = Read-Ownership
    if ($record -and $record.CatalogHash -ne $catHash) { throw 'Staged release differs from the ownership record.' }
    if (Test-Binding $child $published) { Write-Host "Mux already verified: $($child.DriverInfPath), problem 0."; return }
    if ($child.Service -or ($child.DriverInfPath -and $child.DriverInfPath -notin $published)) { throw 'Another driver is bound to the mux device; stopped.' }
    if ($child.ProblemCode -eq 14) { $script:restartRequired = $true; Write-Host 'Restart and rerun Install.'; return }
    if ($child.ProblemCode -ne 28 -and !($child.DriverInfPath -in $published)) { throw "Unexpected mux problem $($child.ProblemCode)." }
    $newRecord = !$record
    if ($newRecord) {
        $missing = @($stores | Where-Object { !(Test-Path -LiteralPath "Cert:\LocalMachine\$_\$thumb") })
        $record = [pscustomobject]@{ Thumbprint=$thumb; InfHash=$infHash; CatalogHash=$catHash; OwnPackage=($published.Count -eq 0); AddStores=$missing }
        Write-Ownership $record
    }
    try {
        foreach ($store in $stores) {
            if (!(Test-Path -LiteralPath "Cert:\LocalMachine\$store\$thumb")) {
                if ($store -notin $record.AddStores) { throw "Previously existing $store signer is missing; stopped." }
                Import-Certificate -FilePath (Join-Path $pkg 'RedrixTcssMux.cer') -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
            }
        }
        $sig = Get-AuthenticodeSignature -LiteralPath (Join-Path $pkg 'RedrixTcssMux.cat')
        if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Thumbprint -ne $thumb) { throw 'Mux catalog signer verification failed.' }
        & pnputil.exe /add-driver (Join-Path $pkg 'RedrixTcssMux.inf') /install | Out-Host
        if ($LASTEXITCODE -eq 3010) { $script:restartRequired = $true; Write-Host 'Restart and rerun Install to verify the mux.'; return }
        if ($LASTEXITCODE -ne 0) { throw "Windows rejected the mux package ($LASTEXITCODE)." }
        $published = @(Get-MuxPackages $catHash)
        $until = [DateTime]::UtcNow.AddSeconds(20)
        do {
            $child = Read-Device 'INTC105C'
            if (Test-Binding $child $published) { break }
            if ($child.ProblemCode -eq 14) { $script:restartRequired = $true; Write-Host 'Restart and rerun Install.'; return }
            Start-Sleep -Milliseconds 500
        } while ([DateTime]::UtcNow -lt $until)
        $child = Get-CheckedChild
        if (!(Test-Binding $child $published)) { throw "Mux did not bind to the verified INF with problem code 0 (actual: $($child.ProblemCode))." }
        Write-Host "Mux installed: $($child.DriverInfPath), problem 0. PMC and IOM ready."
    } catch {
        $failure = $_
        if ($newRecord) {
            try { Remove-Owned $record } catch { Write-Warning $_.Exception.Message }
        }
        throw $failure
    }
}

$admin = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (!$admin.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run the CMD as administrator.' }
if ($Action -ne 'Check') {
    if (!(Test-Path -LiteralPath $work)) {
        if ($Action -eq 'Undo') { Write-Host 'No owned mux installation to remove.'; exit 0 }
        [IO.Directory]::CreateDirectory($work) | Out-Null
    }
    if ((Get-Item -LiteralPath $work).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Unexpected mux state directory.' }
    $lockPath = Join-Path $work 'install.lock'
    if ((Test-Path -LiteralPath $lockPath) -and ((Get-Item -LiteralPath $lockPath).Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'Unexpected lock path.' }
    $lockFile = [IO.File]::Open($lockPath, 'OpenOrCreate', 'ReadWrite', 'None')
}
try { Invoke-MuxAction } finally { if ($lockFile) { $lockFile.Dispose() } }
if ($restartRequired) { exit 3010 }
exit 0
