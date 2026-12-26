[CmdletBinding()]
param(
    [string]$SourceRoot,
    [string]$SigningKeyPath,
    [string]$KeilRoot = 'D:\Keil_v5',
    [string]$ConfigPath,
    [ValidateRange(0, 86400)][int]$IdleTimeoutSeconds = 0,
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
$key = if ($SigningKeyPath) { (Resolve-Path -LiteralPath $SigningKeyPath).Path }
if ($SourceRoot -and !$key) { throw 'Specify -SigningKeyPath for archived recovery builds.' }
$definitions = if ($ConfigPath) {
    Get-Content -LiteralPath $ConfigPath -Raw -Encoding utf8 | ConvertFrom-Json -AsHashtable
} else {
    @{ Default = @{ project_root = (Split-Path -Parent $PSScriptRoot) } }
}
if ($definitions -isnot [Collections.IDictionary] -or $definitions.Count -notin (1..8)) {
    throw 'Configure one to eight named projects.'
}

function Get-ProjectFingerprint([string]$root) {
    $files = 'ota/build_flash_boot.ps1', 'MDK-ARM/F407ZGT6_example.uvprojx'
    ($files | ForEach-Object { (Get-FileHash -LiteralPath (Join-Path $root $_) -Algorithm SHA256).Hash }) -join ':'
}

function Write-BuilderConfig($profiles) {
    $path = [IO.Path]::GetFullPath($ConfigPath)
    $temporary = "$path.new"
    $json = $profiles | ConvertTo-Json -Depth 5
    [IO.File]::WriteAllText($temporary, "$json`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::Move($temporary, $path, $true)
}

function Get-LocalDirectory([string]$path) {
    if ($path -notmatch '^[A-Za-z]:[\\/][^:*?"<>|]*$' -or $path -match '[\p{Cc}]') {
        throw 'Expected an absolute local drive path.'
    }
    $full = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($path))
    if ([IO.DriveInfo]::new([IO.Path]::GetPathRoot($full)).DriveType -notin ('Fixed', 'Removable')) {
        throw 'Expected a local disk.'
    }
    $full
}

$projects = [ordered]@{}
$fingerprintsChanged = $false
foreach ($entry in $definitions.GetEnumerator()) {
    $config = $entry.Value
    if ($entry.Key -notmatch '^[^\p{C}]{1,40}$' -or $projects.Contains($entry.Key) -or
        $config -isnot [Collections.IDictionary] -or ![IO.Path]::IsPathFullyQualified([string]$config.project_root)) {
        throw "Invalid project configuration: $($entry.Key)"
    }
    $root = Get-LocalDirectory $config.project_root
    $script = Join-Path $root 'ota/build_flash_boot.ps1'
    if ($ConfigPath -and (Test-Path -LiteralPath $script -PathType Leaf)) {
        $fingerprint = Get-ProjectFingerprint $root
        if ($config.fingerprint -ne $fingerprint) {
            $config.fingerprint = $fingerprint
            $fingerprintsChanged = $true
        }
    } elseif (!$config.fingerprint -and !(Test-Path -LiteralPath $script -PathType Leaf)) {
        throw "Missing build script: $script"
    }
    $nativeOutput = Join-Path $root 'MDK-ARM/build/ota-releases'
    $output = if ($config.output_dir) { $config.output_dir } else { $nativeOutput }
    if (![IO.Path]::IsPathFullyQualified($output)) { throw "Use an absolute output directory: $($entry.Key)" }
    $output = [IO.Path]::GetFullPath($output)
    $projectKey = if ($config.signing_key) { (Resolve-Path -LiteralPath $config.signing_key).Path } else { $key }
    if (!$projectKey) { throw "Set signing_key for $($entry.Key)." }
    $projects.Add($entry.Key, @{
        Root = $root; Script = $script; Output = $output; Key = $projectKey
        Keil = $config.keil_root ?? $KeilRoot; NativeOutput = $nativeOutput
    })
}
if ($fingerprintsChanged) { Write-BuilderConfig $definitions }
$firstProject = @($projects.get_Values())[0]

function Sync-BuilderSettings($result) {
    $profiles = @{}
    foreach ($name in $projects.get_Keys()) {
        $profiles[$name] = @{
            project_root = $projects[$name].Root
            output_dir = [string]$definitions[$name].output_dir
        }
    }
    $body = @{ profiles = $profiles; result = $result } | ConvertTo-Json -Depth 5 -Compress
    $reply = Invoke-RestMethod -Uri ([uri]::new($upload, 'settings-sync')) -Method Post `
        -Headers $headers -MaximumRedirection 0 -TimeoutSec 15 -ContentType 'application/json; charset=utf-8' -Body $body
    if ($reply.ok -ne $true) { throw 'The server did not accept builder settings.' }
    $reply.data
}

function Set-BuilderProject($update) {
    $project = $projects[[string]$update.project]
    if (!$project) { return 'project' }
    try {
        $root = Get-LocalDirectory $update.project_root
        $nativeOutput = Join-Path $root 'MDK-ARM/build/ota-releases'
        $customOutput = if ($update.output_dir) { Get-LocalDirectory $update.output_dir } else { '' }
        $output = if ($customOutput) { $customOutput } else { $nativeOutput }
        if (!(Test-Path -LiteralPath $root -PathType Container)) { return 'path' }
    } catch { return 'path' }
    if ($root -ne $project.Root) {
        try {
            if ((Get-ProjectFingerprint $root) -ne $definitions[$update.project].fingerprint) { return 'project' }
        } catch { return 'project' }
    }
    $updatedProfiles = $definitions.Clone()
    $newProfile = $definitions[$update.project].Clone()
    $newProfile.project_root = $root
    $newProfile.output_dir = $customOutput
    $updatedProfiles[$update.project] = $newProfile
    try {
        $null = [IO.Directory]::CreateDirectory($output)
        Write-BuilderConfig $updatedProfiles
    } catch {
        Write-Warning "Could not save builder settings: $($_.Exception.Message)"
        return 'write'
    }
    $definitions[$update.project] = $newProfile
    $project.Root = $root
    $project.Script = Join-Path $root 'ota/build_flash_boot.ps1'
    $project.NativeOutput = $nativeOutput
    $project.Output = $output
    return 'saved'
}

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

function Send-BuildResult($id, [bool]$success) {
    $body = @{ id = $id; success = $success } | ConvertTo-Json -Compress
    $result = Invoke-RestMethod -Uri ([uri]::new($upload, 'build-result')) -Method Post `
        -Headers $headers -MaximumRedirection 0 -TimeoutSec 30 -ContentType 'application/json' -Body $body
    if ($result.ok -ne $true) { throw 'The server did not accept the build result.' }
}

$idle = [Diagnostics.Stopwatch]::StartNew()
do {
    $request = $null
    try {
        if ($ConfigPath) {
            $update = Sync-BuilderSettings
            if ($update) {
                $idle.Restart()
                $status = Set-BuilderProject $update
                Sync-BuilderSettings @{ id = $update.id; status = $status } | Out-Null
            }
        }
        $sources = @{}
        $archives = if ($SourceRoot) { Get-ChildItem -LiteralPath $SourceRoot -Directory }
        foreach ($directory in $archives) {
            if ($directory.Name -match '^v([1-9][0-9]{0,8})$' -and
                (Test-Path -LiteralPath (Join-Path $directory.FullName 'ota/build_flash_boot.ps1'))) {
                $sources[[int]$Matches[1]] = $directory.FullName
            }
        }
        $localMax = 0
        $outputs = @($projects.get_Values() | ForEach-Object { $_.Output; $_.NativeOutput } | Sort-Object -Unique)
        foreach ($directory in $outputs) {
            if (!(Test-Path -LiteralPath $directory -PathType Container)) { continue }
            foreach ($package in Get-ChildItem -LiteralPath $directory -File -Filter 'gateway-ota-v*.zip') {
                if ($package.Name -match '^gateway-ota-v([0-9]+)\.zip$') {
                    $localMax = [Math]::Max([long]$localMax, [long]$Matches[1])
                }
            }
        }
        $options = @{ versions = @($sources.Keys | Sort-Object); local_max = $localMax; current = $true }
        if ($ConfigPath) { $options.projects = @($projects.get_Keys()) }
        $body = $options | ConvertTo-Json -Compress
        $reply = Invoke-RestMethod -Uri ([uri]::new($upload, 'recovery-claim')) -Method Post `
            -Headers $headers -MaximumRedirection 0 -TimeoutSec 15 -ContentType 'application/json; charset=utf-8' -Body $body
        if ($reply.ok -ne $true) { throw 'The server did not accept the builder status.' }
        $request = $reply.data
        if ($request) {
            $current = $request.source -eq 0
            $project = if ($current -and $request.project) { $projects[[string]$request.project] } else { $firstProject }
            $source = if ($current) { $project.Root } else { $sources[[int]$request.source] }
            $version = [uint32]$request.version
            if (!$source -or $version -le $request.source) { throw 'Invalid build assignment.' }
            $script = if ($current) { $project.Script } else { Join-Path $source 'ota/build_flash_boot.ps1' }
            $compiler = if ($current) { $project.Keil } else { $KeilRoot }
            $signingKey = if ($current) { $project.Key } else { $key }
            $arguments = @('-NoLogo', '-NoProfile', '-File', $script,
                '-KeilRoot', $compiler, '-DualSlot', '-Version', [string]$version, '-SigningKeyPath', $signingKey)
            if (!$current) {
                & git -C $source diff --quiet HEAD --
                if ($LASTEXITCODE -ne 0) { throw "Archived source v$($request.source) has tracked changes." }
                $arguments += @('-RestoredFrom', [string]$request.source)
            }
            $build = [Diagnostics.ProcessStartInfo]::new((Join-Path $PSHOME 'pwsh.exe'))
            $build.UseShellExecute = $false
            $build.CreateNoWindow = $true
            $build.WorkingDirectory = $source
            foreach ($variable in 'GATEWAY_OTA_UPLOAD_URL', 'GATEWAY_OTA_ADMIN_TOKEN', 'GATEWAY_OTA_ADMIN_TOKEN_FILE') {
                $build.Environment.Remove($variable) | Out-Null
            }
            foreach ($argument in $arguments) {
                $build.ArgumentList.Add($argument)
            }
            Write-Output "Building OTA v$version from $source."
            $process = [Diagnostics.Process]::Start($build)
            try {
                if (!$process.WaitForExit(720000)) {
                    $process.Kill($true)
                    $process.WaitForExit()
                    throw 'OTA build timed out.'
                }
                if ($process.ExitCode -ne 0) { throw "OTA build exited with code $($process.ExitCode)." }
            } finally { $process.Dispose() }
            $name = "gateway-ota-v$version.zip"
            if ($current) {
                $nativeArchive = Join-Path $project.NativeOutput $name
                $archive = Join-Path $project.Output $name
                if (!(Test-Path -LiteralPath $nativeArchive -PathType Leaf)) { throw "Missing OTA archive: $nativeArchive" }
                if ($archive -ne $nativeArchive) {
                    $null = [IO.Directory]::CreateDirectory($project.Output)
                    [IO.File]::Copy($nativeArchive, $archive, $false)
                }
                Send-BuildResult $request.id $true
                Write-Output "Saved OTA v$version to $archive"
            } else {
                $null = [IO.Directory]::CreateDirectory($firstProject.Output)
                $archive = Join-Path $firstProject.Output $name
                [IO.File]::Copy((Join-Path $source "MDK-ARM/build/ota-releases/$name"), $archive, $false)
                Send-RecoveryResult $request.id $archive
                Write-Output "Dispatched OTA v$version."
            }
        }
    } catch {
        if ($request) {
            try {
                if ($request.source -eq 0) { Send-BuildResult $request.id $false }
                else { Send-RecoveryResult $request.id }
            } catch { Write-Warning "Could not report build failure: $($_.Exception.Message)" }
        }
        if ($Once) { throw }
        Write-Warning $_.Exception.Message
    } finally {
        if ($request) { $idle.Restart() }
    }
    if ($IdleTimeoutSeconds -and $idle.Elapsed.TotalSeconds -ge $IdleTimeoutSeconds) { break }
    if (!$Once) { Start-Sleep -Seconds 5 }
} until ($Once)
