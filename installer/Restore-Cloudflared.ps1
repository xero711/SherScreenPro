[CmdletBinding()]
param()
$ErrorActionPreference='Stop'
$root=Join-Path $PSScriptRoot '../third_party/cloudflared'
$dest=Join-Path $root 'bin/cloudflared.exe'
$version='2026.12.0'
$sha='D0E5EA55D46D0D28E5B55029F5A960B08751594634EB75E43652AEEB0082BCBA'
if ((Test-Path -LiteralPath $dest) -and (Get-FileHash -LiteralPath $dest).Hash -ceq $sha) {return}
if (Test-Path -LiteralPath $dest) {throw 'Unexpected helper at target path; do not run or overwrite it automatically.'}
[void][IO.Directory]::CreateDirectory((Split-Path -Parent $dest))
$tmp="$dest.$([Guid]::NewGuid().ToString('N')).tmp"
try {
    Invoke-WebRequest "https://github.com/cloudflare/cloudflared/releases/download/$version/cloudflared-windows-amd64.exe" -OutFile $tmp
    if ((Get-FileHash -LiteralPath $tmp).Hash -cne $sha) {throw 'Cloudflared release digest mismatch.'}
    [IO.File]::Move([IO.Path]::GetFullPath($tmp),[IO.Path]::GetFullPath($dest))
} finally {
    if (Test-Path -LiteralPath $tmp) {[IO.File]::Delete([IO.Path]::GetFullPath($tmp))}
}
