[CmdletBinding()]
param([Parameter(Mandatory)][ValidateSet('Install', 'Retry', 'SoftI2cOta', 'PromoteSoftI2c', 'Status')][string]$Action)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'PowerShell 7 is required.' }
[Console]::OutputEncoding = $OutputEncoding = [Text.UTF8Encoding]::new($false)
$root = Split-Path -Parent $PSScriptRoot
$baselineBuild = Join-Path $root 'MDK-ARM/build/ota-remote-trial'
$build = if ($Action -eq 'PromoteSoftI2c') {
    Join-Path $root 'MDK-ARM/build/ota-remote-soft-i2c'
} else {
    $baselineBuild
}
$previous = Join-Path $root 'MDK-ARM/build/ota-trial-probe'
$ocd = Join-Path $env:USERPROFILE '.eide/tools/openocd_7a1adfbec_mingw32'
$exe = Join-Path $ocd 'bin/openocd.exe'
$options = @('-s', (Join-Path $ocd 'share/openocd/scripts'), '-f', 'interface/cmsis-dap.cfg',
    '-c', 'transport select swd', '-f', 'target/stm32f4x.cfg', '-c', 'adapter speed 400',
    '-c', 'gdb_port disabled', '-c', 'tcl_port disabled', '-c', 'telnet_port disabled')

function Invoke-Dap([string[]]$Commands) {
    if (Get-Process -Name openocd -ErrorAction SilentlyContinue) {
        throw 'Close the running OpenOCD session before continuing.'
    }
    $arguments = @($options)
    foreach ($command in $Commands) { $arguments += @('-c', $command) }
    & $exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "OpenOCD failed ($LASTEXITCODE)." }
}

$status = @('init', 'mdw 0xE000ED08 1', 'mdw 0x080E0000 8', 'mdw 0x40023874 1', 'shutdown')
if ($Action -eq 'Status') {
    Invoke-Dap $status
    return
}

$hashes = Get-Content -LiteralPath (Join-Path $build 'hashes.json') -Encoding utf8 -Raw | ConvertFrom-Json
$newBoot = Join-Path $build 'boot/gateway-boot-remote.bin'
$newApp = Join-Path $build 'A/gateway-slot-A.bin'
$credential = Join-Path $build 'gateway-dtu-credential-local.bin'
$candidate = Join-Path $build 'gateway-ota-remote-B.bin'
foreach ($artifact in @(@($newBoot, $hashes.boot, 0x4000), @($newApp, $hashes.source, 0x60000),
                        @($credential, $hashes.credential, 48), @($candidate, $hashes.release, 0x60000))) {
    $item = Get-Item -LiteralPath $artifact[0]
    if ($item.Length -eq 0 -or $item.Length -gt $artifact[2] -or
        (Get-FileHash -LiteralPath $item.FullName).Hash -ne $artifact[1]) {
        throw "Artifact size or hash mismatch: $($item.Name)"
    }
}
if ((Get-Item -LiteralPath $credential).Length -ne 48) { throw 'Unexpected credential size.' }
$probeApp = Join-Path $root 'MDK-ARM/build/bmp280-soft-i2c/A/gateway-slot-A.bin'
$softOtaApp = Join-Path $root 'MDK-ARM/build/bmp280-soft-i2c-ota/A/gateway-slot-A.bin'
if ($Action -eq 'SoftI2cOta') {
    $image = [IO.File]::ReadAllBytes($softOtaApp)
    if ($image.Length -le 0x188 -or $image.Length -gt 0x60000) { throw 'Software I2C image outside slot A.' }
    $entry = [BitConverter]::ToUInt32($image, 4)
    if (($entry -band 1) -eq 0 -or $entry -lt 0x08020189 -or $entry -ge (0x08020000 + $image.Length)) {
        throw 'Invalid slot A reset vector.'
    }
}
$oldApp = Join-Path $previous 'A/gateway-slot-A.bin'
$oldBoot = Join-Path $previous 'boot/gateway-boot-trial.bin'
if ($Action -eq 'Install') {
    $oldManifest = Get-Content -LiteralPath (Join-Path $previous 'hashes.json') -Encoding utf8 -Raw |
        ConvertFrom-Json -AsHashtable
    foreach ($relative in @('A/gateway-slot-A.bin', 'boot/gateway-boot-trial.bin')) {
        if ((Get-FileHash -LiteralPath (Join-Path $previous $relative)).Hash -ne $oldManifest[$relative]) {
            throw "Previous bench artifact hash mismatch: $relative"
        }
    }
}

$backups = New-Item -ItemType Directory -Path (Join-Path $root 'backups') -Force
$backup = Join-Path $backups.FullName ('flash-before-remote-' + [guid]::NewGuid().ToString('N') + '.bin')
$dump = 'dump_image {{{0}}} 0x08000000 1048576' -f $backup.Replace('\', '/')
$readback = (Invoke-Dap @('init', 'mdw 0xE000ED08 1', 'mdw 0x40023C14 1', $dump, 'shutdown') 2>&1) -join "`n"
Write-Host $readback
$option = [regex]::Match($readback, '(?im)^\s*0x40023c14:\s+([0-9a-f]{8})\b')
if ($readback -notmatch '(?im)^\s*0xe000ed08:\s+08020000\b' -or !$option.Success -or
    ([Convert]::ToUInt32($option.Groups[1].Value, 16) -band 0x20) -eq 0) {
    throw 'Expected slot A to be running with the software-start watchdog option.'
}
$bytes = [IO.File]::ReadAllBytes($backup)
if ($bytes.Length -ne 1048576 -or [BitConverter]::ToUInt32($bytes, 0xE0000) -ne 0x314C5254 -or
    [BitConverter]::ToUInt32($bytes, 0xE000C) -ne 0xFFFFA55Au) {
    throw 'Unexpected bench or remote OTA metadata; no programming started.'
}

function Test-Snapshot([string]$Expected, [int]$Offset) {
    $length = (Get-Item -LiteralPath $Expected).Length
    $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData(
        [byte[]]$bytes[$Offset..($Offset + $length - 1)]))
    if ($hash -ne (Get-FileHash -LiteralPath $Expected).Hash) { throw "Flash mismatch at offset $Offset." }
}
Write-Host "Private full Flash backup: $backup"

function Get-ProgramCommands([string]$Image, [string]$Base) {
    $path = $Image.Replace('\', '/')
    'flash write_image erase {{{0}}} {1} bin' -f $path, $Base
    'verify_image {{{0}}} {1} bin' -f $path, $Base
}
if ($Action -eq 'Install') {
    Test-Snapshot $oldBoot 0
    Test-Snapshot $oldApp 0x20000
    if (($bytes[0xE0010..0xE001F] -ne 255).Count -ne 0) {
        throw 'Remote trial metadata is already in use.'
    }
    $steps = @('init', 'reset init') +
        (Get-ProgramCommands $credential '0x08010000') +
        (Get-ProgramCommands $newApp '0x08020000') +
        (Get-ProgramCommands $newBoot '0x08000000')
    Invoke-Dap ($steps + @('reset run', 'shutdown'))
} else {
    if ($Action -eq 'PromoteSoftI2c') {
        Test-Snapshot (Join-Path $baselineBuild 'boot/gateway-boot-remote.bin') 0
        Test-Snapshot $softOtaApp 0x20000
        Test-Snapshot (Join-Path $baselineBuild 'gateway-ota-remote-B.bin') 0x80000
    } else {
        Test-Snapshot $newBoot 0
        Test-Snapshot $candidate 0x80000
    }
    if ($Action -eq 'SoftI2cOta') {
        Test-Snapshot $probeApp 0x20000
    } elseif ($Action -ne 'PromoteSoftI2c') {
        Test-Snapshot $newApp 0x20000
    }
    Test-Snapshot $credential 0x10000
    if ([BitConverter]::ToUInt32($bytes, 0xE0010) -ne 0x314C5254 -or
        [BitConverter]::ToUInt32($bytes, 0xE001C) -ne 0xFFFFFF5Au -or
        ($bytes[0xE0020..0xFFFFF] -ne 255).Count -ne 0) {
        throw 'Retry requires an unconfirmed B trial and an otherwise unused metadata sector.'
    }
    $request = Join-Path $env:TEMP ('gateway-restore-meta-' + [guid]::NewGuid().ToString('N') + '.bin')
    try {
        # Keep the original A confirmation; the erased B record allows a fresh 4G download.
        [IO.File]::WriteAllBytes($request, [byte[]]$bytes[0xE0000..0xE000F])
        $steps = @('init', 'reset init')
        if ($Action -eq 'SoftI2cOta') {
            $steps += Get-ProgramCommands $softOtaApp '0x08020000'
        } elseif ($Action -eq 'PromoteSoftI2c') {
            $steps += Get-ProgramCommands $newApp '0x08020000'
            $steps += Get-ProgramCommands $newBoot '0x08000000'
        }
        $steps += Get-ProgramCommands $request '0x080E0000'
        Invoke-Dap ($steps + @('reset run', 'shutdown'))
    } finally {
        if (Test-Path -LiteralPath $request) { Remove-Item -LiteralPath $request }
    }
}
Invoke-Dap $status
