[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$OpenSslPackage,
  [Parameter(Mandatory)][string]$OutputDirectory,
  [string]$CMake
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$opensslSha = '9573F874B2873E225E42FFF83AFA3C37DADAB6D4CDF7B511385DBCAEF3248D61'
$tagCommit = 'af4d275e6a61ba3da7ed83dec8d2edb63f51a2bc'
$package = Get-Item -LiteralPath $OpenSslPackage
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $package.FullName).Hash -cne $opensslSha) {
  throw 'OpenSSL package hash mismatch.'
}
if (-not $CMake) {
  $cmd = Get-Command cmake.exe -ErrorAction SilentlyContinue
  if ($cmd) { $CMake = $cmd.Source } else {
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -version '[17.0,18.0)' -latest -property installationPath
    if ($LASTEXITCODE -or -not $vs) { throw 'VS2022 not found.' }
    $CMake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
  }
}
if (-not (Test-Path -LiteralPath $CMake -PathType Leaf)) { throw 'CMake is unavailable.' }
$base = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $base) { throw 'Choose a new output directory.' }
[void][IO.Directory]::CreateDirectory($base)
$src = Join-Path $base 'source'
$build = Join-Path $base 'build'
$install = Join-Path $base 'install'
$parts = Join-Path $base 'conda-parts'
$openssl = Join-Path $base 'openssl'
[void][IO.Directory]::CreateDirectory($parts)
[void][IO.Directory]::CreateDirectory($openssl)

function Invoke-Checked([string]$Program,[string[]]$Arguments) {
  & $Program @Arguments
  if ($LASTEXITCODE -ne 0) { throw "$Program exited $LASTEXITCODE." }
}
Invoke-Checked 'tar.exe' @('-xf',$package.FullName,'-C',$parts)
Invoke-Checked 'tar.exe' @('-xf',(Join-Path $parts 'pkg-openssl-3.5.10-hcddeb53_0.tar.zst'),'-C',$openssl)
Invoke-Checked 'tar.exe' @('-xf',(Join-Path $parts 'info-openssl-3.5.10-hcddeb53_0.tar.zst'),'-C',$openssl)
Invoke-Checked 'git' @('-c','advice.detachedHead=false','clone','--depth','1','--branch','v0.25.0','--recurse-submodules','--shallow-submodules','-j','6','https://github.com/paullouisageneau/libdatachannel.git',$src)
$commit = & git -C $src rev-parse HEAD
if ($LASTEXITCODE -or $commit -cne $tagCommit) { throw 'Unexpected libdatachannel commit.' }
$submodules = & git -C $src submodule status
if ($LASTEXITCODE -or @($submodules).Count -ne 5 -or ($submodules -match '^[+-U]')) {
  throw 'Inconsistent checked-out submodules.'
}
$ssl = (Join-Path $openssl 'Library').Replace('\','/')
Invoke-Checked $CMake @('-S',$src,'-B',$build,'-G','Visual Studio 17 2022','-A','x64',
  "-DOPENSSL_ROOT_DIR=$ssl","-DOPENSSL_SSL_LIBRARY=$ssl/lib/libssl.lib",
  "-DOPENSSL_CRYPTO_LIBRARY=$ssl/lib/libcrypto.lib","-DOPENSSL_INCLUDE_DIR=$ssl/include",
  '-DOPENSSL_USE_STATIC_LIBS=OFF','-DNO_EXAMPLES=ON','-DNO_TESTS=ON',
  '-DBUILD_SHARED_LIBS=ON','-DBUILD_SHARED_DEPS_LIBS=OFF','-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL',
  "-DCMAKE_INSTALL_PREFIX=$install")
Invoke-Checked $CMake @('--build',$build,'--config','Release','--target','install','--parallel','6')

$dll = Join-Path $install 'bin\datachannel.dll'
$bin = Join-Path $install 'bin'
foreach ($name in 'libcrypto-3-x64.dll','libssl-3-x64.dll') {
  [IO.File]::Copy((Join-Path $openssl "Library\bin\$name"),(Join-Path $bin $name),$false)
}
$licenseDir = Join-Path $install 'licenses'
[void][IO.Directory]::CreateDirectory($licenseDir)
$licenses = [ordered]@{
  'libdatachannel.txt' = (Join-Path $src 'LICENSE')
  'libjuice.txt' = (Join-Path $src 'deps\libjuice\LICENSE')
  'libsrtp.txt' = (Join-Path $src 'deps\libsrtp\LICENSE')
  'usrsctp.txt' = (Join-Path $src 'deps\usrsctp\LICENSE.md')
  'plog.txt' = (Join-Path $src 'deps\plog\LICENSE')
  'nlohmann-json.txt' = (Join-Path $src 'deps\json\LICENSE.MIT')
  'OpenSSL.txt' = (Join-Path $openssl 'info\licenses\LICENSE.txt')
}
foreach ($f in $licenses.GetEnumerator()) { [IO.File]::Copy($f.Value,(Join-Path $licenseDir $f.Key),$false) }
$hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $dll).Hash
$meta = @("libdatachannel commit: $commit","OpenSSL package SHA256: $opensslSha","datachannel.dll SHA256: $hash",'Submodules:') + $submodules
$meta | Set-Content -LiteralPath (Join-Path $install 'PROVENANCE.txt') -Encoding ascii
Write-Output "Candidate: $dll"
Write-Output "SHA256: $hash"
