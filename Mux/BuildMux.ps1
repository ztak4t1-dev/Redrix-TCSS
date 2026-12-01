[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$WdkRoot = (Join-Path $PSScriptRoot '..\..\redrix-toolchain\wdk'),
    [string]$SdkRoot = (Join-Path $PSScriptRoot '..\..\redrix-toolchain\sdk'),
    [string]$TemplatePath = (Join-Path $PSScriptRoot 'MuxTarget.ps1')
)

$ErrorActionPreference = 'Stop'
$infVerif = (Resolve-Path -LiteralPath (Join-Path $WdkRoot 'tools\10.0.26100.0\x64\InfVerif.exe')).Path
$inf2Cat = (Resolve-Path -LiteralPath (Join-Path $WdkRoot 'bin\10.0.26100.0\x86\Inf2Cat.exe')).Path
$signTool = (Resolve-Path -LiteralPath (Join-Path $SdkRoot 'bin\10.0.26100.0\x64\signtool.exe')).Path
$template = [IO.File]::ReadAllText((Resolve-Path -LiteralPath $TemplatePath).Path)
foreach ($token in '__LEAF__','__MANIFEST__','__INFHASH__') {
    if (!$template.Contains($token)) { throw "Missing $token in $TemplatePath." }
}

$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
if (Test-Path -LiteralPath $output) { throw "Select a new output directory: $output" }
$parent = [IO.Path]::GetDirectoryName($output)
[void][IO.Directory]::CreateDirectory($parent)
$stageName = '.mux-build-' + [Guid]::NewGuid().ToString('N')
$stage = [IO.Path]::Combine($parent, $stageName)
$package = Join-Path $stage 'package'
$inf = Join-Path $package 'RedrixTcssMux.inf'
$catalog = Join-Path $package 'RedrixTcssMux.cat'
$certificate = Join-Path $package 'RedrixTcssMux.cer'
$manifest = Join-Path $stage 'package-hashes.json'
try {
    [void][IO.Directory]::CreateDirectory($package)
    # WDK accepts the standard UTF-16LE INF representation with CRLF line endings.
    $text = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'RedrixTcssMux.inf'))
    [IO.File]::WriteAllText($inf, ($text -replace '\r?\n', "`r`n"), [Text.Encoding]::Unicode)
    & $infVerif /w $inf
    if ($LASTEXITCODE -ne 0) { throw 'InfVerif failed.' }
    & $inf2Cat "/driver:$package" /os:10_GE_X64 /uselocaltime
    if ($LASTEXITCODE -ne 0) { throw 'Inf2Cat failed.' }

    # Use a fresh non-exportable code-signing key for this kit only.
    $leaf = New-SelfSignedCertificate -Type CodeSigningCert -Subject 'CN=REDRIX local PMC Mux development' -CertStoreLocation 'Cert:\CurrentUser\My' -Provider 'Microsoft Software Key Storage Provider' -KeyAlgorithm RSA -KeyLength 3072 -HashAlgorithm SHA256 -KeyExportPolicy NonExportable -NotAfter (Get-Date).AddYears(2)
    try {
        $thumb = $leaf.Thumbprint
        & $signTool sign /s My /sha1 $thumb /fd SHA256 $catalog
        if ($LASTEXITCODE -ne 0) { throw 'Catalog signing failed.' }
        [IO.File]::WriteAllBytes($certificate, $leaf.Export([Security.Cryptography.X509Certificates.X509ContentType]::Cert))
    } finally {
        Remove-Item -LiteralPath ('Cert:\CurrentUser\My\' + $leaf.Thumbprint) -DeleteKey -Force
    }

    # Check the signed catalog without adding the build certificate to trusted roots.
    Add-Type -AssemblyName System.Security
    $cms = [Security.Cryptography.Pkcs.SignedCms]::new()
    $cms.Decode([IO.File]::ReadAllBytes($catalog))
    $cms.CheckSignature($true)
    if ($cms.SignerInfos.Count -ne 1 -or $cms.SignerInfos[0].Certificate.Thumbprint -ne $thumb) {
        throw 'Catalog signer differs from the release certificate.'
    }
    $infHash = (Get-FileHash -LiteralPath $inf -Algorithm SHA256).Hash
    $memberDump = & certutil.exe -dump $catalog
    if ($LASTEXITCODE -ne 0 -or !($memberDump -match "\b${infHash}\b")) {
        throw 'Signed catalog does not contain the SHA256 identifier for the packaged INF.'
    }
    $files = foreach ($path in $inf,$catalog,$certificate) {
        [pscustomobject]@{Name = [IO.Path]::GetFileName($path); Hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash}
    }
    [IO.File]::WriteAllText($manifest, (ConvertTo-Json -InputObject $files), [Text.Encoding]::ASCII)
    $manifestHash = (Get-FileHash -LiteralPath $manifest -Algorithm SHA256).Hash
    $installer = $template.Replace('__LEAF__', $thumb).Replace('__MANIFEST__', $manifestHash).Replace('__INFHASH__', $infHash)
    [IO.File]::WriteAllText((Join-Path $stage 'MuxTarget.ps1'), $installer, [Text.UTF8Encoding]::new($true))
    [IO.Directory]::Move($stage, $output)
    Write-Output "Built $output"
} finally {
    if (Test-Path -LiteralPath $stage) {
        $resolved = (Resolve-Path -LiteralPath $stage).Path
        if ($resolved -eq [IO.Path]::Combine($parent, $stageName)) {
            Remove-Item -LiteralPath $resolved -Recurse -Force
        }
    }
}
