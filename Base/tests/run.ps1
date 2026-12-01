$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vc = (Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name -Descending | Select-Object -First 1).FullName
$sdk = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'
$kit = '10.0.26100.0'
$bin = Join-Path $vc 'bin\Hostx64\x64'
$tempRoot = Join-Path ([IO.Path]::GetTempPath()) ('RedrixPmcTests-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $tempRoot | Out-Null
try {
    foreach ($test in 'pmc_protocol','ec_protocol') {
        $exe = Join-Path $tempRoot "$test.exe"
        & "$bin\cl.exe" /nologo /std:c11 /W4 /WX /O2 "/I$PSScriptRoot\include" "/I$vc\include" "/I$sdk\Include\$kit\ucrt" "/Fo$tempRoot\$test.obj" "/Fe$exe" "$PSScriptRoot\$test.c" /link "/libpath:$vc\lib\x64" "/libpath:$sdk\Lib\$kit\ucrt\x64" "/libpath:$sdk\Lib\$kit\um\x64"
        if ($LASTEXITCODE -ne 0) { throw "$test compilation failed." }
        & $exe
        if ($LASTEXITCODE -ne 0) { throw "$test failed." }
    }
} finally {
    foreach ($name in 'pmc_protocol.obj','pmc_protocol.exe','ec_protocol.obj','ec_protocol.exe') {
        $path = Join-Path $tempRoot $name
        if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path }
    }
    if (-not (Get-ChildItem -LiteralPath $tempRoot -Force)) { Remove-Item -LiteralPath $tempRoot }
}
