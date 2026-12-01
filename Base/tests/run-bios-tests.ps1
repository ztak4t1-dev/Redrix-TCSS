param(
    [string]$SdkRoot = (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'),
    [string]$VcRoot = $env:VCToolsInstallDir
)
$ErrorActionPreference = 'Stop'
$source = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
if (!$VcRoot) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$vs) { throw 'Supply -VcRoot or run in the Visual Studio x64 Developer PowerShell.' }
    $VcRoot = (Get-ChildItem -LiteralPath (Join-Path $vs 'VC\Tools\MSVC') -Directory |
        Sort-Object Name -Descending | Select-Object -First 1).FullName
}
$vc = (Resolve-Path -LiteralPath $VcRoot).Path
$sdk = (Resolve-Path -LiteralPath $SdkRoot).Path
$kit = '10.0.26100.0'
$generated = Join-Path $PSScriptRoot 'generated'
[IO.Directory]::CreateDirectory($generated) | Out-Null
$driver = [IO.File]::ReadAllText((Join-Path $source 'driver.c'))

# Compile the selected production definitions verbatim; all OS or hardware calls
# they make are supplied by the fixture.
$types = [regex]::Match($driver, '(?ms)^#define BIOS_ATTEMPT_LIMIT.*?^} REDRIX_CONTEXT;')
if (!$types.Success) { throw 'Cannot locate production device context.' }
[IO.File]::WriteAllText((Join-Path $generated 'bios-types.h'), $types.Value)
$definitions = foreach ($function in 'CheckBiosValue','CheckBios','BiosNotAvailable','Record','IdMatches','Enter','Leave','Poll') {
    $pattern = '(?ms)^static (?:NTSTATUS|BOOLEAN|VOID) ' + $function + '\([^;{}]+?\)\s*\{.*?^\}'
    $matchesForFunction = [regex]::Matches($driver, $pattern)
    if ($matchesForFunction.Count -ne 1) { throw "Expected one production definition of $function." }
    $matchesForFunction[0].Value
}
[IO.File]::WriteAllText((Join-Path $generated 'bios-code.h'), ($definitions -join [Environment]::NewLine))
$exe = Join-Path $generated 'bios-retry.exe'
$obj = Join-Path $generated 'bios-retry.obj'
$cc = Join-Path $vc 'bin\Hostx64\x64\cl.exe'
& $cc /nologo /std:c11 /W4 /WX /O2 "/I$generated" "/I$source\tests\include" "/I$source" "/I$vc\include" "/I$sdk\Include\$kit\ucrt" "/Fo$obj" "/Fe$exe" (Join-Path $PSScriptRoot 'bios-retry.c') /link "/libpath:$vc\lib\x64" "/libpath:$sdk\Lib\$kit\ucrt\x64" "/libpath:$sdk\Lib\$kit\um\x64"
if ($LASTEXITCODE) { throw "Compilation failed, code $LASTEXITCODE." }
& $exe
if ($LASTEXITCODE) { throw "Validation failed, code $LASTEXITCODE." }
