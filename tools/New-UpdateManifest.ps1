#requires -Version 7.0
param(
 [Parameter(Mandatory)][ValidatePattern('^(0|[1-9][0-9]{0,4})(\.(0|[1-9][0-9]{0,4})){2}$')][string]$Version,
 [Parameter(Mandatory)][string]$Directory
)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
if(([Version]$Version).Major -gt 65535 -or ([Version]$Version).Minor -gt 65535 -or ([Version]$Version).Build -gt 65535){throw 'Invalid version'}
$pubSource=[IO.File]::ReadAllText((Join-Path $PSScriptRoot '../src/app/update_key.h'))
if($pubSource -cnotmatch 'public_key_hex\s*=\s*"([0-9a-f]{144})"'){throw 'Trusted public key not found'}
$expectedPub=$Matches[1]
$dir=(Resolve-Path -LiteralPath $Directory).ProviderPath
$out=Join-Path $dir 'SherScreenPro-update-v1.txt'
if(Test-Path -LiteralPath $out){throw 'Refusing to overwrite an existing manifest'}
$provider=[Security.Cryptography.CngProvider]::MicrosoftSoftwareKeyStorageProvider
$key=[Security.Cryptography.CngKey]::Open('SherScreenPro.ReleaseManifest.P256.v1',$provider)
try {
 $pub=[Convert]::ToHexString($key.Export([Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob)).ToLowerInvariant()
 if($pub -cne $expectedPub -or $key.ExportPolicy -ne [Security.Cryptography.CngExportPolicies]::None){throw 'Wrong signing key'}
 $lines=@("SherScreenPro-update-v1","version $Version")
 foreach($a in @(@('setup','setup-win-x64.exe'),@('zip','portable-win-x64.zip'))){
  $f=Get-Item -LiteralPath (Join-Path $dir "SherScreenPro-$Version-$($a[1])")
  if($f.PSIsContainer -or ($f.Attributes -band [IO.FileAttributes]::ReparsePoint) -or $f.Length -lt 1024 -or $f.Length -gt 64MB){throw 'Unexpected package file'}
  if($a[0] -ceq 'setup' -and ($f.VersionInfo.ProductVersion).Trim() -cne $Version){throw 'Installer version does not match manifest'}
  $lines+="$( $a[0] ) $($f.Length) $((Get-FileHash -LiteralPath $f.FullName).Hash.ToLowerInvariant())"
 }
 $bytes=[Text.Encoding]::ASCII.GetBytes(($lines -join "`n")+"`n")
 $ecdsa=[Security.Cryptography.ECDsaCng]::new($key)
 try {
  $sig=$ecdsa.SignData($bytes,[Security.Cryptography.HashAlgorithmName]::SHA256,[Security.Cryptography.DSASignatureFormat]::IeeeP1363FixedFieldConcatenation)
  if($sig.Length -ne 64 -or !$ecdsa.VerifyData($bytes,$sig,[Security.Cryptography.HashAlgorithmName]::SHA256,[Security.Cryptography.DSASignatureFormat]::IeeeP1363FixedFieldConcatenation)){throw 'Signature verification failed'}
  $line=[Text.Encoding]::ASCII.GetBytes("sig $([Convert]::ToHexString($sig).ToLowerInvariant())`n")
  $stream=[IO.File]::Open($out,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
  try{$stream.Write($bytes);$stream.Write($line)}finally{$stream.Dispose()}
 }finally{$ecdsa.Dispose()}
}finally{$key.Dispose()}
Get-FileHash -LiteralPath $out
