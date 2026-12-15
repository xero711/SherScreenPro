#Requires -Version 7.2
# Unit tests for the gate itself: tiny CTest commands and inert in-memory payloads.
# No SherScreenPro binary is started. No screen, network, clipboard or device activity.
[CmdletBinding()]
param()
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot 'ReleaseChecks.ps1')
$root=Split-Path -Parent $PSScriptRoot
$verify=Join-Path $root 'installer/Verify-Portable.ps1'
$scratch=Join-Path $root ('build/gate fixture '+[Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($scratch)
$checks=0
function Check([bool]$Value,[string]$Reason) {
    if (!$Value) { throw "FAIL: $Reason" }
    $script:checks++
}
function Reject([scriptblock]$Body,[string]$Pattern) {
    try { & $Body } catch {
        if ($_.Exception.Message -notmatch $Pattern) { throw }
        $script:checks++
        return
    }
    throw "Expected rejection: $Pattern"
}
function FixtureZip([string]$Name,[string]$Mode='normal') {
    $out=Join-Path $scratch $Name
    $names=@('SherScreenPro.exe','datachannel.dll','libcrypto-3-x64.dll','libssl-3-x64.dll','msvcp140.dll','vcruntime140.dll','vcruntime140_1.dll','QUICKSTART.txt','THIRD_PARTY_NOTICES.txt')
    if ($Mode -eq 'reordered') { [array]::Reverse($names) }
    if ($Mode -eq 'extra') { $names+='cloudflared.exe' }
    if ($Mode -eq 'missing') { $names=@($names | Where-Object { $_ -ne 'msvcp140.dll' }) }
    $z=[IO.Compression.ZipFile]::Open($out,[IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($name in $names) {
            $entry=$z.CreateEntry($name)
            $data=[Text.Encoding]::UTF8.GetBytes("Inert fixture $name")
            if ($Mode -eq 'changed' -and $name -eq 'QUICKSTART.txt') { $data=[byte[]]@(42) }
            $stream=$entry.Open()
            try { $stream.Write($data) } finally { $stream.Dispose() }
        }
    } finally { $z.Dispose() }
    return $out
}
$first=FixtureZip 'normal.zip'
$second=FixtureZip 'reordered.zip' reordered
$changed=FixtureZip 'changed.zip' changed
$missing=FixtureZip 'missing.zip' missing
$extra=FixtureZip 'extra.zip' extra
$common=@{
    PortableZip=$first; ExpectedZipSha256=(Get-FileHash -LiteralPath $first).Hash
    ExpectedExeSha256=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes('Inert fixture SherScreenPro.exe')))
    AuditOnly=$true
}
$report=Join-Path $scratch 'payload.txt'
$null=& $verify @common -Report $report -CompareZip $second
Check ((Get-Content -LiteralPath $report).Count -eq 10) 'All nine payload files listed'
Check ((Get-FileHash -LiteralPath $first).Hash -ne (Get-FileHash -LiteralPath $second).Hash) 'Comparison independent of ZIP order'
Reject { & $verify @common -Report $report } 'fresh report'
$rejected=Join-Path $scratch 'rejected.txt'
Reject { & $verify @common -Report $rejected -CompareZip $changed } 'payloads differ'
Reject { & $verify @common -Report $rejected -CompareZip $missing } 'missing msvcp140'
Reject { & $verify @common -Report $rejected -CompareZip $extra } 'Unexpected portable archive entry'
$common.ExpectedExeSha256='0'*64
Reject { & $verify @common -Report $rejected } 'Packaged executable hash mismatch'
$common.ExpectedZipSha256='0'*64
Reject { & $verify @common -Report $rejected } 'ZIP hash mismatch'
Check (!(Test-Path -LiteralPath $rejected)) 'Failed audit must not create a success record'

$cases=Get-OfflineCases
$planned=@(foreach ($name in $cases.Keys) {
    $cmd=$cases[$name].Split(' ')
    $cmd[0]=Join-Path $scratch Release ($cmd[0]+'.exe')
    [pscustomobject]@{name=$name; command=$cmd; properties=@([pscustomobject]@{name='WORKING_DIRECTORY';value=$scratch})}
})
$plan=[pscustomobject]@{kind='ctestInfo';version=[pscustomobject]@{major=1};tests=$planned}
Assert-OfflinePlan $plan $scratch 'Release' $cases

$nodeCommand=Get-Command node.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
if ($nodeCommand) {
    $native=Join-Path $scratch 'Release/broker_retry_test.exe'
    $fixture=(Join-Path $root 'broker/test/native-retry.mjs').Replace('\','/')
    $nodeCase=[pscustomobject]@{name='broker_retry_loopback';command=@($nodeCommand.Source,'--disable-warning=ExperimentalWarning',$fixture,$native);properties=@()}
    $cases['broker_retry_loopback']='node'
    $plan.tests=$planned+@($nodeCase)
    Assert-OfflinePlan $plan $scratch 'Release' $cases
    $nodeCase.command[2]='unreviewed.mjs'
    Reject { Assert-OfflinePlan $plan $scratch 'Release' $cases } 'Unexpected loopback fixture'
    $cases.Remove('broker_retry_loopback')
    $plan.tests=$planned
}
$plan.tests[-1].command[1]='--invalid'
Reject { Assert-OfflinePlan $plan $scratch 'Release' $cases } 'Unexpected test options'
$plan.tests[-1].command[1]='--self-test'
$plan.tests[0].properties+=@([pscustomobject]@{name='DISABLED';value=$true})
Reject { Assert-OfflinePlan $plan $scratch 'Release' $cases } 'nonstandard CTest property'
$plan.tests=$planned[1..($planned.Count-1)]
Reject { Assert-OfflinePlan $plan $scratch 'Release' $cases } 'Missing mandatory'
$plan.tests[0].name='unregistered'
Reject { Assert-OfflinePlan $plan $scratch 'Release' $cases } 'Unreviewed or duplicate'

$ctest=Join-Path $env:ProgramFiles 'Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe'
if (!(Test-Path -LiteralPath $ctest)) { $ctest=(Get-Command ctest.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source }
$cmake=Join-Path (Split-Path -Parent $ctest) 'cmake.exe'
$c=$cmake.Replace('\','/')
$pwsh=(Join-Path $PSHOME 'pwsh.exe').Replace('\','/')
$definitions=@(
    ('add_test(pass "'+$c+'" -E true)'),
    ('add_test(skip "'+$pwsh+'" -NoLogo -NoProfile -NonInteractive -Command "exit 77")'),
    'set_tests_properties(skip PROPERTIES SKIP_RETURN_CODE 77)',
    ('add_test(late "'+$c+'" -E sleep 10)'),
    'set_tests_properties(late PROPERTIES TIMEOUT 1)'
)
[IO.File]::WriteAllLines((Join-Path $scratch 'CTestTestfile.cmake'),[string[]]$definitions)
foreach ($case in @('pass','skip','late')) {
    $path=Join-Path $scratch "$case.xml"
    $r=Invoke-GateChild $ctest @('--test-dir',$scratch,'-R',('^'+$case+'$'),'--output-junit',$path) $scratch 12
    switch ($case) {
        'pass' {
            Check ($r.Code -eq 0) 'Expected success'
            Assert-CompleteJUnit $path @($case)
            Reject { Assert-CompleteJUnit $path @('pass','missing') } 'incomplete'
        }
        'skip' {
            Check ($r.Code -eq 0 -and $r.Out.Contains('Skipped')) 'CTest must demonstrate the zero-exit skip case'
            Reject { Assert-CompleteJUnit $path @($case) } 'skipped'
        }
        'late' {
            Check ($r.Code -ne 0 -and $r.Out.Contains('Timeout')) 'CTest per-test timeout must fail'
            Reject { Assert-CompleteJUnit $path @($case) } 'failed'
        }
    }
}
Reject { Invoke-GateChild $cmake @('-E','sleep','10') $scratch 1 } 'Timeout after 1'

# Exercise the actual command-line planner on a separate inert fixture tree.
# The files are intentionally non-executable text; this path only calls -PlanOnly.
$previewTree=Join-Path $scratch 'plan only'
$fakeRelease=Join-Path $previewTree 'Release'
[void][IO.Directory]::CreateDirectory($fakeRelease)
[IO.File]::WriteAllText((Join-Path $previewTree 'CMakeCache.txt'),"CMAKE_HOME_DIRECTORY:INTERNAL="+$root.Replace('\','/'))
$sample=Get-OfflineCases
$sampleEntries=@(foreach ($name in $sample.Keys) {
    $cmd=$sample[$name].Split(' ')
    $cmd[0]=(Join-Path $fakeRelease ($cmd[0]+'.exe')).Replace('\','/')
    [IO.File]::WriteAllText($cmd[0],'Inert test file, do not execute')
    'add_test('+$name+' "'+($cmd -join '" "')+'")'
})
$testfile=Join-Path $previewTree 'CTestTestfile.cmake'
[IO.File]::WriteAllLines($testfile,[string[]]$sampleEntries)
$runner=Join-Path $PSScriptRoot 'Invoke-ReleaseGate.ps1'
$plannedMessage=& $runner -BuildDirectory $previewTree -Config Release -Preview -PlanOnly
Check ($plannedMessage -like 'PLAN ONLY:*') 'Preview planner accepts only reviewed fixtures'
Reject { & $runner -BuildDirectory $previewTree -Config Release -PlanOnly } 'Missing mandatory CTest case: broker_retry_loopback'
[IO.File]::AppendAllText($testfile,('add_test(unreviewed "'+$c+'" -E true)'))
Reject { & $runner -BuildDirectory $previewTree -Config Release -PlanOnly } 'Unreviewed or duplicate test'

"PASS: $checks gate regression checks (generated fixtures only). Evidence: $scratch"
