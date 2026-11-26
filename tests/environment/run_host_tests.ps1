param([string]$Compiler = 'gcc')
$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'PowerShell 7 is required' }
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$OutputEncoding = [Text.UTF8Encoding]::new($false)
$driver = Join-Path $PSScriptRoot '../../hardware/aht20_bmp280'
$testExe = Join-Path $env:TEMP ('f407-environment-' + [guid]::NewGuid().ToString('N') + '.exe')
$sources = @(
    (Join-Path $PSScriptRoot 'test_environment.c'),
    (Join-Path $driver 'aht20_bmp280.c')
)
try {
    & $Compiler '-std=c11' '-Wall' '-Wextra' '-Werror' '-pedantic' '-O2' '-I' $PSScriptRoot '-I' $driver @sources '-o' $testExe
    if ($LASTEXITCODE -ne 0) { throw "Host build failed: $LASTEXITCODE" }
    & $testExe
    if ($LASTEXITCODE -ne 0) { throw "Host test failed: $LASTEXITCODE" }
} finally {
    if (Test-Path -LiteralPath $testExe) { Remove-Item -LiteralPath $testExe }
}
