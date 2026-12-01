param(
    [string]$WdkRoot = (Join-Path $PSScriptRoot '..\Tcss-BuildTools\wdk\c'),
    [string]$SdkRoot = (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('trial-'+(Get-Date -Format 'yyyyMMdd-HHmmss')))
)
$ErrorActionPreference='Stop'
$sdk=Join-Path $SdkRoot 'bin\10.0.26100.0\x64'
$inf2cat=(Resolve-Path -LiteralPath (Join-Path $WdkRoot 'bin\10.0.26100.0\x86\Inf2Cat.exe')).Path
$kit=$OutputDirectory
$package=Join-Path $kit 'package'
New-Item -Type Directory -Path $package | Out-Null
Copy-Item "$PSScriptRoot\package\RedrixTcss.sys","$PSScriptRoot\package\RedrixTcss.inf" $package
$rsa=[Security.Cryptography.RSA]::Create(3072)
$request=[Security.Cryptography.X509Certificates.CertificateRequest]::new('CN=REDRIX private USB-C development build',$rsa,[Security.Cryptography.HashAlgorithmName]::SHA256,[Security.Cryptography.RSASignaturePadding]::Pkcs1)
$oid=[Security.Cryptography.OidCollection]::new()
[void]$oid.Add([Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))
$request.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($oid,$true))
$request.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509BasicConstraintsExtension]::new($false,$false,0,$true))
$request.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new([Security.Cryptography.X509Certificates.X509KeyUsageFlags]::DigitalSignature,$true))
$leaf=$request.CreateSelfSigned([DateTimeOffset]::UtcNow.AddDays(-1),[DateTimeOffset]::UtcNow.AddYears(2))
$scratch=Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid().ToString()+'.pfx')
$password=[Convert]::ToBase64String([Security.Cryptography.RandomNumberGenerator]::GetBytes(32))
try {
    [IO.File]::WriteAllBytes($scratch,$leaf.Export([Security.Cryptography.X509Certificates.X509ContentType]::Pfx,$password))
    & "$sdk\signtool.exe" sign /fd SHA256 /f $scratch /p $password "$package\RedrixTcss.sys"
    if ($LASTEXITCODE) { throw 'SYS signing failed' }
    & $inf2cat "/driver:$package" /os:10_GE_X64 /uselocaltime
    if ($LASTEXITCODE) { throw 'Catalog generation failed' }
    & "$sdk\signtool.exe" sign /fd SHA256 /f $scratch /p $password "$package\RedrixTcss.cat"
    if ($LASTEXITCODE) { throw 'Catalog signing failed' }
    [IO.File]::WriteAllBytes("$package\RedrixTcss.cer",$leaf.Export([Security.Cryptography.X509Certificates.X509ContentType]::Cert))
    $thumb=$leaf.Thumbprint
} finally {
    if (Test-Path -LiteralPath $scratch) { Remove-Item -LiteralPath $scratch }
    $leaf.Dispose(); $rsa.Dispose()
}
foreach ($name in 'RedrixTcss.cat','RedrixTcss.sys') {
    if ((Get-AuthenticodeSignature -LiteralPath "$package\$name").SignerCertificate.Thumbprint -ne $thumb) { throw "Signer mismatch on $name" }
}
$cms=[Security.Cryptography.Pkcs.SignedCms]::new()
$cms.Decode([IO.File]::ReadAllBytes("$package\RedrixTcss.cat"))
$cms.CheckSignature($true)
Get-ChildItem $package -File | ForEach-Object { [pscustomobject]@{Name=$_.Name;Hash=(Get-FileHash -LiteralPath $_.FullName).Hash} } | ConvertTo-Json | Set-Content "$kit\package-hashes.json" -Encoding ASCII
$installer=(Get-Content -Raw "$PSScriptRoot\Target.ps1").Replace('__LEAF__',$thumb).Replace('__MANIFEST__',(Get-FileHash "$kit\package-hashes.json").Hash).Replace('__INFHASH__',(Get-FileHash "$package\RedrixTcss.inf").Hash)
$installer | Set-Content "$kit\Target.ps1" -Encoding ASCII
$index=1
foreach ($name in 'Install','Check','Undo') {
    @('@echo off','cd /d "%~dp0"',('powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Target.ps1" -Action '+$name),'set "trialExit=%errorlevel%"','pause','exit /b %trialExit%') | Set-Content -Encoding ASCII (Join-Path $kit ('0'+$index+'-'+$name+'.cmd'))
    $index++
}
Copy-Item "$PSScriptRoot\Guide.txt" "$kit\手順.txt"
Write-Host "KIT=$kit"
