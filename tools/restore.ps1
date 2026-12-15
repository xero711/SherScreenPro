$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
$kit=Join-Path $root third_party\rtc-lts
if (Test-Path (Join-Path $kit 'bin')) {throw 'Existing kit: verify it using CMake instead of replacing it.'}
$work=Join-Path $root ('build-deps-'+[guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($work)
$file=Join-Path $work 'openssl-3.5.10-hcddeb53_0.conda'
Invoke-WebRequest -UseBasicParsing -Uri 'https://conda.anaconda.org/conda-forge/win-64/openssl-3.5.10-hcddeb53_0.conda' -OutFile $file
$build=Join-Path $work 'rtc'
& (Join-Path $root installer\Build-RtcLts.ps1) -OpenSslPackage $file -OutputDirectory $build
[void][IO.Directory]::CreateDirectory($kit)
foreach ($part in 'bin','lib','include','licenses','PROVENANCE.txt') {
    $path=Join-Path $kit $part
    if (Test-Path $path) {
        if ($part -eq 'licenses') {continue}
        if ($part -eq 'PROVENANCE.txt') {$path=Join-Path $kit 'LOCAL-PROVENANCE.txt'}
        else {throw 'Refusing to overwrite an existing dependency path.'}
    }
    Copy-Item -LiteralPath (Join-Path (Join-Path $build install) $part) -Destination $path -Recurse
}
$src=Join-Path $build 'openssl\Library'
foreach($p in @('lib\libssl.lib','lib\libcrypto.lib','include\openssl')) {
    $target=Join-Path $kit $p
    if(Test-Path -LiteralPath $target){throw 'Existing TLS SDK; verify it before replacing it.'}
    Copy-Item -LiteralPath (Join-Path $src $p) -Destination $target -Recurse
}
Write-Host 'Verify local build under third_party\rtc-lts\PROVENANCE.txt. See docs\BUILD.md to pin this rebuild.'
