$script:ProjectRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..')).TrimEnd('\', '/')

function Get-DeploymentDirectory {
    $fallback = Join-Path $script:ProjectRoot 'artifacts\install'
    if (!(Test-Path -LiteralPath (Join-Path $script:ProjectRoot '.git'))) { return $fallback }
    # A maintainer's installation belongs to this checkout, never to a clone or source ZIP.
    $target = git -C $script:ProjectRoot config --local --default $fallback --get mirrorlink.deployDirectory
    if ($LASTEXITCODE -or !$target -or ![IO.Path]::IsPathFullyQualified($target)) {
        throw 'Cannot read an absolute mirrorlink.deployDirectory from local Git configuration.'
    }
    return Resolve-FullPath $target
}

function Get-ReleaseVersion {
    $header = Get-Content -LiteralPath (Join-Path $script:ProjectRoot 'src\Version.h') -Raw
    $parts = foreach ($part in 'MAJOR', 'MINOR', 'PATCH') {
        if ($header -notmatch "(?m)^#define MIRRORLINK_VERSION_$part (0|[1-9][0-9]*)\s*$") { throw "Invalid version component: $part" }
        $Matches[1]
    }
    return $parts -join '.'
}

function Get-ReleaseConfig {
    $config = Get-Content -LiteralPath (Join-Path $script:ProjectRoot 'packaging\release.json') -Raw | ConvertFrom-Json
    foreach ($group in @(@{ files = $config.binaries }, @{ files = $config.documents }, @{ files = $config.licenses }, @{ files = $config.scrcpy.files })) {
        $seen = @{}
        foreach ($file in $group.files) {
            if ($file -notmatch '^[A-Za-z0-9_.-]+$' -or $file -in '.', '..' -or $seen.ContainsKey($file)) { throw "Unsafe or duplicate release file: $file" }
            $seen[$file] = $true
        }
    }
    if ($config.schemaVersion -ne 1 -or $config.product -ne 'MirrorLink' -or $config.architecture -ne 'win64' -or $config.scrcpy.sha256 -notmatch '^[a-f0-9]{64}$') { throw 'Invalid release configuration.' }
    return $config
}

function Resolve-FullPath([string]$Path) {
    return [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)).TrimEnd('\', '/')
}

function Test-PathWithin([string]$Path, [string]$Parent) {
    return $Path.Equals($Parent, [StringComparison]::OrdinalIgnoreCase) -or $Path.StartsWith($Parent + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)
}

function Assert-NoLinks([string]$Path, [switch]$AncestorsOnly) {
    $cursor = Resolve-FullPath $Path
    while ($cursor) {
        if ((Test-Path -LiteralPath $cursor) -and ((Get-Item -LiteralPath $cursor -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Directory links are not supported: $cursor"
        }
        $cursor = [IO.Path]::GetDirectoryName($cursor)
    }
    if (!$AncestorsOnly -and (Test-Path -LiteralPath $Path -PathType Container)) {
        $links = @(Get-ChildItem -LiteralPath $Path -Recurse -Force -Attributes ReparsePoint)
        if ($links.Count) { throw "Package/output contains a link: $($links[0].FullName)" }
    }
}

function Assert-OutputPath([string]$Path) {
    $full = Resolve-FullPath $Path
    if (!$full -or $full -eq [IO.Path]::GetPathRoot($full).TrimEnd('\', '/') -or (Test-PathWithin $script:ProjectRoot $full)) {
        throw "Output cannot be a root or source ancestor: $full"
    }
    if ((Test-PathWithin $full $script:ProjectRoot) -and !(Test-PathWithin $full (Join-Path $script:ProjectRoot 'artifacts'))) {
        throw "Project outputs must be inside artifacts: $full"
    }
    Assert-NoLinks $full
}

function Assert-SeparatePaths([string[]]$Paths) {
    for ($i = 0; $i -lt $Paths.Count; $i++) {
        for ($j = $i + 1; $j -lt $Paths.Count; $j++) {
            if ((Test-PathWithin $Paths[$i] $Paths[$j]) -or (Test-PathWithin $Paths[$j] $Paths[$i])) {
                throw "Output paths must be separate: $($Paths[$i]) / $($Paths[$j])"
            }
        }
    }
}

function Get-PackageFileNames {
    $config = Get-ReleaseConfig
    return @($config.binaries) + @($config.documents) + @('MirrorLink.ico', 'tools/mirrorlink-packages.dex', 'release.json', 'SHA256SUMS.txt') +
        @($config.licenses | ForEach-Object { "licenses/$_" }) + @($config.scrcpy.files | ForEach-Object { "tools/$_" })
}

function Get-TreeHashes([string]$Directory) {
    $root = Resolve-FullPath $Directory
    Assert-NoLinks $root
    return @(Get-ChildItem -LiteralPath $root -File -Force -Recurse | Sort-Object FullName | ForEach-Object {
        [pscustomobject]@{ path = $_.FullName.Substring($root.Length + 1).Replace('\', '/'); sha256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant() }
    })
}

function Write-PackageHashes([string]$Directory) {
    $lines = @(Get-TreeHashes $Directory | Where-Object path -ne 'SHA256SUMS.txt' | ForEach-Object { '{0}  {1}' -f $_.sha256, $_.path })
    [IO.File]::WriteAllLines((Join-Path $Directory 'SHA256SUMS.txt'), $lines, [Text.UTF8Encoding]::new($false))
}

function Test-ReleasePackage([string]$Directory, [string]$ExpectedVersion = (Get-ReleaseVersion)) {
    $root = Resolve-FullPath $Directory
    if (!(Test-Path -LiteralPath $root -PathType Container)) { throw "Package directory not found: $root" }
    $actual = @(Get-TreeHashes $root)
    $allowed = @(Get-PackageFileNames | Sort-Object)
    $difference = @(Compare-Object $allowed @($actual.path | Sort-Object))
    if ($difference.Count) { throw "Package file list mismatch: $($difference.InputObject -join ', ')" }
    $manifest = Get-Content -LiteralPath (Join-Path $root 'release.json') -Raw | ConvertFrom-Json
    $config = Get-ReleaseConfig
    if ($manifest.schemaVersion -ne 1 -or $manifest.product -ne 'MirrorLink' -or $manifest.architecture -ne 'win64' -or $manifest.version -ne $ExpectedVersion) {
        throw 'Package release metadata/version mismatch.'
    }
    if ($manifest.runtime -ne $config.runtime -or $manifest.scrcpy -ne $config.scrcpy.version -or $manifest.scrcpyArchiveSha256 -ne $config.scrcpy.sha256) { throw 'Package dependency metadata mismatch.' }
    $binaryVersion = (Get-Item -LiteralPath (Join-Path $root 'MirrorLink.exe')).VersionInfo.FileVersion
    if ($binaryVersion -ne $ExpectedVersion -and $binaryVersion -ne "$ExpectedVersion.0") { throw "Executable version mismatch: $binaryVersion / $ExpectedVersion" }
    $recorded = @{}
    foreach ($line in Get-Content -LiteralPath (Join-Path $root 'SHA256SUMS.txt') -Encoding utf8) {
        if ($line -notmatch '^([a-f0-9]{64})  (.+)$') { throw 'Invalid SHA256SUMS entry.' }
        $hash, $relative = $Matches[1], $Matches[2]
        if ($relative -notin $allowed -or $relative -eq 'SHA256SUMS.txt' -or $recorded.ContainsKey($relative)) { throw "Unsafe or duplicate manifest path: $relative" }
        $recorded[$relative] = $hash
    }
    if ($recorded.Count -ne $actual.Count - 1) { throw 'Incomplete SHA256SUMS manifest.' }
    foreach ($file in $actual | Where-Object path -ne 'SHA256SUMS.txt') {
        if ($recorded[$file.path] -ne $file.sha256) { throw "Package SHA256 mismatch: $($file.path)" }
    }
    return $actual.Count
}

function Test-ReleaseArchive([string]$Archive, [string]$Directory, [string]$PackageName) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $expected = @{}
    foreach ($file in Get-TreeHashes $Directory) { $expected["$PackageName/$($file.path)"] = $file.sha256 }
    $zip = [IO.Compression.ZipFile]::OpenRead($Archive)
    try {
        $seen = @{}
        foreach ($entry in $zip.Entries) {
            if ($entry.FullName.EndsWith('/') -or (($entry.ExternalAttributes -shr 16) -band 0xf000) -eq 0xa000) { throw "Unexpected ZIP directory/link: $($entry.FullName)" }
            if (!$expected.ContainsKey($entry.FullName) -or $seen.ContainsKey($entry.FullName)) { throw "Unexpected ZIP entry: $($entry.FullName)" }
            $stream = $entry.Open()
            $sha = [Security.Cryptography.SHA256]::Create()
            try { $hash = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '').ToLowerInvariant() }
            finally { $sha.Dispose(); $stream.Dispose() }
            if ($hash -ne $expected[$entry.FullName]) { throw "ZIP SHA256 mismatch: $($entry.FullName)" }
            $seen[$entry.FullName] = $true
        }
        if ($seen.Count -ne $expected.Count) { throw 'ZIP is incomplete.' }
    } finally { $zip.Dispose() }
}

function New-ReleaseArchive([string]$Directory, [string]$Archive, [string]$PackageName) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::Open($Archive, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($file in Get-TreeHashes $Directory) {
            $entry = $zip.CreateEntry("$PackageName/$($file.path)", [IO.Compression.CompressionLevel]::Optimal)
            # Stable timestamps keep repeated packaging of identical files byte-identical.
            $entry.LastWriteTime = [DateTimeOffset]::new(2000, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
            $inputStream = [IO.File]::OpenRead((Join-Path $Directory $file.path))
            $outputStream = $entry.Open()
            try { $inputStream.CopyTo($outputStream) } finally { $inputStream.Dispose(); $outputStream.Dispose() }
        }
    } finally { $zip.Dispose() }
}

function Remove-OwnedDirectory([string]$Directory, [string]$AllowedParent) {
    $full, $parent = (Resolve-FullPath $Directory), (Resolve-FullPath $AllowedParent)
    if ($full -eq $parent -or !(Test-PathWithin $full $parent)) { throw "Refusing cleanup outside owned directory: $full" }
    Assert-OutputPath $full
    if (Test-Path -LiteralPath $full) {
        for ($attempt = 0; $attempt -lt 4; $attempt++) {
            try { Remove-Item -LiteralPath $full -Recurse -Force; return }
            catch {
                if (($_.Exception.GetBaseException().HResult -band 0xffff) -notin 32, 33 -or $attempt -eq 3) { throw }
                Start-Sleep -Milliseconds 300
            }
        }
    }
}
