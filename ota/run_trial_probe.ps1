[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidateSet('Install', 'Arm', 'Status')]
    [string]$Action
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'PowerShell 7 is required.' }
[Console]::OutputEncoding = $OutputEncoding = [Text.UTF8Encoding]::new($false)
$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root 'MDK-ARM/build/ota-trial-probe'
$aHex = 'A/gateway-slot-A.hex'
$aBin = 'A/gateway-slot-A.bin'
$bootHex = 'boot/gateway-boot-trial.hex'
$bootBin = 'boot/gateway-boot-trial.bin'
$armHex = 'gateway-arm-trial.hex'
$bHash = 'B2DEC10EA5BE7CC8F68E01A58B7134296155E1A54492D0226050035D2EF8FCC4'
$bSize = 207376

$ocd = Join-Path $env:USERPROFILE '.eide/tools/openocd_7a1adfbec_mingw32'
$exe = Join-Path $ocd 'bin/openocd.exe'
$options = @('-s', (Join-Path $ocd 'share/openocd/scripts'), '-f', 'interface/cmsis-dap.cfg',
    '-c', 'transport select swd', '-f', 'target/stm32f4x.cfg', '-c', 'adapter speed 400',
    '-c', 'gdb_port disabled', '-c', 'tcl_port disabled', '-c', 'telnet_port disabled')

function Invoke-Dap {
    param([string[]]$Commands)
    if (Get-Process -Name openocd -ErrorAction SilentlyContinue) {
        throw 'Close the running OpenOCD session before continuing.'
    }
    $arguments = @($options)
    foreach ($command in $Commands) { $arguments += @('-c', $command) }
    & $exe @arguments
    if ($LASTEXITCODE -ne 0) { throw "OpenOCD failed ($LASTEXITCODE)." }
}

$readStatus = @('init', 'mdw 0xE000ED08 1', 'mdw 0x080E0000 4', 'mdw 0x40023874 1', 'shutdown')
if ($Action -eq 'Status') {
    Invoke-Dap $readStatus
    return
}

$hashes = Get-Content -LiteralPath (Join-Path $buildDir 'hashes.json') -Raw -Encoding utf8 |
    ConvertFrom-Json -AsHashtable
foreach ($item in @($aHex, $aBin, $bootHex, $bootBin, $armHex)) {
    $artifact = Join-Path $buildDir $item
    if ((Get-FileHash -LiteralPath $artifact).Hash -ne $hashes[$item]) {
        throw "Build artifact checksum mismatch: $item"
    }
}

function Program-Hex {
    param([string]$RelativePath)
    $path = (Join-Path $buildDir $RelativePath).Replace('\', '/')
    Invoke-Dap @("program {$path} verify reset exit")
}

# Snapshot Flash without halting so a failed preflight leaves the gateway running.
$scratch = New-Item -ItemType Directory -Path (Join-Path $env:TEMP ('gateway-trial-' + [guid]::NewGuid().ToString('N')))
$bCapture = Join-Path $scratch.FullName 'b.bin'
$metaCapture = Join-Path $scratch.FullName 'meta.bin'
$aCapture = Join-Path $scratch.FullName 'a.bin'
$bootCapture = Join-Path $scratch.FullName 'boot.bin'
function Get-DumpCommand {
    param([string]$Path, [string]$Address, [long]$Size)
    'dump_image {{{0}}} {1} {2}' -f $Path.Replace('\', '/'), $Address, $Size
}

try {
    $commands = @('init', 'mdw 0xE000ED08 1', 'mdw 0x40023C14 1',
        (Get-DumpCommand $bCapture '0x08080000' $bSize),
        (Get-DumpCommand $metaCapture '0x080E0000' 131072))
    if ($Action -eq 'Arm') {
        $commands += @(
            (Get-DumpCommand $aCapture '0x08020000' (Get-Item -LiteralPath (Join-Path $buildDir $aBin)).Length),
            (Get-DumpCommand $bootCapture '0x08000000' (Get-Item -LiteralPath (Join-Path $buildDir $bootBin)).Length)
        )
    }
    $readback = (Invoke-Dap ($commands + 'shutdown') 2>&1) -join [char]10
    Write-Host $readback
    if ($readback -notmatch '(?im)^\s*0xe000ed08:\s+08080000\b' -or
        (Get-FileHash -LiteralPath $bCapture).Hash -ne $bHash) {
        throw 'Expected the verified B firmware to be running.'
    }
    $option = [regex]::Match($readback, '(?im)^\s*0x40023c14:\s+([0-9a-f]{8})\b')
    if (!$option.Success -or ([Convert]::ToUInt32($option.Groups[1].Value, 16) -band 0x20) -eq 0) {
        throw 'This trial requires the IWDG software start option.'
    }
    $meta = [IO.File]::ReadAllBytes($metaCapture)
    $prefixSize = if ($Action -eq 'Arm') { 16 } else { 0 }
    $blankTail = [byte[]]::new(131072 - $prefixSize)
    [Array]::Fill($blankTail, [byte]0xff)
    $blankTailHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($blankTail))
    if ($meta.Length -ne 131072 -or
        [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($meta[$prefixSize..131071])) -ne $blankTailHash) {
        throw 'Metadata sector has unexpected data.'
    }
    if ($Action -eq 'Arm') {
        $erased = ($meta[0..15] -ne 255).Count -eq 0
        if (!$erased -and ([BitConverter]::ToUInt32($meta, 0) -ne 0x314C5254 -or $meta[13] -ne 255)) {
            throw 'Metadata is not an erased or unconfirmed trial record.'
        }
        if ((Get-FileHash -LiteralPath $aCapture).Hash -ne $hashes[$aBin] -or
            (Get-FileHash -LiteralPath $bootCapture).Hash -ne $hashes[$bootBin]) {
            throw 'Install the matching A firmware and trial bootloader first.'
        }
    }
} finally {
    foreach ($capture in @($aCapture, $bCapture, $metaCapture, $bootCapture)) {
        if (Test-Path -LiteralPath $capture) { Remove-Item -LiteralPath $capture }
    }
    Remove-Item -LiteralPath $scratch.FullName
}

if ($Action -eq 'Install') {
    Program-Hex $aHex
    Program-Hex $bootHex
    Invoke-Dap $readStatus
} else {
    Program-Hex $armHex
}
