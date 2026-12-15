#Requires -Version 7.2
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildDirectory,
    [ValidateSet('Release','Debug')][string]$Config='Release',
    [ValidateRange(30,1800)][int]$TimeoutSeconds=480,
    [switch]$Preview,
    [switch]$PlanOnly
)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot 'ReleaseChecks.ps1')

# Only use a trusted, already-built VS x64 tree for this checkout. Do not build,
# restore dependencies, select a networked probe, install or publish anything.
$build=Get-Item -LiteralPath $BuildDirectory
if (!$build.PSIsContainer -or ($build.Attributes -band [IO.FileAttributes]::ReparsePoint)) { throw 'Invalid build directory.' }
$work=$build.FullName
$checkout=(Get-Item -LiteralPath (Join-Path $PSScriptRoot '..')).FullName
$cache=[IO.File]::ReadAllText((Join-Path $work 'CMakeCache.txt'))
if ($cache -notmatch '(?m)^CMAKE_HOME_DIRECTORY:INTERNAL=([^\r\n]+)' -or [IO.Path]::GetFullPath($Matches[1]) -ine $checkout) {
    throw 'Build directory is from another checkout.'
}
$ctest=Join-Path $env:ProgramFiles 'Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe'
if (!(Test-Path -LiteralPath $ctest -PathType Leaf)) {
    $ctest=(Get-Command ctest.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
}
$cases=Get-OfflineCases
$excluded=@()
if ($Preview) {
    $excluded=@('native_ui','native_capture_scope','native_capture_layout','media_roundtrip','media_software_roundtrip','gpu_present','product_session')
    foreach ($name in $excluded) { $cases.Remove($name) }
}
# Broker integration needs Node 24+ and the reviewed fixture. A preview can
# exercise the pure policy alone. Full runs count a missing integration as blocked.
$fixture=Join-Path $checkout 'broker/test/native-retry.mjs'
if (!$Preview) { $cases['broker_retry_loopback']='node'; $cases['broker_pairing_loopback']='node' }
$gateLock=[Threading.Mutex]::new($false,'Local\SherScreenPro-ReleaseGate')
$held=$false
try {
    try { $held=$gateLock.WaitOne(0) } catch [Threading.AbandonedMutexException] { $held=$true }
    if (!$held) { throw 'Another test or portable verification is still running.' }
    $argsList=@('--test-dir',$work,'-C',$Config)
    if ($Preview) {
        $argsList+=@('-R',('^(' + ($cases.Keys -join '|') + ')$'))
        $excluded+=@('broker_retry_loopback','broker_pairing_loopback')
    }
    $plan=Invoke-GateChild $ctest ($argsList+@('--show-only=json-v1')) $work 20
    if ($plan.Code) { throw "CTest enumeration failed ($($plan.Code))." }
    Assert-OfflinePlan ($plan.Out | ConvertFrom-Json -Depth 32) $work $Config $cases
    if (!$Preview -and !(Test-Path -LiteralPath $fixture -PathType Leaf)) { throw 'Missing native broker fixture. Use -Preview only for development.' }
    if ($PlanOnly) {
        "PLAN ONLY: $($cases.Count) commands matched; no test run and no release approval."
        return
    }
    $evidence=Join-Path $work ('gate-'+$Config+'-'+[Guid]::NewGuid().ToString('N'))
    [void][IO.Directory]::CreateDirectory($evidence)
    $report=Join-Path $evidence 'tests.xml'
    $status=[ordered]@{
        Result='BLOCKED'; Config=$Config; Expected=$cases.Count
        Excluded=$excluded; StartedUtc=[DateTime]::UtcNow.ToString('o')
        Note='Local generated / loopback tests only. No proof of actual input, display capture, WAN or third-party output.'
    }
    "Gate evidence: $evidence"
    try {
        $run=Invoke-GateChild $ctest ($argsList+@('--no-tests=error','-j','1','--timeout','60','--output-on-failure','--output-junit',$report)) $work $TimeoutSeconds
        [IO.File]::WriteAllText((Join-Path $evidence 'ctest.log'),$run.Out+$run.Err)
        if ($run.Code) { throw "CTest failed ($($run.Code)); inspect ctest.log. No automatic retry or release." }
        Assert-CompleteJUnit $report @($cases.Keys)
        $status.Result=if ($Preview) { 'PREVIEW_ONLY' } else { 'LOCAL_TESTS_PASSED' }
        "$($status.Result) $Config $($cases.Count)/$($cases.Count); external checks and release sign-off are separate."
    } finally {
        $status.FinishedUtc=[DateTime]::UtcNow.ToString('o')
        [IO.File]::WriteAllText((Join-Path $evidence 'status.json'),($status | ConvertTo-Json -Depth 4))
    }
} finally {
    if ($held) { $gateLock.ReleaseMutex() }
    $gateLock.Dispose()
}
