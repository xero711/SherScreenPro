#Requires -Version 7.2
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$PortableZip,
    [Parameter(Mandatory)][ValidatePattern('^[A-Fa-f0-9]{64}$')][string]$ExpectedZipSha256,
    [Parameter(Mandatory)][ValidatePattern('^[A-Fa-f0-9]{64}$')][string]$ExpectedExeSha256,
    [switch]$CheckQuickTunnel,
    [Parameter(Mandatory)][string]$Report,
    [ValidateRange(10,300)][int]$TimeoutSeconds=100,
    [switch]$AuditOnly,
    [string]$CompareZip
)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '../tools/ReleaseChecks.ps1')
$zip=Get-Item -LiteralPath $PortableZip
if ($zip.PSIsContainer -or ($zip.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'Invalid portable archive path.' }
# Keep the candidate ZIP open read-only through hashing, checking, and extraction.
$pin=[IO.File]::OpenRead($zip.FullName)
try {
if ((Get-FileHash -Algorithm SHA256 -InputStream $pin).Hash -ne $ExpectedZipSha256) {
    throw 'Portable ZIP hash mismatch.'
}
$reportPath=[IO.Path]::GetFullPath($Report)
$folder=[IO.Path]::GetDirectoryName($reportPath)
if ((Test-Path -LiteralPath $reportPath) -or !(Test-Path -LiteralPath $folder -PathType Container)) {
    throw 'Use a fresh report path in an existing folder.'
}
function Get-PayloadManifest([string]$Path) {
    $required=@('SherScreenPro.exe','datachannel.dll','libcrypto-3-x64.dll','libssl-3-x64.dll','msvcp140.dll','vcruntime140.dll','vcruntime140_1.dll')
    if ($CheckQuickTunnel) { $required+= 'cloudflared.exe' }
    $hashes=@{}
    $archive=[IO.Compression.ZipFile]::OpenRead($Path)
    try {
        if ($archive.Entries.Count -lt $required.Count -or $archive.Entries.Count -gt 40) { throw 'Unexpected portable entry count.' }
        $total=0L
        foreach ($entry in $archive.Entries) {
            $name=$entry.FullName
            # Versioned notices, e.g. VIDEO-0.6.4.md, are valid. No directories,
            # duplicate names, links, device names or additional executables.
            $notice=$name -cmatch '\A[A-Za-z0-9_-]+(?:\.[0-9]+)*\.(?:txt|md)\z'
            $maxBytes=if ($name -ceq 'cloudflared.exe') { 60MB } elseif ($notice) { 2MB } else { 12MB }
            $total+=$entry.Length
            if (($name -cnotin $required -and !$notice) -or $name -match '^(?:NUL|AUX|CON|PRN|COM[0-9]|LPT[0-9])\.' -or
                $hashes.ContainsKey($name) -or $entry.Length -le 0 -or $entry.Length -gt $maxBytes -or
                $total -gt 128MB -or (($entry.ExternalAttributes -shr 16) -band 0xF000) -eq 0xA000) {
                throw 'Unexpected portable archive entry.'
            }
            $stream=$entry.Open()
            try { $hashes[$name]=(Get-FileHash -Algorithm SHA256 -InputStream $stream).Hash }
            finally { $stream.Dispose() }
        }
        foreach ($name in $required) {
            if (!$hashes.ContainsKey($name)) { throw "Portable archive is missing $name." }
        }
        if ($CheckQuickTunnel -and $hashes['cloudflared.exe'] -cne 'D0E5EA55D46D0D28E5B55029F5A960B08751594634EB75E43652AEEB0082BCBA') {
            throw 'Cloudflare helper digest mismatch.'
        }
        if ($hashes['SherScreenPro.exe'] -ine $ExpectedExeSha256) { throw 'Packaged executable hash mismatch.' }
    } finally { $archive.Dispose() }
    return $hashes
}
$manifest=Get-PayloadManifest $zip.FullName
if ($CompareZip) {
    $other=Get-PayloadManifest (Get-Item -LiteralPath $CompareZip).FullName
    if ($manifest.Count -ne $other.Count) { throw 'Portable payload entry counts differ.' }
    foreach ($key in $manifest.Keys) {
        if ($key -cnotin $other.Keys -or $other[$key] -cne $manifest[$key]) { throw 'Portable payloads differ.' }
    }
}
if ($AuditOnly) {
    # Metadata/order/compression differences are allowed; this is a file-level
    # deterministic manifest, not a claim that the ZIPs are bit-for-bit equal.
    [string[]]$names=@($manifest.Keys)
    [array]::Sort($names,[StringComparer]::Ordinal)
    $lines=@('PAYLOAD_ONLY (not a launch or test pass)') + @(foreach($name in $names) { $manifest[$name]+'  '+$name })
    $stream=[IO.File]::Open($reportPath,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
    try { $stream.Write([Text.Encoding]::UTF8.GetBytes(($lines -join [char]10)+[char]10)) } finally { $stream.Dispose() }
    "PAYLOAD_ONLY: $($manifest.Count) files, compared=$([bool]$CompareZip); report: $reportPath"
    return
}
$gateLock=[Threading.Mutex]::new($false,'Local\SherScreenPro-ReleaseGate')
$held=$false
try {
    try { $held=$gateLock.WaitOne(0) } catch [Threading.AbandonedMutexException] { $held=$true }
    if (!$held) { throw 'Another test or portable verification is still running.' }
    $unpacked=Join-Path $folder ('portable-' + [Guid]::NewGuid().ToString('N'))
    if (Test-Path -LiteralPath $unpacked) { throw 'Extraction directory already exists.' }
    [IO.Compression.ZipFile]::ExtractToDirectory($zip.FullName,$unpacked)
    $files=@(Get-ChildItem -LiteralPath $unpacked -Force)
    if ($files.Count -ne $manifest.Count) { throw 'Portable extraction count mismatch.' }
    foreach ($file in $files) {
        if ($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
            $file.Name -cnotin $manifest.Keys -or (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash -cne $manifest[$file.Name]) {
            throw 'Portable extraction did not match the verified input.'
        }
    }
    $app=Join-Path $unpacked 'SherScreenPro.exe'
    $p=Invoke-GateChild $app @('--self-test','--report',$reportPath) $unpacked $TimeoutSeconds
    if ($p.Code -ne 0 -or !(Test-Path -LiteralPath $reportPath -PathType Leaf)) {
        throw "Portable application self-test failed: $($p.Code)"
    }
    $body=[IO.File]::ReadAllText($reportPath)
    if (!$body.StartsWith('SherScreenPro self-test: generated D3D11 images; 127.0.0.1;') -or
        !$body.Contains('PASS approved H.264 first decoded frame') -or
        !$body.Contains('PASS emergency disconnect cleanup, no grants or frames remain') -or $body.Contains('FAIL:')) {
        throw 'Incomplete generated-only portable report.'
    }
    $body
} finally {
    if ($held) { $gateLock.ReleaseMutex() }
    $gateLock.Dispose()
}
} finally { $pin.Dispose() }
