[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateRange(1, 4294967295)][uint32]$Version,
    [Parameter(Mandatory)][string]$Server,
    [Parameter(Mandatory)][string]$IdentityFile
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'PowerShell 7 is required.' }
[Console]::OutputEncoding = $OutputEncoding = [Text.UTF8Encoding]::new($false)

$root = Split-Path -Parent $PSScriptRoot
$package = Join-Path $root "MDK-ARM/build/ota-dual-v$Version/gateway-ota-release.zip"
$checksum = (Get-FileHash -LiteralPath $package -Algorithm SHA256).Hash.ToLowerInvariant()
$options = @('-o', 'BatchMode=yes', '-o', 'IdentitiesOnly=yes', '-o', 'StrictHostKeyChecking=yes',
    '-o', 'ConnectTimeout=10', '-i', $IdentityFile)
$release = '/opt/gateway-telemetry/gateway-ota-release.zip'
$incoming = "$release.v$Version.$([guid]::NewGuid().ToString('N')).incoming"

& scp @options -- $package "${Server}:$incoming"
$command = @'
set -eu
incoming='{0}'
release='{1}'
trap 'rm -f -- "$incoming"' EXIT
printf '%s  %s\n' '{2}' "$incoming" | sha256sum -c -
chmod 644 "$incoming"
mv -f -- "$incoming" "$release"
date -Is
'@ -f $incoming, $release, $checksum
& ssh @options -- $Server $command
Write-Output "Published OTA v$Version."
