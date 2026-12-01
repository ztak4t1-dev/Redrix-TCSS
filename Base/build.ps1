param(
    [string]$WdkRoot = (Join-Path $PSScriptRoot '..\Tcss-BuildTools\wdk\c'),
    [string]$SdkRoot = (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'),
    [string]$VcRoot
)
$ErrorActionPreference = 'Stop'
$wdk = (Resolve-Path -LiteralPath $WdkRoot).Path
$sdk = (Resolve-Path -LiteralPath $SdkRoot).Path
$kit = '10.0.26100.0'
if (!$VcRoot) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $VcRoot = (Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name -Descending | Select-Object -First 1).FullName
}
$vc = (Resolve-Path -LiteralPath $VcRoot).Path
$bin = "$vc\bin\Hostx64\x64"
$obj = Join-Path $PSScriptRoot 'obj'
$package = Join-Path $PSScriptRoot 'package'
New-Item -Type Directory -Path $obj,$package -Force | Out-Null
$includes = @("$wdk\Include\$kit\km","$wdk\Include\$kit\km\crt","$wdk\Include\$kit\shared","$wdk\Include\wdf\kmdf\1.33","$sdk\Include\$kit\shared","$sdk\Include\$kit\ucrt","$vc\include") | ForEach-Object { "/I$_" }
$objects = foreach ($name in 'driver','ec','pmc','iom') {
    & "$bin\cl.exe" /nologo /c /kernel /GS /Zp8 /O2 /W4 /wd4324 /Zl /Gy /utf-8 /guard:cf /D_AMD64_ /DAMD64 /D_WIN64 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=33 @includes "/Fo$obj\$name.obj" "$PSScriptRoot\$name.c" | Out-Host
    if ($LASTEXITCODE) { throw "Compilation failed for $name" }
    "$obj\$name.obj"
}
& "$bin\link.exe" /nologo /driver /subsystem:native,10.00 /machine:x64 /entry:FxDriverEntry /nodefaultlib /integritycheck /dynamicbase /nxcompat /guard:cf /release /opt:ref /opt:icf "/out:$package\RedrixTcss.sys" "/libpath:$wdk\Lib\$kit\km\x64" "/libpath:$wdk\Lib\wdf\kmdf\x64\1.33" @objects WdfDriverEntry.lib WdfLdr.lib BufferOverflowFastFailK.lib ntoskrnl.lib hal.lib wmilib.lib ntstrsafe.lib
if ($LASTEXITCODE) { throw 'Link failed' }
Copy-Item -LiteralPath "$PSScriptRoot\RedrixTcss.inf" -Destination $package -Force
& "$wdk\tools\$kit\x64\infverif.exe" /w "$package\RedrixTcss.inf"
if ($LASTEXITCODE) { throw 'Windows Driver INF verification failed' }
