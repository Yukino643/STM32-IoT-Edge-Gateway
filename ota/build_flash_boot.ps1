[CmdletBinding()]
param(
    [string]$KeilRoot = 'D:\Keil_v5',
    [switch]$TransportProbe,
    [switch]$FlashProbe,
    [switch]$BootSlotBTest,
    [switch]$DownloadProbe,
    [switch]$WriteProbe,
    [switch]$SignatureProbe,
    [switch]$TrialProbe,
    [switch]$RemoteTrial,
    [switch]$DualSlot,
    [uint32]$Version,
    [uint32]$RestoredFrom,
    [string]$SigningKeyPath,
    [switch]$SoftI2cProbe,
    [switch]$SoftI2cOta,
    [ValidatePattern('^[a-zA-Z0-9][a-zA-Z0-9-]*$')][string]$OutputVariant
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'PowerShell 7 is required.' }
[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
$OutputEncoding = [System.Text.UTF8Encoding]::new($false)

$root = Split-Path -Parent $PSScriptRoot
$mdk = Join-Path $root 'MDK-ARM'
$selectedVariants = @($TransportProbe, $FlashProbe, $BootSlotBTest, $DownloadProbe, $WriteProbe, $DualSlot,
    $SignatureProbe, $TrialProbe, $RemoteTrial, $SoftI2cProbe, $SoftI2cOta) |
    Where-Object { $_ }
if (@($selectedVariants).Count -gt 1) { throw 'Select a single test variant.' }
if ($PSBoundParameters.ContainsKey('RestoredFrom') -and (!$DualSlot -or !$RestoredFrom -or $RestoredFrom -ge $Version)) {
    throw '-RestoredFrom requires -DualSlot and a positive source version below -Version.'
}
$variant = if ($DualSlot) { "ota-dual-v$Version" }
    elseif ($RemoteTrial) { 'ota-remote-trial' }
    elseif ($SoftI2cOta) { 'bmp280-soft-i2c-ota' }
    elseif ($SoftI2cProbe) { 'bmp280-soft-i2c' }
    elseif ($TrialProbe) { 'ota-trial-probe' }
    elseif ($SignatureProbe) { 'ota-signature-probe' }
    elseif ($WriteProbe) { 'ota-write-probe' }
    elseif ($DownloadProbe) { 'ota-download-probe' }
    elseif ($BootSlotBTest) { 'ota-boot-b-test' }
    elseif ($FlashProbe) { 'ota-flash-probe' }
    elseif ($TransportProbe) { 'ota-probe' }
    else { 'ota' }
if ($OutputVariant) { $variant = $OutputVariant }
$buildRoot = Join-Path $mdk "build/$variant"
$bin = Join-Path $KeilRoot 'ARM/ARMCLANG/bin'
$fromelf = Join-Path $bin 'fromelf.exe'
$uv4 = Join-Path $KeilRoot 'UV4/UV4.exe'
$encoding = [System.Text.UTF8Encoding]::new($false, $true)

function Invoke-Tool {
    param([string]$Program, [string[]]$Arguments)
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program returned $LASTEXITCODE." }
}

function Test-Image {
    param([string]$Path, [uint32]$Base, [uint32]$Capacity, [uint32]$VectorSize)
    $bytes = [IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -le $VectorSize -or $bytes.Length -gt $Capacity) {
        throw "Image outside partition bounds: $Path"
    }
    $msp = [BitConverter]::ToUInt32($bytes, 0)
    $reset = [BitConverter]::ToUInt32($bytes, 4)
    $entry = $reset -band 0xFFFFFFFEu
    if ($msp -le 0x20000000 -or $msp -gt 0x20020000 -or ($msp -band 7) -or
        ($reset -band 1) -eq 0 -or $entry -lt ($Base + $VectorSize) -or
        $entry -ge ($Base + $bytes.Length)) {
        throw "Invalid initial MSP or reset vector: $Path"
    }
    '{0}: {1} bytes, MSP=0x{2:X8}, reset=0x{3:X8}' -f
        (Split-Path -Leaf $Path), $bytes.Length, $msp, $reset
}

function Build-Slot {
    param([string]$Slot, [uint32]$Base)
    $name = "gateway-slot-$Slot"
    $dir = Join-Path $buildRoot $Slot
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
    $log = Join-Path $dir 'build.log'
    $projectPath = Join-Path $mdk "ota-build-$variant-$Slot.uvprojx"
    $source = Join-Path $mdk 'F407ZGT6_example.uvprojx'
    $project = [xml][IO.File]::ReadAllText($source, $encoding)
    $target = $project.Project.Targets.Target
    $target.TargetName = $name
    $common = $target.TargetOption.TargetCommonOption
    $common.Cpu = $common.Cpu -replace 'IROM\([^)]*\)', ('IROM(0x{0:X8}-0x{1:X8})' -f $Base, ($Base + 0x5FFFF))
    $common.OutputDirectory = "build\$variant\$Slot\"
    $common.ListingPath = $common.OutputDirectory
    $common.OutputName = $name
    $arm = $target.TargetOption.TargetArmAds
    $mem = $arm.ArmAdsMisc.OnChipMemories
    foreach ($region in @($mem.IROM, $mem.OCR_RVCT4)) {
        $region.StartAddress = '0x{0:X8}' -f $Base
        $region.Size = '0x00060000'
    }
    $arm.Cads.VariousControls.Define += ',USER_VECT_TAB_ADDRESS,VECT_TAB_OFFSET=0x{0:X8}' -f ($Base - 0x08000000)
    $sources = @()
    if ($SoftI2cProbe) {
        $arm.Cads.VariousControls.Define += ',GATEWAY_DTU_FLASH_CREDENTIAL'
    }
    if ($DualSlot) {
        $arm.Cads.VariousControls.Define += ',GATEWAY_OTA_AB,GATEWAY_OTA_REMOTE_SOURCE,GATEWAY_OTA_DOWNLOAD_PROBE,GATEWAY_OTA_TRIAL_APP,GATEWAY_DTU_FLASH_CREDENTIAL'
        $arm.Cads.VariousControls.Define += ",GATEWAY_OTA_VERSION=${Version}UL"
        if ($Slot -eq 'B') { $arm.Cads.VariousControls.Define += ',GATEWAY_OTA_REMOTE_CANDIDATE' }
        $arm.Cads.VariousControls.IncludePath += ";.\build\$variant;..\ota\vendor\monocypher"
        $sources = @('transport_probe.c', 'download_probe.c', 'remote_update.c', 'signature.c',
            'trial_app.c', 'vendor\monocypher\monocypher.c', 'vendor\monocypher\monocypher-ed25519.c')
    } elseif ($RemoteTrial -and $Slot -eq 'B') {
        $arm.Cads.VariousControls.Define += ',GATEWAY_OTA_REMOTE_CANDIDATE,GATEWAY_OTA_TRIAL_APP'
        $sources = @('trial_app.c')
    } elseif ($RemoteTrial -or $SoftI2cOta) {
        $arm.Cads.VariousControls.Define += ',GATEWAY_OTA_REMOTE_SOURCE,GATEWAY_OTA_DOWNLOAD_PROBE'
        $arm.Cads.VariousControls.IncludePath += ";.\build\$variant;..\ota\vendor\monocypher"
        $sources = @('transport_probe.c', 'download_probe.c', 'remote_update.c', 'signature.c',
            'vendor\monocypher\monocypher.c', 'vendor\monocypher\monocypher-ed25519.c')
    } elseif ($TrialProbe) {
        $arm.Cads.VariousControls.Define += ',GATEWAY_OTA_TRIAL_APP'
        $sources = @('trial_app.c')
    } elseif ($SignatureProbe) {
        $arm.Cads.VariousControls.Define += ',GATEWAY_OTA_SIGNATURE_PROBE'
        $arm.Cads.VariousControls.IncludePath += ";.\build\$variant;..\ota\vendor\monocypher"
        $sources = @(
            'signature.c', 'signature_probe.c',
            'vendor\monocypher\monocypher.c', 'vendor\monocypher\monocypher-ed25519.c'
        )
    } elseif ($DownloadProbe -and $Slot -eq 'A') {
        $arm.Cads.VariousControls.Define += ',GATEWAY_OTA_DOWNLOAD_IMAGE'
    } elseif ($DownloadProbe -or $WriteProbe) {
        $arm.Cads.VariousControls.Define += ',GATEWAY_OTA_DOWNLOAD_PROBE'
        $sources = @('transport_probe.c', 'download_probe.c')
        if ($WriteProbe) {
            $arm.Cads.VariousControls.Define += ',GATEWAY_OTA_WRITE_PROBE'
            $sources += 'write_probe.c'
        }
    } elseif ($TransportProbe -or $FlashProbe) {
        $arm.Cads.VariousControls.Define += ',GATEWAY_OTA_TRANSPORT_PROBE'
        $sources = @('transport_probe.c')
        if ($FlashProbe) {
            $arm.Cads.VariousControls.Define += ',GATEWAY_OTA_FLASH_PROBE'
            $sources += 'flash_probe.c'
        }
    }
    if ($sources.Count -ne 0) {
        $group = $target.Groups.Group | Where-Object { $_.Files.File.FileName -contains 'dtu_app.c' }
        if (!$group) { throw 'Keil APP source group was not found.' }
        foreach ($sourcePath in $sources) {
            $sourceName = Split-Path -Leaf $sourcePath
            $file = $project.CreateElement('File')
            $file.InnerXml = "<FileName>$sourceName</FileName><FileType>1</FileType><FilePath>..\ota\$sourcePath</FilePath>"
            [void]$group.Files.AppendChild($file)
        }
    }
    [IO.File]::WriteAllText($projectPath, $project.OuterXml, $encoding)
    try {
        $proc = Start-Process -FilePath $uv4 -WindowStyle Hidden -Wait -PassThru -WorkingDirectory $mdk `
            -ArgumentList "-r `"$projectPath`" -t `"$name`" -o `"$log`""
        if ($proc.ExitCode -gt 1 -or !(Test-Path -LiteralPath $log)) {
            throw "Keil build failed for slot $Slot. See $log"
        }
        $report = Get-Content -LiteralPath $log -Encoding utf8 -Raw
        if ($report -notmatch '(?m) - 0 Error\(s\), \d+ Warning\(s\)\.') {
            throw "Keil did not report a successful build for slot $Slot. See $log"
        }
        $map = Get-Content -LiteralPath (Join-Path $dir "$name.map") -Encoding utf8 -Raw
        $expectedRegion = 'Load Region LR_IROM1 \(Base: 0x{0:x8}, Size: 0x[0-9a-f]+, Max: 0x00060000' -f $Base
        if ($map -notmatch $expectedRegion) { throw "Unexpected linker region for slot $Slot." }
        $image = Join-Path $dir "$name.bin"
        Invoke-Tool $fromelf @('--bin', '--output', $image, (Join-Path $dir "$name.axf"))
        Test-Image $image $Base 0x60000 0x188
    } finally {
        Remove-Item -LiteralPath $projectPath
    }
}

function Add-HexRecord {
    param(
        [Text.StringBuilder]$Output,
        [int]$Address,
        [byte]$Type,
        [byte[]]$Data
    )
    $sum = $Data.Length + ($Address -shr 8) + ($Address -band 0xFF) + $Type
    [void]$Output.Append( ('{0}{1:X2}{2:X4}{3:X2}' -f ':', $Data.Length, $Address, $Type) )
    foreach ($value in $Data) {
        $sum += $value
        [void]$Output.Append($value.ToString('X2'))
    }
    [void]$Output.Append( ('{0:X2}' -f (-$sum -band 0xFF)) ).Append("`n")
}

function Add-ImageToHex {
    param([Text.StringBuilder]$Output, [string]$Image, [uint32]$Base)
    $bytes = [IO.File]::ReadAllBytes($Image)
    $previousUpper = -1
    for ($offset = 0; $offset -lt $bytes.Length; $offset += $count) {
        $address = $Base + $offset
        $upper = $address -shr 16
        $lower = $address -band 0xFFFF
        if ($upper -ne $previousUpper) {
            Add-HexRecord $Output 0 4 @([byte]($upper -shr 8), [byte]($upper -band 0xFF))
            $previousUpper = $upper
        }
        $count = [Math]::Min(16, [Math]::Min($bytes.Length - $offset, 0x10000 - $lower))
        Add-HexRecord $Output $lower 0 $bytes[$offset..($offset + $count - 1)]
    }
}

function Build-Boot {
    param([string]$Directory, [string]$Name, [switch]$PreferSlotB,
          [uint32]$TrialImageSize, [uint32]$TrialImageCrc, [switch]$RemoteCandidate)

    New-Item -ItemType Directory -Path $Directory -Force | Out-Null
    $obj = Join-Path $Directory 'boot.o'
    $elf = Join-Path $Directory "$Name.axf"
    $binary = Join-Path $Directory "$Name.bin"
    $cmsis = Join-Path $root 'Drivers/CMSIS'
    $defines = @()
    if ($PreferSlotB) { $defines += '-DGATEWAY_BOOT_SLOT_B_TEST' }
    if ($DualSlot) { $defines += '-DGATEWAY_BOOT_AB' }
    if ($RemoteCandidate) { $defines += '-DGATEWAY_BOOT_REMOTE_TRIAL' }
    if ($TrialImageSize) {
        $defines += @('-DGATEWAY_BOOT_TRIAL', ('-DGATEWAY_TRIAL_IMAGE_SIZE={0}U' -f $TrialImageSize),
            ('-DGATEWAY_TRIAL_IMAGE_CRC=0x{0:X8}U' -f $TrialImageCrc))
    }
    Invoke-Tool (Join-Path $bin 'armclang.exe') (@(
        '--target=arm-arm-none-eabi', '-mcpu=cortex-m4', '-mthumb', '-Oz',
        '-ffreestanding', '-Wall', '-Wextra', '-Werror',
        '-I', (Join-Path $cmsis 'Include'),
        '-I', (Join-Path $cmsis 'Device/ST/STM32F4xx/Include'),
        '-c', (Join-Path $PSScriptRoot 'boot.c'), '-o', $obj
    ) + $defines)
    Invoke-Tool (Join-Path $bin 'armlink.exe') @(
        '--scatter', (Join-Path $PSScriptRoot 'boot.sct'), '--entry=boot_reset',
        '--keep=boot.o(BOOT_VECTORS)', '--no_scanlib', '--output', $elf, $obj
    )
    Invoke-Tool $fromelf @('--bin', '--output', $binary, $elf)
    Test-Image $binary 0x08000000 0x4000 0x40
    Invoke-Tool $fromelf @('--i32', '--output', (Join-Path $Directory "$Name.hex"), $elf)
}

if ($DualSlot) {
    if ($Version -eq 0 -or !$SigningKeyPath) { throw 'Specify a positive -Version and -SigningKeyPath.' }
    $key = (Resolve-Path -LiteralPath $SigningKeyPath).Path
    New-Item -ItemType Directory -Path $buildRoot -Force | Out-Null
    $files = @{
        pub = Join-Path $buildRoot 'signing-public.der'
        manifest = Join-Path $buildRoot 'manifest.tmp'
        signature = Join-Path $buildRoot 'signature.tmp'
    }
    try {
        Invoke-Tool 'openssl' @('pkey', '-in', $key, '-pubout', '-outform', 'DER', '-out', $files.pub)
        $der = [IO.File]::ReadAllBytes($files.pub)
        if ($der.Length -ne 44 -or [Convert]::ToHexString($der, 0, 12) -ne '302A300506032B6570032100') {
            throw 'An Ed25519 signing key is required.'
        }
        $public = ($der[12..43] | ForEach-Object { '0x{0:x2}' -f $_ }) -join ', '
        [IO.File]::WriteAllText((Join-Path $buildRoot 'ota_public_key.h'),
            ("#include <stdint.h>`nstatic const uint8_t ota_public_key[32] = { $public };`n"), $encoding)

        foreach ($slot in @('A', 'B')) {
            $base = if ($slot -eq 'A') { [uint32]0x08020000 } else { [uint32]0x08080000 }
            Build-Slot $slot $base
            $path = Join-Path $buildRoot "$slot/gateway-slot-$slot.bin"
            $image = [IO.File]::ReadAllBytes($path)
            if ($image.Length % 4) { throw "Slot $slot image is not word-aligned." }
            $manifest = [byte[]]([Text.Encoding]::ASCII.GetBytes("F407GW-OTA-SIG1`0") +
                [BitConverter]::GetBytes($base) + [BitConverter]::GetBytes([uint32]$image.Length) +
                [BitConverter]::GetBytes($Version) + [Security.Cryptography.SHA512]::HashData($image))
            [IO.File]::WriteAllBytes($files.manifest, $manifest)
            Invoke-Tool 'openssl' @('pkeyutl', '-sign', '-rawin', '-inkey', $key,
                '-in', $files.manifest, '-out', $files.signature)
            Invoke-Tool 'openssl' @('pkeyutl', '-verify', '-rawin', '-pubin', '-keyform', 'DER',
                '-inkey', $files.pub, '-in', $files.manifest, '-sigfile', $files.signature)
            $package = Join-Path $buildRoot "gateway-ota-$slot.pkg"
            [IO.File]::WriteAllBytes($package, [byte[]]($manifest + [IO.File]::ReadAllBytes($files.signature) + $image))
            Write-Output $package

            $crcText = & python -c 'import pathlib,sys,zlib; print(zlib.crc32(pathlib.Path(sys.argv[1]).read_bytes()))' $path
            if ($LASTEXITCODE -ne 0 -or $crcText -notmatch '^\d+$') { throw "Slot $slot CRC failed." }
            $record = [byte[]]([BitConverter]::GetBytes([uint32]0x324C5254) +
                [BitConverter]::GetBytes([uint32]$crcText) + [BitConverter]::GetBytes([uint32]$image.Length) +
                [BitConverter]::GetBytes(0xFFFFA55Au) + [BitConverter]::GetBytes($Version))
            [IO.File]::WriteAllBytes((Join-Path $buildRoot "$slot/gateway-confirmed-$slot.bin"), $record)
        }
        Build-Boot (Join-Path $buildRoot 'boot') 'gateway-boot-ab'
        $packages = @('A', 'B') | ForEach-Object { Join-Path $buildRoot "gateway-ota-$_.pkg" }
        if ($RestoredFrom) {
            $releaseInfo = Join-Path $buildRoot 'release.json'
            $metadata = @{ restored_from = $RestoredFrom } | ConvertTo-Json -Compress
            [IO.File]::WriteAllText($releaseInfo, "$metadata`n", $encoding)
            $packages += $releaseInfo
        }
        $archive = Join-Path $buildRoot 'gateway-ota-release.zip'
        Compress-Archive -LiteralPath $packages -DestinationPath $archive -Force
        Write-Output $archive
        $releaseDirectory = Join-Path $mdk 'build/ota-releases'
        New-Item -ItemType Directory -Path $releaseDirectory -Force | Out-Null
        $webArchive = Join-Path $releaseDirectory "gateway-ota-v$Version.zip"
        Copy-Item -LiteralPath $archive -Destination $webArchive
        Write-Output $webArchive
        if ($env:GATEWAY_OTA_UPLOAD_URL) {
            & (Join-Path $PSScriptRoot 'register_release.ps1') -Archive $archive
        }
    } finally {
        foreach ($path in @($files.manifest, $files.signature)) {
            if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path }
        }
    }
    return
}

if ($SoftI2cOta) {
    $reference = Join-Path $mdk 'build/ota-remote-trial'
    $manifest = Get-Content -LiteralPath (Join-Path $reference 'hashes.json') -Encoding utf8 -Raw | ConvertFrom-Json
    $candidate = Join-Path $reference 'gateway-ota-remote-B.bin'
    if ((Get-FileHash -LiteralPath $candidate).Hash -ne $manifest.release) {
        throw 'The original OTA candidate does not match its manifest.'
    }
    New-Item -ItemType Directory -Path $buildRoot -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $reference 'remote_release.h') -Destination $buildRoot
    Build-Slot 'A' 0x08020000
    Write-Output (Join-Path $buildRoot 'A/gateway-slot-A.bin')
    return
}

if ($SoftI2cProbe) {
    Build-Slot 'A' 0x08020000
    Write-Output (Join-Path $buildRoot 'A/gateway-slot-A.hex')
    return
}

if ($RemoteTrial) {
    Build-Slot 'B' 0x08080000
    $candidate = Join-Path $buildRoot 'B/gateway-slot-B.bin'
    $image = [IO.File]::ReadAllBytes($candidate)
    if ($image.Length % 4) { throw 'Slot B image must be word-aligned.' }
    $credentialHeader = Join-Path $root 'APP/dtu_telemetry_local.h'
    $match = [regex]::Match([IO.File]::ReadAllText($credentialHeader, $encoding),
        '(?m)^\s*#define\s+DTU_GATEWAY_TOKEN\s+"([A-Za-z0-9_-]{48})"\s*$')
    if (!$match.Success) { throw 'Expected the existing 48-byte local DTU credential.' }
    $credential = [Text.Encoding]::ASCII.GetBytes($match.Groups[1].Value)
    if ([Text.Encoding]::ASCII.GetString($image).Contains($match.Groups[1].Value)) {
        throw 'Slot B binary contains the local credential.'
    }
    $crcText = & python -c 'import pathlib,sys,zlib; print(zlib.crc32(pathlib.Path(sys.argv[1]).read_bytes()))' $candidate
    if ($LASTEXITCODE -ne 0 -or $crcText -notmatch '^\d+$') { throw 'Slot B CRC failed.' }
    $crc = [uint32]$crcText
    & (Join-Path $PSScriptRoot 'prepare_remote_release.ps1') -ImagePath $candidate `
        -OutputDirectory $buildRoot -Crc $crc
    Build-Slot 'A' 0x08020000
    Build-Boot (Join-Path $buildRoot 'boot') 'gateway-boot-remote' -RemoteCandidate `
        -TrialImageSize $image.Length -TrialImageCrc $crc

    $credentialPath = Join-Path $buildRoot 'gateway-dtu-credential-local.bin'
    [IO.File]::WriteAllBytes($credentialPath, $credential)
    $releasePath = Join-Path $buildRoot 'gateway-ota-remote-B.bin'
    [IO.File]::WriteAllBytes($releasePath, $image)
    [IO.File]::WriteAllText((Join-Path $buildRoot 'hashes.json'),
        ([ordered]@{boot = (Get-FileHash -LiteralPath (Join-Path $buildRoot 'boot/gateway-boot-remote.bin')).Hash;
                    source = (Get-FileHash -LiteralPath (Join-Path $buildRoot 'A/gateway-slot-A.bin')).Hash;
                    credential = (Get-FileHash -LiteralPath $credentialPath).Hash;
                    release = (Get-FileHash -LiteralPath $releasePath).Hash} | ConvertTo-Json), $encoding)
    Write-Output $releasePath
    return
}

if ($TrialProbe) {
    Build-Slot 'A' 0x08020000
    $app = Join-Path $buildRoot 'A/gateway-slot-A.bin'
    $imageSize = (Get-Item -LiteralPath $app).Length
    $crcText = & python -c 'import pathlib,sys,zlib; print(zlib.crc32(pathlib.Path(sys.argv[1]).read_bytes()))' $app
    if ($LASTEXITCODE -ne 0 -or $crcText -notmatch '^\d+$') { throw 'Trial image CRC failed.' }
    $crc = [uint32]$crcText
    $bootDir = Join-Path $buildRoot 'boot'
    Build-Boot $bootDir 'gateway-boot-trial' -TrialImageSize $imageSize -TrialImageCrc $crc

    # The last four bytes remain erased until the device records the attempt and confirmation.
    $request = [byte[]]([BitConverter]::GetBytes([uint32]0x314C5254) +
        [BitConverter]::GetBytes($crc) + [BitConverter]::GetBytes([uint32]$imageSize))
    $recordHex = [Text.StringBuilder]::new()
    Add-HexRecord $recordHex 0 4 @([byte]0x08, [byte]0x0E)
    Add-HexRecord $recordHex 0 0 $request
    Add-HexRecord $recordHex 0 1 @()
    $armPath = Join-Path $buildRoot 'gateway-arm-trial.hex'
    [IO.File]::WriteAllText($armPath, $recordHex.ToString(), $encoding)
    $hashes = [ordered]@{}
    foreach ($relative in @('A/gateway-slot-A.hex', 'A/gateway-slot-A.bin',
            'boot/gateway-boot-trial.hex', 'boot/gateway-boot-trial.bin', 'gateway-arm-trial.hex')) {
        $path = Join-Path $buildRoot $relative
        $hashes[$relative] = (Get-FileHash -LiteralPath $path).Hash
        Write-Output $path
    }
    [IO.File]::WriteAllText((Join-Path $buildRoot 'hashes.json'), ($hashes | ConvertTo-Json), $encoding)
    return
}

if ($SignatureProbe) {
    New-Item -ItemType Directory -Path $buildRoot -Force | Out-Null
    & (Join-Path $PSScriptRoot 'prepare_signature_probe.ps1') -OutputDirectory $buildRoot
    Build-Slot 'B' 0x08080000
    Write-Output (Join-Path $buildRoot 'B/gateway-slot-B.hex')
    return
}

if ($WriteProbe) {
    Build-Slot 'B' 0x08080000
    Write-Output (Join-Path $buildRoot 'B/gateway-slot-B.hex')
    return
}

if ($DownloadProbe) {
    Build-Slot 'A' 0x08020000
    Build-Slot 'B' 0x08080000
    $image = Join-Path $buildRoot 'gateway-ota-download-A.bin'
    [IO.File]::Copy((Join-Path $buildRoot 'A/gateway-slot-A.bin'), $image, $true)
    Write-Output $image
    Write-Output (Join-Path $buildRoot 'B/gateway-slot-B.hex')
    return
}

if ($BootSlotBTest) {
    Build-Boot (Join-Path $buildRoot 'recover-A') 'gateway-boot-recover-A'
    Build-Boot (Join-Path $buildRoot 'boot') 'gateway-boot-prefer-B-test' -PreferSlotB
    Build-Slot 'B' 0x08080000
    Write-Output (Join-Path $buildRoot 'B/gateway-slot-B.hex')
    Write-Output (Join-Path $buildRoot 'boot/gateway-boot-prefer-B-test.hex')
    Write-Output (Join-Path $buildRoot 'recover-A/gateway-boot-recover-A.hex')
    return
}

$bootDir = Join-Path $buildRoot 'boot'
Build-Boot $bootDir 'gateway-boot'
$binary = Join-Path $bootDir 'gateway-boot.bin'
Build-Slot 'A' 0x08020000
if (!$TransportProbe -and !$FlashProbe) {
    Build-Slot 'B' 0x08080000
}

$factory = [Text.StringBuilder]::new()
Add-ImageToHex $factory $binary 0x08000000
Add-ImageToHex $factory (Join-Path $buildRoot 'A/gateway-slot-A.bin') 0x08020000
Add-HexRecord $factory 0 1 @()
$factoryPath = Join-Path $buildRoot 'gateway-boot-slot-A.hex'
[IO.File]::WriteAllText($factoryPath, $factory.ToString(), $encoding)
Write-Output $factoryPath
