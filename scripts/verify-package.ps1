param([Parameter(Mandatory = $true)][string]$Package, [string]$Archive)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'Release.Common.ps1')
$count = Test-ReleasePackage $Package
if ($Archive) {
    Test-ReleaseArchive $Archive $Package "MirrorLink-$(Get-ReleaseVersion)-win64"
    $expected = '{0}  {1}' -f (Get-FileHash -LiteralPath $Archive).Hash.ToLowerInvariant(), [IO.Path]::GetFileName($Archive)
    if ((Get-Content -LiteralPath ($Archive + '.sha256') -Raw).Trim() -ne $expected) { throw 'Archive sidecar checksum mismatch.' }
}
Write-Host "Package verified: $count files; archive checked: $([bool]$Archive)"
