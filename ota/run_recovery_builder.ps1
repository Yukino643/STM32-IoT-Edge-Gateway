[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SourceRoot,
    [Parameter(Mandatory)][string]$SigningKeyPath,
    [string]$KeilRoot = 'D:\Keil_v5',
    [switch]$Once
)

$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'PowerShell 7 is required.' }
[Console]::OutputEncoding = $OutputEncoding = [Text.UTF8Encoding]::new($false)

$upload = [uri]$env:GATEWAY_OTA_UPLOAD_URL
if (!$upload.IsAbsoluteUri -or $upload.AbsolutePath -ne '/api/ota/releases' -or
    ($upload.Scheme -ne 'https' -and !($upload.Scheme -eq 'http' -and $upload.IsLoopback))) {
    throw 'Set GATEWAY_OTA_UPLOAD_URL to the release API over HTTPS or HTTP loopback.'
}
$token = $env:GATEWAY_OTA_ADMIN_TOKEN
if (!$token -and $env:GATEWAY_OTA_ADMIN_TOKEN_FILE) {
    $token = Import-Clixml -LiteralPath $env:GATEWAY_OTA_ADMIN_TOKEN_FILE |
        ConvertFrom-SecureString -AsPlainText
}
if (!$token) { throw 'Set GATEWAY_OTA_ADMIN_TOKEN or GATEWAY_OTA_ADMIN_TOKEN_FILE.' }
$headers = @{ Authorization = "Bearer $token" }
$key = (Resolve-Path -LiteralPath $SigningKeyPath).Path
$releaseDir = Join-Path (Split-Path -Parent $PSScriptRoot) 'MDK-ARM/build/ota-releases'
New-Item -ItemType Directory -Path $releaseDir -Force | Out-Null

function Send-RecoveryResult($id, $archive) {
    $argsForResult = if ($archive) {
        @{ ContentType = 'application/zip'; InFile = $archive }
    } else {
        @{ Body = '' }
    }
    $result = Invoke-RestMethod -Uri ([uri]::new($upload, "recovery-result?id=$id")) -Method Post `
        -Headers $headers -MaximumRedirection 0 -TimeoutSec 30 @argsForResult
    if ($result.ok -ne $true) { throw 'The server did not accept the recovery result.' }
}

do {
    $request = $null
    try {
        $sources = @{}
        foreach ($directory in Get-ChildItem -LiteralPath $SourceRoot -Directory) {
            if ($directory.Name -match '^v([1-9][0-9]{0,8})$' -and
                (Test-Path -LiteralPath (Join-Path $directory.FullName 'ota/build_flash_boot.ps1'))) {
                $sources[[int]$Matches[1]] = $directory.FullName
            }
        }
        $localMax = 0
        foreach ($package in Get-ChildItem -LiteralPath $releaseDir -File -Filter 'gateway-ota-v*.zip') {
            if ($package.Name -match '^gateway-ota-v([0-9]+)\.zip$') {
                $localMax = [Math]::Max([long]$localMax, [long]$Matches[1])
            }
        }
        $body = @{ versions = @($sources.Keys | Sort-Object); local_max = $localMax } | ConvertTo-Json -Compress
        $reply = Invoke-RestMethod -Uri ([uri]::new($upload, 'recovery-claim')) -Method Post `
            -Headers $headers -MaximumRedirection 0 -TimeoutSec 15 -ContentType 'application/json' -Body $body
        if ($reply.ok -ne $true) { throw 'The server did not accept the builder status.' }
        $request = $reply.data
        if ($request) {
            $source = $sources[[int]$request.source]
            if (!$source -or $request.version -le $request.source) { throw 'Invalid recovery assignment.' }
            & git -C $source diff --quiet HEAD --
            if ($LASTEXITCODE -ne 0) { throw "Archived source v$($request.source) has tracked changes." }
            $build = [Diagnostics.ProcessStartInfo]::new((Join-Path $PSHOME 'pwsh.exe'))
            $build.UseShellExecute = $false
            $build.CreateNoWindow = $true
            foreach ($variable in 'GATEWAY_OTA_UPLOAD_URL', 'GATEWAY_OTA_ADMIN_TOKEN', 'GATEWAY_OTA_ADMIN_TOKEN_FILE') {
                $build.Environment.Remove($variable) | Out-Null
            }
            foreach ($argument in @('-NoLogo', '-NoProfile', '-File', (Join-Path $source 'ota/build_flash_boot.ps1'),
                    '-KeilRoot', $KeilRoot, '-DualSlot', '-Version', [string]$request.version,
                    '-RestoredFrom', [string]$request.source, '-SigningKeyPath', $key)) {
                $build.ArgumentList.Add($argument)
            }
            Write-Output "Building OTA v$($request.version) from v$($request.source)."
            $process = [Diagnostics.Process]::Start($build)
            try {
                if (!$process.WaitForExit(720000)) {
                    $process.Kill($true)
                    $process.WaitForExit()
                    throw 'Recovery build timed out.'
                }
                if ($process.ExitCode -ne 0) { throw "Recovery build exited with code $($process.ExitCode)." }
            } finally { $process.Dispose() }
            $name = "gateway-ota-v$($request.version).zip"
            $archive = Join-Path $releaseDir $name
            [IO.File]::Copy((Join-Path $source "MDK-ARM/build/ota-releases/$name"), $archive, $false)
            Send-RecoveryResult $request.id $archive
            Write-Output "Dispatched OTA v$($request.version)."
        }
    } catch {
        if ($request) {
            try { Send-RecoveryResult $request.id }
            catch { Write-Warning "Could not report recovery failure: $($_.Exception.Message)" }
        }
        if ($Once) { throw }
        Write-Warning $_.Exception.Message
    }
    if (!$Once) { Start-Sleep -Seconds 5 }
} until ($Once)
