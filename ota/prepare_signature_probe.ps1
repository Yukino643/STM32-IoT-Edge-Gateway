param([Parameter(Mandatory)][string]$OutputDirectory)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'PowerShell 7 is required.' }
[Console]::OutputEncoding = $OutputEncoding = [Text.UTF8Encoding]::new($false)
$root = Split-Path -Parent $PSScriptRoot
$imagePath = Join-Path $root 'MDK-ARM/build/ota-download-probe/gateway-ota-download-A.bin'
$image = [IO.File]::ReadAllBytes($imagePath)
$imageSha256 = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($image))
if ($imageSha256 -ne 'C24953B61479683EE5E7AC50CBE37D249AE82EB190165F278B34C355A4DAF13D') {
    throw 'The probe requires the image already staged in A.'
}

function Invoke-Checked {
    param([string]$Program, [string[]]$Arguments)
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program returned $LASTEXITCODE." }
}

function Format-ByteArray {
    param([string]$Name, [byte[]]$Bytes)
    "static const uint8_t $Name[$($Bytes.Length)] = {"
    for ($offset = 0; $offset -lt $Bytes.Length; $offset += 12) {
        $last = [Math]::Min($offset + 11, $Bytes.Length - 1)
        '    ' + (($Bytes[$offset..$last] | ForEach-Object { '0x{0:x2}' -f $_ }) -join ', ') + ','
    }
    '};'
}

$manifestStream = [IO.MemoryStream]::new()
$writer = [IO.BinaryWriter]::new($manifestStream)
try {
    $writer.Write([Text.Encoding]::ASCII.GetBytes('F407GW-OTA-SIG1'))
    $writer.Write([byte]0)
    $writer.Write([uint32]0x08020000)
    $writer.Write([uint32]$image.Length)
    $writer.Write([uint32]1)
    $writer.Write([Security.Cryptography.SHA512]::HashData($image))
    $manifest = $manifestStream.ToArray()
} finally {
    $writer.Dispose()
}

$scratch = New-Item -ItemType Directory -Path (Join-Path $env:TEMP ('f407-ota-sig-' + [guid]::NewGuid().ToString('N')))
$workspace = $scratch.FullName
$key = Join-Path $workspace 'ephemeral-test.pem'
$pub = Join-Path $workspace 'public.der'
$manifestPath = Join-Path $workspace 'manifest.bin'
$signed = Join-Path $workspace 'signature.bin'
$hostTest = Join-Path $workspace 'test_signature.exe'
try {
    [IO.File]::WriteAllBytes($manifestPath, $manifest)
    Invoke-Checked 'openssl' @('genpkey', '-algorithm', 'ED25519', '-out', $key)
    Invoke-Checked 'openssl' @('pkey', '-in', $key, '-pubout', '-outform', 'DER', '-out', $pub)
    Invoke-Checked 'openssl' @('pkeyutl', '-sign', '-rawin', '-inkey', $key, '-in', $manifestPath, '-out', $signed)
    Remove-Item -LiteralPath $key
    Invoke-Checked 'openssl' @('pkeyutl', '-verify', '-rawin', '-pubin', '-keyform', 'DER',
        '-inkey', $pub, '-in', $manifestPath, '-sigfile', $signed)
    $der = [IO.File]::ReadAllBytes($pub)
    $signature = [IO.File]::ReadAllBytes($signed)
    if ($der.Length -ne 44 -or [Convert]::ToHexString($der, 0, 12) -ne '302A300506032B6570032100' -or
        $signature.Length -ne 64) {
        throw 'Unexpected Ed25519 key or signature format.'
    }
    $fixture = @(
        '#ifndef OTA_SIGNATURE_FIXTURE_H'
        '#define OTA_SIGNATURE_FIXTURE_H'
        '#include <stdint.h>'
        "#define OTA_FIXTURE_IMAGE_SIZE $($image.Length)U"
        '#define OTA_FIXTURE_VERSION 1U'
        Format-ByteArray 'ota_fixture_manifest' $manifest
        Format-ByteArray 'ota_fixture_signature' $signature
        Format-ByteArray 'ota_fixture_public_key' $der[12..43]
        '#endif'
    )
    $fixturePath = Join-Path $OutputDirectory 'signature_fixture.h'
    [IO.File]::WriteAllText($fixturePath, ($fixture -join [char]10) + [char]10, [Text.UTF8Encoding]::new($false))
    $vendor = Join-Path $PSScriptRoot 'vendor/monocypher'
    Invoke-Checked 'gcc' @('-std=c11', '-Wall', '-Wextra', '-Werror', '-O2',
        '-I', $PSScriptRoot, '-I', $OutputDirectory,
        (Join-Path $root 'tests/ota/test_signature.c'), (Join-Path $PSScriptRoot 'signature.c'),
        (Join-Path $vendor 'monocypher.c'), (Join-Path $vendor 'monocypher-ed25519.c'),
        '-o', $hostTest)
    Invoke-Checked $hostTest @($imagePath)
} finally {
    if (Test-Path -LiteralPath $key) { Remove-Item -LiteralPath $key }
    $scratchFiles = @($pub, $manifestPath, $signed, $hostTest)
    foreach ($file in $scratchFiles) {
        if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file }
    }
    Remove-Item -LiteralPath $workspace
}
