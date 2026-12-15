[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Executable,
  [Parameter(Mandatory)][string]$OutputDirectory,
  [Parameter(Mandatory)][string]$MicrosoftCrtDirectory,
  [Parameter(Mandatory)][string[]]$Notices,
  [string]$OpenSslRuntimeDirectory,
  [string]$CloudflaredExecutable,
  [ValidatePattern('^[A-Fa-f0-9]{64}$')][string]$ExpectedRtcSha256,
  [switch]$PrebuiltEvaluationOnly,
  [ValidatePattern('^[0-9]+(\.[0-9]+){2}$')][string]$Version = '0.1.0'
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$exe = Get-Item -LiteralPath $Executable
if ($exe.PSIsContainer -or $exe.Name -ine 'SherScreenPro.exe') { throw 'Supply the built SherScreenPro.exe.' }
$compiler = Get-Command ISCC.exe -ErrorAction SilentlyContinue
if ($compiler) { $iscc = $compiler.Source } else {
  $iscc = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Programs\Inno Setup 6\ISCC.exe'
}
if (-not (Test-Path -LiteralPath $iscc -PathType Leaf)) { throw 'Inno Setup 6 compiler not found.' }
$out = [IO.Path]::GetFullPath($OutputDirectory)
[void][IO.Directory]::CreateDirectory($out)
$zip = Join-Path $out 'SherScreenPro-portable-win-x64.zip'
$setup = Join-Path $out 'SherScreenPro-setup-win-x64.exe'
$checksums = Join-Path $out 'SHA256.txt'
foreach ($path in @($zip,$setup,$checksums)) {
  if (Test-Path -LiteralPath $path) { throw "Output already exists: $path. Choose a fresh directory." }
}
$iss = Join-Path $PSScriptRoot 'SherScreenPro.iss'
$sources = [ordered]@{
  'SherScreenPro.exe' = $exe.FullName
  'datachannel.dll' = (Join-Path $exe.DirectoryName 'datachannel.dll')
}
if ($OpenSslRuntimeDirectory) {
  if ($PrebuiltEvaluationOnly) { throw 'Use either the LTS runtime or a prebuilt evaluation, not both.' }
  if (-not $ExpectedRtcSha256 -or
      (Get-FileHash -Algorithm SHA256 -LiteralPath $sources['datachannel.dll']).Hash -ne $ExpectedRtcSha256) {
    throw 'Supply the verified build provenance hash for the actual libdatachannel LTS DLL.'
  }
  $opensslPins = @{
    'libcrypto-3-x64.dll' = 'DA12F180D7F897DBDEAA58B9891CC371E3DEF3C68D1975B8B9188ABE30F8344D'
    'libssl-3-x64.dll' = 'F729B49516BCAFE27743A2F6CD8BE0AAF072E71884901840D0445610D953D439'
  }
  foreach ($name in $opensslPins.Keys) {
    $path = Join-Path $OpenSslRuntimeDirectory $name
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash -cne $opensslPins[$name]) {
      throw "Unexpected OpenSSL LTS runtime file: $name"
    }
    $sources.Add($name,$path)
  }
  $rtcText = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($sources['datachannel.dll']))
  if (-not $rtcText.Contains('libssl-3-x64.dll') -or $rtcText.Contains('OpenSSL 3.6.5 29 Sep 2026')) {
    throw 'The application directory must contain the libdatachannel rebuild linked to OpenSSL LTS.'
  }
} elseif (-not $PrebuiltEvaluationOnly) {
  throw 'Specify the supported OpenSSL LTS runtime or explicitly request a prebuilt-only private evaluation.'
}
foreach ($name in @('msvcp140.dll','vcruntime140.dll','vcruntime140_1.dll')) {
  $path = Join-Path $MicrosoftCrtDirectory $name
  $sig = Get-AuthenticodeSignature -LiteralPath $path
  if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch '(?:^|, )O=Microsoft Corporation(?:,|$)') {
    throw "Invalid signature for Microsoft CRT file: $name"
  }
  $sources.Add($name,$path)
}
if ($CloudflaredExecutable) {
  $helper=Get-Item -LiteralPath $CloudflaredExecutable
  $helperHash='D0E5EA55D46D0D28E5B55029F5A960B08751594634EB75E43652AEEB0082BCBA'
  if ($helper.PSIsContainer -or (Get-FileHash -Algorithm SHA256 -LiteralPath $helper.FullName).Hash -cne $helperHash) { throw 'Cloudflare release digest mismatch.' }
  $sources.Add('cloudflared.exe',$helper.FullName)
}
foreach ($notice in $Notices) {
  $f = Get-Item -LiteralPath $notice
  if ($f.PSIsContainer -or $f.Extension -notin @('','.md','.txt')) { throw 'Notices must be plaintext files.' }
  $sources.Add($f.Name,$f.FullName)
}
$stage = Join-Path $out ('payload-' + [Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($stage)
$files = @()
$expected = @{}
try {
  foreach ($entry in $sources.GetEnumerator()) {
    $path = Join-Path $stage $entry.Key
    $source = Get-Item -LiteralPath $entry.Value
    [IO.File]::Copy($source.FullName,$path,$false)
    $files += $path
    $expected.Add($entry.Key,(Get-FileHash -Algorithm SHA256 -LiteralPath $source.FullName).Hash)
    if ((Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash -cne $expected[$entry.Key]) { throw 'Payload copy hash mismatch.' }
  }
  & $iscc "/DSourceDir=$stage" "/DPackageOut=$out" "/DReleaseVersion=$Version" $iss | Out-Host
  if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $setup -PathType Leaf)) { throw 'Installer compilation failed.' }
  Compress-Archive -LiteralPath $files -DestinationPath $zip
  Add-Type -AssemblyName System.IO.Compression.FileSystem
  $archive = [IO.Compression.ZipFile]::OpenRead($zip)
  try {
    if ($archive.Entries.Count -ne $expected.Count) { throw 'Unexpected portable archive entry count.' }
    $seen = @{}
    foreach ($entry in $archive.Entries) {
      $name = $entry.FullName
      if ($seen.ContainsKey($name) -or -not $expected.ContainsKey($name)) { throw "Unexpected portable archive entry: $name" }
      $seen.Add($name,$true)
      $stream = $entry.Open()
      try { $packagedHash = (Get-FileHash -Algorithm SHA256 -InputStream $stream).Hash } finally { $stream.Dispose() }
      if ($packagedHash -cne $expected[$name]) { throw "Portable archive hash mismatch: $name" }
    }
  } finally { $archive.Dispose() }
  $rows = Get-Item -LiteralPath @($exe.FullName,$zip,$setup) | ForEach-Object {
    [pscustomobject]@{ File=$_.Name; Bytes=$_.Length; SHA256=(Get-FileHash -Algorithm SHA256 -LiteralPath $_.FullName).Hash }
  }
  $rows | ForEach-Object { "$($_.SHA256)  $($_.File)" } | Set-Content -LiteralPath $checksums -Encoding ascii
  $rows
} finally {
  foreach ($file in $files) { [IO.File]::Delete($file) }
  [IO.Directory]::Delete($stage,$false)
}
