param([ValidateSet('Release','Debug','RelWithDebInfo')] [string]$Config='Release', [string]$Target='', [switch]$Test, [int]$Jobs=6)
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
$cmake=Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
if (!(Test-Path $cmake)) {$cmake=(Get-Command cmake -ErrorAction Stop).Source}
if (!(Test-Path (Join-Path $root 'third_party\rtc-lts\bin\datachannel.dll'))) {& (Join-Path $PSScriptRoot restore.ps1)}
$build=Join-Path $root 'build'
& $cmake -S $root -B $build -G 'Visual Studio 17 2022' -A x64
if($LASTEXITCODE){exit $LASTEXITCODE}
$opts=@('--build',$build,'--config',$Config,'--parallel',$Jobs)
if($Target){$opts+=@('--target',$Target)}
& $cmake @opts
if($LASTEXITCODE){exit $LASTEXITCODE}
if($Test){
    & (Join-Path (Split-Path $cmake) 'ctest.exe') --test-dir $build -C $Config --output-on-failure
    exit $LASTEXITCODE
}

