[CmdletBinding()]
param([Parameter(Mandatory)][ValidateSet('Install', 'Status')][string]$Action)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'PowerShell 7 is required.' }
[Console]::OutputEncoding = $OutputEncoding = [Text.UTF8Encoding]::new($false)

$root = Split-Path -Parent $PSScriptRoot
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

$status = @('init', 'mdw 0xE000ED08 1', 'mdw 0x08004000 5', 'mdw 0x08008000 5',
    'mdw 0x080E0010 4', 'shutdown')
if ($Action -eq 'Status') {
    Invoke-Dap $status
    return
}

$legacy = Join-Path $root 'MDK-ARM/build/ota-remote-auto-confirm'
$build = Join-Path $root 'MDK-ARM/build/ota-dual-v3'
$oldBoot = Join-Path $legacy 'boot/gateway-boot-remote.bin'
$oldApp = Join-Path $legacy 'gateway-ota-remote-B.bin'
$credential = Join-Path $legacy 'gateway-dtu-credential-local.bin'
$boot = Join-Path $build 'boot/gateway-boot-ab.bin'
$app = Join-Path $build 'B/gateway-slot-B.bin'
$record = Join-Path $build 'B/gateway-confirmed-B.bin'
foreach ($path in @($oldBoot, $oldApp, $credential, $boot, $app, $record)) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing artifact: $path" }
}

$image = [IO.File]::ReadAllBytes($app)
$meta = [IO.File]::ReadAllBytes($record)
$bootLength = (Get-Item -LiteralPath $boot).Length
if ($bootLength -le 64 -or $bootLength -gt 0x4000 -or
    $image.Length -le 0x188 -or $image.Length -gt 0x60000 -or
    $meta.Length -ne 20 -or [BitConverter]::ToUInt32($meta, 0) -ne 0x324C5254 -or
    [BitConverter]::ToUInt32($meta, 8) -ne $image.Length -or
    [BitConverter]::ToUInt32($meta, 12) -ne 0xFFFFA55Au -or [BitConverter]::ToUInt32($meta, 16) -ne 3) {
    throw 'The v3 slot B or Bootloader artifact is invalid.'
}
$msp = [BitConverter]::ToUInt32($image, 0)
$reset = [BitConverter]::ToUInt32($image, 4)
if ($msp -le 0x20000000 -or $msp -gt 0x20020000 -or ($msp -band 7) -ne 0 -or
    ($reset -band 1) -eq 0 -or $reset -lt 0x08080189 -or $reset -ge (0x08080000 + $image.Length)) {
    throw 'The v3 slot B reset vector is invalid.'
}
$crc = & python -c 'import pathlib,sys,zlib; print(zlib.crc32(pathlib.Path(sys.argv[1]).read_bytes()))' $app
if ($LASTEXITCODE -ne 0 -or [uint32]$crc -ne [BitConverter]::ToUInt32($meta, 4)) {
    throw 'The v3 slot B image does not match its boot record.'
}

$backups = New-Item -ItemType Directory -Path (Join-Path $root 'backups') -Force
$backup = Join-Path $backups.FullName ('flash-before-ab-' + [guid]::NewGuid().ToString('N') + '.bin')
$dump = 'dump_image {{{0}}} 0x08000000 1048576' -f $backup.Replace('\', '/')
$readback = (Invoke-Dap @('init', 'mdw 0xE000ED08 1', 'mdw 0x40023C14 1', $dump, 'shutdown') 2>&1) -join "`n"
Write-Host $readback
$option = [regex]::Match($readback, '(?im)^\s*0x40023c14:\s+([0-9a-f]{8})\b')
if ($readback -notmatch '(?im)^\s*0xe000ed08:\s+08080000\b' -or !$option.Success -or
    ([Convert]::ToUInt32($option.Groups[1].Value, 16) -band 0x20) -eq 0) {
    throw 'Expected the legacy B slot and the software-start watchdog option.'
}
$bytes = [IO.File]::ReadAllBytes($backup)
if ($bytes.Length -ne 1048576 -or [BitConverter]::ToUInt32($bytes, 0xE0010) -ne 0x314C5254 -or
    [BitConverter]::ToUInt32($bytes, 0xE001C) -ne 0xFFFFA55Au) {
    throw 'Expected a confirmed legacy B record.'
}

function Test-Snapshot([string]$Expected, [int]$Offset) {
    $length = (Get-Item -LiteralPath $Expected).Length
    $actual = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData(
        [byte[]]$bytes[$Offset..($Offset + $length - 1)]))
    if ($actual -ne (Get-FileHash -LiteralPath $Expected).Hash) { throw "Flash mismatch at offset $Offset." }
}

Test-Snapshot $oldBoot 0
Test-Snapshot $oldApp 0x80000
Test-Snapshot $credential 0x10000
Write-Host "Private full Flash backup: $backup"

function Get-ProgramCommands([string]$Image, [string]$Base) {
    $path = $Image.Replace('\', '/')
    'flash write_image erase {{{0}}} {1} bin' -f $path, $Base
    'verify_image {{{0}}} {1} bin' -f $path, $Base
}

$steps = @('init', 'reset init') +
    (Get-ProgramCommands $app '0x08080000') +
    @('flash erase_address 0x08004000 0x4000') +
    (Get-ProgramCommands $record '0x08008000') +
    (Get-ProgramCommands $boot '0x08000000')
Invoke-Dap ($steps + @('reset run', 'shutdown'))
Invoke-Dap $status
