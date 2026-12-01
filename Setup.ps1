param(
    [Parameter(Mandatory)]
    [ValidateSet('Install','Check','UndoMux')]
    [string]$Action
)
$ErrorActionPreference = 'Stop'
$base = Join-Path $PSScriptRoot 'Base\Target.ps1'
$mux = Join-Path $PSScriptRoot 'Mux\MuxTarget.ps1'
$windowsPS = Join-Path $env:windir 'System32\WindowsPowerShell\v1.0\powershell.exe'
$parentInfHash = 'E6DD34C2DF179961268756DCA3B0F41EC81662C77C0AFC3652FBEA77C53B92BE'
$baseScriptHash = '826C16861FA5DF9757EC47C0D43208C9890B7D0BACED1E34B706ED6E3A107D9B'
$baseSigner = '1FEAB0F11108A6E731AA1666EB98B0FE5234CDDF'
$admin = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (!$admin.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Right-click the CMD file and select Run as administrator.'
}
if ($Action -eq 'UndoMux') {
    & $windowsPS -NoProfile -ExecutionPolicy Bypass -File $mux -Action Undo
    exit $LASTEXITCODE
}
if ($Action -eq 'Check') {
    & $windowsPS -NoProfile -ExecutionPolicy Bypass -File $mux -Action Check
    exit $LASTEXITCODE
}

$pc = Get-CimInstance Win32_ComputerSystem
if ($pc.Manufacturer -ne 'Google' -or $pc.Model -ne 'Redrix' -or
    (Get-CimInstance Win32_BIOS).SMBIOSBIOSVersion -ne 'MrChromebox-2609.3') {
    throw 'This release is for Google Redrix with MrChromebox-2609.3.'
}
if ((Get-FileHash -LiteralPath $base).Hash -ne $baseScriptHash) { throw 'Unexpected base installer.' }
$parentDevices = @(Get-PnpDevice -PresentOnly | Where-Object InstanceId -match '^ACPI\\(INTC1026|INTC1079)\\')
$parentsReady = $true
foreach ($id in 'INTC1026', 'INTC1079') {
    $nodes = @($parentDevices | Where-Object InstanceId -like "ACPI\$id\*")
    if ($nodes.Count -ne 1) { throw "Expected one $id device." }
    $node = $nodes[0]
    $inf = (Get-PnpDeviceProperty -InstanceId $node.InstanceId -KeyName DEVPKEY_Device_DriverInfPath).Data
    if ($inf) {
        if ($inf -notmatch '^oem\d+\.inf$' -or (Get-FileHash -LiteralPath (Join-Path "$env:windir\INF" $inf)).Hash -ne $parentInfHash) {
            throw "Another driver is assigned to $id. Review it before installing this release."
        }
    }
    if (!$inf -or $node.Status -ne 'OK') { $parentsReady = $false }
}
$parameters = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\RedrixTcss\Parameters' -ErrorAction SilentlyContinue
if ($parentsReady -and $parameters.ProbeReady -eq 1 -and $parameters.ProbeStatus -eq 0 -and $parameters.ControlEnabled -eq 1) {
    Write-Host 'Existing RedrixTcss 0.1.2 parent control is active.'
} else {
    $record = Join-Path $env:ProgramFiles 'REDRIX-TCSS-Trial\ownership.json'
    if ((Test-Path -LiteralPath $record) -and (Get-Content -Raw -LiteralPath $record | ConvertFrom-Json).Thumbprint -ne $baseSigner) {
        throw 'Another RedrixTcss trial is recorded. Use its own Undo before installing this release.'
    }
    & $windowsPS -NoProfile -ExecutionPolicy Bypass -File $base -Action Install
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    $parameters = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\RedrixTcss\Parameters' -ErrorAction SilentlyContinue
    if ($parameters.ControlEnabled -ne 1 -or $parameters.ProbeReady -ne 1) {
        Write-Host 'Base setup is incomplete. Follow the base installer message, then rerun 01-Install.cmd.'
        exit 3010
    }
}
& $windowsPS -NoProfile -ExecutionPolicy Bypass -File $mux -Action Install
exit $LASTEXITCODE
