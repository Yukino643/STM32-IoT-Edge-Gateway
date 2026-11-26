param([string]$Compiler = 'gcc')
$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw '需要 PowerShell 7' }
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$OutputEncoding = [Text.UTF8Encoding]::new($false)
$projectRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$testExe = Join-Path $env:TEMP ('f407-jy901s-test-' + [guid]::NewGuid().ToString('N') + '.exe')
$sources = @(
    (Join-Path $PSScriptRoot 'test_jy901s.c'),
    (Join-Path $PSScriptRoot 'test_tft.c'),
    (Join-Path $PSScriptRoot 'test_oled.c'),
    (Join-Path $projectRoot 'hardware\oled\oled.c'),
    (Join-Path $projectRoot 'APP\oled_app.c'),
    (Join-Path $projectRoot 'hardware\tft_spi\tft_spi.c'),
    (Join-Path $projectRoot 'APP\tft_app.c'),
    (Join-Path $projectRoot 'hardware\jy901s\jy901s.c'),
    (Join-Path $projectRoot 'APP\jy901s_app.c'),
    (Join-Path $projectRoot 'APP\scheduler.c'),
    (Join-Path $projectRoot 'APP\uart_app.c'),
    (Join-Path $projectRoot 'APP\ringbuffer.c')
)
try {
    & $Compiler '-std=c11' '-Wall' '-Wextra' '-Werror' '-pedantic' '-O2' '-g' `
        '-I' (Join-Path $PSScriptRoot 'stubs') `
        '-I' (Join-Path $projectRoot 'hardware\jy901s') `
        '-I' (Join-Path $projectRoot 'hardware\tft_spi') `
        '-I' (Join-Path $projectRoot 'hardware\oled') `
        '-I' (Join-Path $projectRoot 'APP') @sources '-o' $testExe
    if ($LASTEXITCODE -ne 0) { throw "主机测试编译失败：$LASTEXITCODE" }
    & $testExe
    if ($LASTEXITCODE -ne 0) { throw "主机测试失败：$LASTEXITCODE" }
} finally {
    if (Test-Path -LiteralPath $testExe) { Remove-Item -LiteralPath $testExe }
}
