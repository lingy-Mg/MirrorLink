param([Parameter(Mandatory = $true)][string]$Package)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\scripts\Release.Common.ps1')
$qaParent = Join-Path $script:ProjectRoot 'artifacts\tests'
$qa = Join-Path $qaParent ('packaging-' + [guid]::NewGuid().ToString('N'))
$sample = Join-Path $qa 'sample'
$passed = 0
function Pass([string]$Name) { $script:passed++; Write-Host "PASS $Name" }
function MustFail([string]$ScenarioName, [scriptblock]$Action, [string]$Reason) {
    $failed = $false
    try { & $Action | Out-Null } catch { if ($_.Exception.Message -notmatch $Reason) { throw }; $failed = $true }
    if (!$failed) { throw "Expected failure: $ScenarioName" }
    Pass $ScenarioName
}
function Reset-Sample {
    if (Test-Path -LiteralPath $sample) { Remove-OwnedDirectory $sample $qa }
    New-Item -ItemType Directory -Path $sample -Force | Out-Null
    Get-ChildItem -LiteralPath $Package -Force | Copy-Item -Destination $sample -Recurse
}
try {
    New-Item -ItemType Directory -Path $qa -Force | Out-Null
    $null = Test-ReleasePackage $Package
    Pass 'valid package, binary version and every SHA256'
    Reset-Sample
    Set-Content (Join-Path $sample 'test-results.txt') 'private diagnostics'
    Write-PackageHashes $sample
    MustFail 'extra diagnostic file rejected even with matching hashes' { Test-ReleasePackage $sample } 'file list mismatch'
    Reset-Sample
    Remove-Item -LiteralPath (Join-Path $sample 'tools\adb.exe')
    Write-PackageHashes $sample
    MustFail 'missing runtime file rejected' { Test-ReleasePackage $sample } 'file list mismatch'
    Reset-Sample
    Add-Content -LiteralPath (Join-Path $sample 'README.md') 'tampered'
    MustFail 'modified file rejected' { Test-ReleasePackage $sample } 'SHA256 mismatch'
    Reset-Sample
    $sums = Join-Path $sample 'SHA256SUMS.txt'
    Add-Content -LiteralPath $sums ((('0' * 64) + '  ../outside.txt'))
    MustFail 'manifest traversal rejected' { Test-ReleasePackage $sample } 'Unsafe or duplicate'
    Reset-Sample
    $sums = Join-Path $sample 'SHA256SUMS.txt'
    Add-Content -LiteralPath $sums (Get-Content -LiteralPath $sums -First 1)
    MustFail 'duplicate manifest member rejected' { Test-ReleasePackage $sample } 'Unsafe or duplicate'
    Reset-Sample
    $metadata = Join-Path $sample 'release.json'
    $data = Get-Content -LiteralPath $metadata -Raw | ConvertFrom-Json
    $data.version = '0.0.0'
    $data | ConvertTo-Json | Set-Content -LiteralPath $metadata
    Write-PackageHashes $sample
    MustFail 'release version mismatch rejected' { Test-ReleasePackage $sample } 'metadata/version mismatch'
    Reset-Sample
    $name = "MirrorLink-$(Get-ReleaseVersion)-win64"
    $zip1, $zip2 = (Join-Path $qa 'first.zip'), (Join-Path $qa 'second.zip')
    New-ReleaseArchive $sample $zip1 $name
    New-ReleaseArchive $sample $zip2 $name
    Test-ReleaseArchive $zip1 $sample $name
    if ((Get-FileHash $zip1).Hash -ne (Get-FileHash $zip2).Hash) { throw 'Identical inputs produced different archives.' }
    Pass 'ZIP contents verified and repeated packaging is byte-identical'
    $zip = [IO.Compression.ZipFile]::Open($zip1, [IO.Compression.ZipArchiveMode]::Update)
    try { $null = $zip.CreateEntry('../private.txt') } finally { $zip.Dispose() }
    MustFail 'extra/traversal ZIP member rejected' { Test-ReleaseArchive $zip1 $sample $name } 'Unexpected ZIP entry'
    $zip = [IO.Compression.ZipFile]::Open($zip2, [IO.Compression.ZipArchiveMode]::Update)
    try { $zip.GetEntry("$name/README.md").Delete() } finally { $zip.Dispose() }
    MustFail 'incomplete ZIP rejected' { Test-ReleaseArchive $zip2 $sample $name } 'ZIP is incomplete'
    MustFail 'source root cannot be an output' { Assert-OutputPath $script:ProjectRoot } 'source ancestor'
    MustFail 'source directory cannot be an output' { Assert-OutputPath (Join-Path $script:ProjectRoot 'src\output') } 'inside artifacts'
    MustFail 'drive root cannot be an output' { Assert-OutputPath ([IO.Path]::GetPathRoot($qa)) } 'root or source ancestor'
    MustFail 'overlapping outputs rejected' { Assert-SeparatePaths @($qa, $sample) } 'must be separate'
    $gitRoot = Join-Path $qa 'git-ignore'
    New-Item -ItemType Directory -Path $gitRoot -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $script:ProjectRoot '.gitignore') -Destination $gitRoot
    & git -c core.fsmonitor=false -C $gitRoot init -q
    if ($LASTEXITCODE) { throw 'Cannot initialize isolated ignore-rule fixture.' }
    & git -C $gitRoot config core.fsmonitor false
    $excluded = @('artifacts/packages/a/MirrorLink.exe', 'dist-9.9/a.txt', '发布版/a.txt', '.work/screenshot.png', 'src/obj/a.json', 'old.zip', 'test-results.txt', '.env.local', 'devices.dat', 'adbkey', 'private.pfx')
    foreach ($path in $excluded) {
        $null = & git -C $gitRoot check-ignore --no-index -- $path
        if ($LASTEXITCODE -ne 0) { throw "Generated/private file is not ignored: $path" }
    }
    foreach ($path in 'assets/mirrorlink-packages.dex', 'src/MirrorLink.ico', 'src/Version.h', 'src/MirrorLink.packages.lock.json', 'licenses/LICENSE.txt', 'third_party/libwebp/src/dec/webp_dec.c', '.github/workflows/ci.yml') {
        $null = & git -C $gitRoot check-ignore --no-index -- $path
        if ($LASTEXITCODE -ne 1) { throw "Required source asset is ignored: $path" }
    }
    Pass 'Git ignores generated/private files and preserves required binary source assets'
    Copy-Item -LiteralPath (Join-Path $script:ProjectRoot '.gitattributes') -Destination $gitRoot
    New-Item -ItemType Directory -Path (Join-Path $gitRoot 'artifacts'), (Join-Path $gitRoot 'src') -Force | Out-Null
    Set-Content -LiteralPath (Join-Path $gitRoot 'src\source.cpp') '// source fixture'
    Set-Content -LiteralPath (Join-Path $gitRoot 'artifacts\private.txt') 'generated fixture'
    & git -C $gitRoot add -f -- .gitattributes src/source.cpp artifacts/private.txt
    if ($LASTEXITCODE) { throw 'Cannot prepare source archive fixture.' }
    $tree = & git -C $gitRoot write-tree
    if ($LASTEXITCODE) { throw 'Cannot write source archive fixture tree.' }
    $sourceZip = Join-Path $qa 'source.zip'
    & git -C $gitRoot archive --format=zip "--output=$sourceZip" $tree
    if ($LASTEXITCODE) { throw 'Cannot export source fixture.' }
    $export = [IO.Compression.ZipFile]::OpenRead($sourceZip)
    try {
        if ('src/source.cpp' -notin $export.Entries.FullName -or @($export.Entries | Where-Object FullName -like 'artifacts/*').Count) { throw 'Source export included generated artifacts or omitted source.' }
    } finally { $export.Dispose() }
    Pass 'git archive excludes generated files even when forcibly tracked'
    Write-Host "ALL $passed PACKAGING SCENARIOS PASSED"
} finally {
    if (Test-Path -LiteralPath $qa) { Remove-OwnedDirectory $qa $qaParent }
}
