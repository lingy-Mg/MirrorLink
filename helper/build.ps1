param(
 [string]$AndroidSdk = "$env:LOCALAPPDATA\Android\Sdk",
 [string]$JavaBin = $(if ($env:JAVA_HOME) { Join-Path $env:JAVA_HOME 'bin' } else { '' }),
 [string]$BuildRoot = (Join-Path $PSScriptRoot '..\artifacts\build\helper')
)
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '..\scripts\Release.Common.ps1')
$BuildRoot = Resolve-FullPath $BuildRoot
Assert-OutputPath $BuildRoot
if (!$JavaBin -or !(Test-Path -LiteralPath (Join-Path $JavaBin 'javac.exe'))) { throw 'Set JAVA_HOME or pass -JavaBin pointing to a JDK bin directory.' }
$classes=Join-Path $BuildRoot 'classes'
$dex=Join-Path $BuildRoot 'dex'
New-Item -ItemType Directory -Force $classes,$dex | Out-Null
$artifactRoot = Join-Path $script:ProjectRoot 'artifacts'
Assert-NoLinks $artifactRoot
New-Item -ItemType Directory -Path $artifactRoot -Force | Out-Null
$lock = [IO.File]::Open((Join-Path $artifactRoot '.build.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
try {
$android=Join-Path $AndroidSdk 'platforms\android-35\android.jar'
& (Join-Path $JavaBin 'javac.exe') -encoding UTF-8 -source 8 -target 8 -cp $android -d $classes (Join-Path $PSScriptRoot 'MirrorLinkPackages.java')
if($LASTEXITCODE){throw 'javac failed'}
& (Join-Path $AndroidSdk 'build-tools\35.0.0\d8.bat') --min-api 23 --lib $android --output $dex (Join-Path $classes 'MirrorLinkPackages.class')
if($LASTEXITCODE){throw 'd8 failed'}
Copy-Item (Join-Path $dex 'classes.dex') (Join-Path $PSScriptRoot '..\assets\mirrorlink-packages.dex')
} finally { $lock.Dispose() }
