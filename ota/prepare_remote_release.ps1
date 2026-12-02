param(
    [Parameter(Mandatory)][string]$ImagePath,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [Parameter(Mandatory)][uint32]$Crc
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'PowerShell 7 is required.' }
[Console]::OutputEncoding = $OutputEncoding = [Text.UTF8Encoding]::new($false)

function Invoke-OpenSsl([string[]]$Arguments) {
    & openssl @Arguments
    if ($LASTEXITCODE -ne 0) { throw "OpenSSL failed ($LASTEXITCODE)." }
}

function Format-Array([string]$Name, [byte[]]$Bytes) {
    "static const uint8_t $Name[$($Bytes.Length)] = {"
    for ($i = 0; $i -lt $Bytes.Length; $i += 12) {
        $last = [Math]::Min($i + 11, $Bytes.Length - 1)
        '    ' + (($Bytes[$i..$last] | ForEach-Object { '0x{0:x2}' -f $_ }) -join ', ') + ','
    }
    '};'
}

$image = [IO.File]::ReadAllBytes($ImagePath)
$manifest = [byte[]]([Text.Encoding]::ASCII.GetBytes("F407GW-OTA-SIG1`0") +
    [BitConverter]::GetBytes([uint32]0x08080000) +
    [BitConverter]::GetBytes([uint32]$image.Length) +
    [BitConverter]::GetBytes([uint32]2) +
    [Security.Cryptography.SHA512]::HashData($image))
if ($manifest.Length -ne 92 -or ![BitConverter]::IsLittleEndian) { throw 'Invalid manifest encoding.' }

$dir = New-Item -ItemType Directory -Path (Join-Path $env:TEMP ('gateway-release-' + [guid]::NewGuid().ToString('N')))
$key = Join-Path $dir.FullName 'test-key.pem'
$pub = Join-Path $dir.FullName 'public.der'
$inputPath = Join-Path $dir.FullName 'manifest.bin'
$signed = Join-Path $dir.FullName 'signature.bin'
try {
    [IO.File]::WriteAllBytes($inputPath, $manifest)
    Invoke-OpenSsl @('genpkey', '-algorithm', 'ED25519', '-out', $key)
    Invoke-OpenSsl @('pkey', '-in', $key, '-pubout', '-outform', 'DER', '-out', $pub)
    Invoke-OpenSsl @('pkeyutl', '-sign', '-rawin', '-inkey', $key, '-in', $inputPath, '-out', $signed)
    Remove-Item -LiteralPath $key
    Invoke-OpenSsl @('pkeyutl', '-verify', '-rawin', '-pubin', '-keyform', 'DER', '-inkey', $pub,
        '-in', $inputPath, '-sigfile', $signed)
    $der = [IO.File]::ReadAllBytes($pub)
    $signature = [IO.File]::ReadAllBytes($signed)
    if ($der.Length -ne 44 -or [Convert]::ToHexString($der, 0, 12) -ne '302A300506032B6570032100' -or
        $signature.Length -ne 64) { throw 'Unexpected Ed25519 data.' }
    $header = @(
        '#ifndef OTA_REMOTE_RELEASE_H'
        '#define OTA_REMOTE_RELEASE_H'
        '#include <stdint.h>'
        ('#define OTA_REMOTE_IMAGE_CRC 0x{0:x8}UL' -f $Crc)
        Format-Array 'ota_remote_manifest' ([byte[]]($manifest + $signature))
        Format-Array 'ota_remote_public_key' $der[12..43]
        '#endif'
    )
    [IO.File]::WriteAllText((Join-Path $OutputDirectory 'remote_release.h'),
        ($header -join "`n") + "`n", [Text.UTF8Encoding]::new($false))
} finally {
    foreach ($path in @($key, $pub, $inputPath, $signed)) {
        if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path }
    }
    Remove-Item -LiteralPath $dir.FullName
}
