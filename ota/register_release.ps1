[CmdletBinding()]
param([Parameter(Mandatory)][string]$Archive)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'PowerShell 7 is required.' }
[Console]::OutputEncoding = $OutputEncoding = [Text.UTF8Encoding]::new($false)

$url = [uri]$env:GATEWAY_OTA_UPLOAD_URL
if (!$url.IsAbsoluteUri -or
    ($url.Scheme -ne 'https' -and !($url.Scheme -eq 'http' -and $url.IsLoopback))) {
    throw 'Set GATEWAY_OTA_UPLOAD_URL to the HTTPS release API or an HTTP loopback tunnel.'
}
$token = $env:GATEWAY_OTA_ADMIN_TOKEN
if (!$token -and $env:GATEWAY_OTA_ADMIN_TOKEN_FILE) {
    $token = Import-Clixml -LiteralPath $env:GATEWAY_OTA_ADMIN_TOKEN_FILE |
        ConvertFrom-SecureString -AsPlainText
}
if (!$token) { throw 'Set GATEWAY_OTA_ADMIN_TOKEN or GATEWAY_OTA_ADMIN_TOKEN_FILE.' }
$result = Invoke-RestMethod -Uri $url -Method Post -MaximumRedirection 0 -TimeoutSec 30 `
    -Headers @{ Authorization = "Bearer $token" } `
    -ContentType 'application/zip' -InFile (Resolve-Path -LiteralPath $Archive).Path
if ($result.ok -ne $true -or !$result.data.version) { throw 'The server did not register the release.' }
Write-Output "Registered OTA v$($result.data.version); ready for selection."
