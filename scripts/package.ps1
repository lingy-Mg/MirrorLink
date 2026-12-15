#requires -Version 7.2
[CmdletBinding()]
param(
    [string]$BuildRoot = (Join-Path $PSScriptRoot '..\artifacts\build'),
    [string]$Destination,
    [string]$ArchiveDirectory = (Join-Path $PSScriptRoot '..\artifacts\archives'),
    [string]$DeployDirectory,
    [switch]$ReplacePackage
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Release.Common.ps1')
if (!$DeployDirectory) { $DeployDirectory = Get-DeploymentDirectory }
$version, $config = (Get-ReleaseVersion), (Get-ReleaseConfig)
$name = "MirrorLink-$version-win64"
if (!$Destination) { $Destination = Join-Path $script:ProjectRoot "artifacts\packages\$name" }
$BuildRoot, $Destination, $ArchiveDirectory, $DeployDirectory = (Resolve-FullPath $BuildRoot), (Resolve-FullPath $Destination), (Resolve-FullPath $ArchiveDirectory), (Resolve-FullPath $DeployDirectory)
foreach ($path in $BuildRoot, $Destination, $ArchiveDirectory) { Assert-OutputPath $path }
Assert-SeparatePaths @($BuildRoot, $Destination, $ArchiveDirectory, $DeployDirectory)
$artifacts = Join-Path $script:ProjectRoot 'artifacts'
Assert-NoLinks $artifacts
New-Item -ItemType Directory -Path $artifacts -Force | Out-Null
$lock = $null
$stageRoot = Join-Path $artifacts ('staging\' + [guid]::NewGuid().ToString('N'))
$stage = Join-Path $stageRoot $name
try {
    $lock = [IO.File]::Open((Join-Path $artifacts '.package.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
    New-Item -ItemType Directory -Path (Join-Path $stage 'tools'), (Join-Path $stage 'licenses'), $ArchiveDirectory -Force | Out-Null
    foreach ($file in $config.binaries) { Copy-Item -LiteralPath (Join-Path $BuildRoot "bin\$file") -Destination $stage }
    foreach ($file in $config.documents + @('src\MirrorLink.ico')) { Copy-Item -LiteralPath (Join-Path $script:ProjectRoot $file) -Destination $stage }
    foreach ($file in $config.licenses) { Copy-Item -LiteralPath (Join-Path $script:ProjectRoot "licenses\$file") -Destination (Join-Path $stage 'licenses') }
    Copy-Item -LiteralPath (Join-Path $script:ProjectRoot 'assets\mirrorlink-packages.dex') -Destination (Join-Path $stage 'tools')
    $cache = Join-Path $artifacts 'cache'
    Assert-NoLinks $cache
    New-Item -ItemType Directory -Path $cache -Force | Out-Null
    $download = Join-Path $cache "$($config.scrcpy.directory).zip"
    if (!(Test-Path -LiteralPath $download)) {
        $partial = Join-Path $stageRoot 'download.partial'
        Invoke-WebRequest -Uri $config.scrcpy.url -OutFile $partial
        if ((Get-FileHash -LiteralPath $partial -Algorithm SHA256).Hash -ne $config.scrcpy.sha256) { throw 'scrcpy download SHA256 mismatch.' }
        Move-Item -LiteralPath $partial -Destination $download
    }
    if ((Get-FileHash -LiteralPath $download -Algorithm SHA256).Hash -ne $config.scrcpy.sha256) { throw "scrcpy cache SHA256 mismatch; remove this corrupt cache and retry: $download" }
    $extracted = Join-Path $stageRoot 'scrcpy'
    Expand-Archive -LiteralPath $download -DestinationPath $extracted
    foreach ($file in $config.scrcpy.files) { Copy-Item -LiteralPath (Join-Path $extracted "$($config.scrcpy.directory)\$file") -Destination (Join-Path $stage 'tools') }
    $metadata = [ordered]@{ schemaVersion = 1; product = $config.product; version = $version; architecture = $config.architecture; runtime = $config.runtime; scrcpy = $config.scrcpy.version; scrcpyArchiveSha256 = $config.scrcpy.sha256 }
    $metadata | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $stage 'release.json') -Encoding utf8
    Write-PackageHashes $stage
    $count = Test-ReleasePackage $stage
    $archive = Join-Path $ArchiveDirectory "$name.zip"
    $pendingArchive = Join-Path $stageRoot "$name.zip"
    New-ReleaseArchive $stage $pendingArchive $name
    Test-ReleaseArchive $pendingArchive $stage $name
    $packageSame = $false
    if (Test-Path -LiteralPath $Destination) {
        if (!(Test-Path -LiteralPath (Join-Path $Destination 'MirrorLink.exe')) -or !(Test-Path -LiteralPath (Join-Path $Destination 'release.json'))) { throw "Refusing to replace a directory without MirrorLink package markers: $Destination" }
        $packageSame = !(Compare-Object @(Get-TreeHashes $stage | ForEach-Object { "$($_.path) $($_.sha256)" }) @(Get-TreeHashes $Destination | ForEach-Object { "$($_.path) $($_.sha256)" }))
        if (!$packageSame -and !$ReplacePackage) { throw "Package $version already exists with different contents. Bump src/Version.h, or use -ReplacePackage to back up and replace it: $Destination" }
    }
    $archiveSame = (Test-Path -LiteralPath $archive) -and ((Get-FileHash -LiteralPath $archive).Hash -eq (Get-FileHash -LiteralPath $pendingArchive).Hash)
    if ((Test-Path -LiteralPath $archive) -and !$archiveSame -and !$ReplacePackage) { throw "Archive already exists with different contents. Bump the version or use -ReplacePackage: $archive" }
    $sidecar = $archive + '.sha256'
    $expectedSidecar = '{0}  {1}' -f (Get-FileHash -LiteralPath $pendingArchive).Hash.ToLowerInvariant(), "$name.zip"
    if ((Test-Path -LiteralPath $sidecar) -and (Get-Content -LiteralPath $sidecar -Raw).Trim() -ne $expectedSidecar -and !$ReplacePackage) { throw 'Archive checksum already exists with different contents; use -ReplacePackage.' }
    $needsBackup = ((Test-Path -LiteralPath $Destination) -and !$packageSame) -or ((Test-Path -LiteralPath $archive) -and !$archiveSame) -or ((Test-Path -LiteralPath $sidecar) -and (Get-Content -LiteralPath $sidecar -Raw).Trim() -ne $expectedSidecar)
    if ($ReplacePackage -and $needsBackup) {
        $history = Join-Path $artifacts ('history\' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
        New-Item -ItemType Directory -Path $history -Force | Out-Null
        if ((Test-Path -LiteralPath $Destination) -and !$packageSame) { Move-Item -LiteralPath $Destination -Destination (Join-Path $history $name) }
        foreach ($file in $archive, $sidecar) { if (Test-Path -LiteralPath $file) { Move-Item -LiteralPath $file -Destination $history } }
        $archiveSame = $false
        Write-Host "Previous artifacts preserved: $history"
    }
    if (!$packageSame) {
        New-Item -ItemType Directory -Path ([IO.Path]::GetDirectoryName($Destination)) -Force | Out-Null
        Move-Item -LiteralPath $stage -Destination $Destination
    }
    if (!$archiveSame) { Move-Item -LiteralPath $pendingArchive -Destination $archive }
    $expectedSidecar | Set-Content -LiteralPath $sidecar -Encoding ascii
    $null = Test-ReleasePackage $Destination
    Test-ReleaseArchive $archive $Destination $name
    & (Join-Path $script:ProjectRoot 'deploy.ps1') -Source $Destination -Destination $DeployDirectory -SkipAssociationUpdate:($env:CI -eq 'true')
    [ordered]@{ version = $version; package = $Destination; archive = $archive; checksum = $sidecar; deployedTo = $DeployDirectory; verifiedFiles = $count } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $artifacts 'latest.json') -Encoding utf8
    Write-Host "Package: $Destination"
    Write-Host "Archive: $archive"
    Write-Host "Verified: $count files and every ZIP entry; deployment completed."
} finally {
    if (Test-Path -LiteralPath $stageRoot) { Remove-OwnedDirectory $stageRoot (Join-Path $artifacts 'staging') }
    if ($lock) { $lock.Dispose() }
}
