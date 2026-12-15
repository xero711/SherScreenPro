# Release engineering helpers. Only called by the offline gate and its regression tests.
#Requires -Version 7.2
function Get-OfflineCases {
    # The name alone is not enough: validate binary and argument vector before running.
    # No manual probes (public broker, live adapters, capture or OS input) belong here.
    return [ordered]@{
        audio_synthetic='audio_test'
        broker_lan_contract='broker_lan_test'
        annotation='annotation_test'
        input_policy='input_policy_test'
        signed_update='signed_update_test'
        peer_batch='peer_batch_test'
        bounded_protocol='wire_test'
        invite_contract='invite_contract_test'
        input_lease='input_lease_test'
        latency_control='latency_test'
        video_policy='video_policy_test'
        wan_public_sdp='wan_sdp_test'
        webrtc_direct_loopback='peer_test'
        invitation_loopback='rendezvous_test'
        deny_lifecycle='deny_lifecycle_test'
        lan_pairing='lan_pairing_test'
        tcp_relay_loopback='relay_test'
        wan_code_loopback='wan_code_test'
        broker_retry_policy='broker_retry_test'
        native_capture_scope='native_ui_test --capture-only'
        native_capture_layout='native_ui_test --capture-layout'
        native_ui='native_ui_test'
        media_roundtrip='media_test'
        media_software_roundtrip='media_test 1280 720 50 sw'
        gpu_present='gpu_present_test'
        product_session='SherScreenPro --self-test'
    }
}

function Assert-OfflinePlan($Plan, [string]$Build, [string]$Config, $Cases) {
    if ($Plan.kind -cne 'ctestInfo' -or $Plan.version.major -ne 1) { throw 'Unsupported CTest plan.' }
    $seen=@{}
    foreach ($test in $Plan.tests) {
        $key=$test.name
        if ($key -cnotin $Cases.Keys -or $seen.ContainsKey($key)) { throw "Unreviewed or duplicate test: $key" }
        if (!$test.PSObject.Properties['command'] -or !$test.command.Count) { throw "No executable for $key. Build $Config first." }
        if ($key -cin @('broker_retry_loopback','broker_pairing_loopback')) {
            $target=(Get-Command node.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
            $fixture=if ($key -ceq 'broker_retry_loopback') { 'native-retry.mjs' } else { 'native-pair.mjs' }
            $binary=if ($key -ceq 'broker_retry_loopback') { 'broker_retry_test.exe' } else { 'broker_pairing_test.exe' }
            $argv=@($target,'--disable-warning=ExperimentalWarning',
                (Join-Path (Split-Path -Parent $PSScriptRoot) ('broker/test/'+$fixture)),
                (Join-Path $Build $Config $binary))
        } else {
            $argv=$Cases[$key].Split(' ')
            $target=Join-Path $Build $Config ($argv[0]+'.exe')
        }
        if ($test.command.Count -ne $argv.Count -or [IO.Path]::GetFullPath($test.command[0]) -ine $target) {
            throw "Unexpected test command: $key"
        }
        for ($i=1;$i -lt $argv.Count;$i++) {
            if ($key -cin @('broker_retry_loopback','broker_pairing_loopback') -and $i -ge 2) {
                if ([IO.Path]::GetFullPath($test.command[$i]) -ine $argv[$i]) { throw "Unexpected loopback fixture: $key" }
                continue
            }
            if ($test.command[$i] -cne $argv[$i]) { throw "Unexpected test options: $key" }
        }
        foreach ($p in $test.properties) {
            if ($p.name -notin 'WORKING_DIRECTORY','TIMEOUT','RESOURCE_LOCK','SKIP_RETURN_CODE','LABELS') {
                throw "Review nonstandard CTest property for $key before execution: $($p.name)"
            }
            if ($p.name -eq 'WORKING_DIRECTORY' -and [IO.Path]::GetFullPath($p.value) -ine $Build) {
                throw "Unexpected test working directory: $key"
            }
            if ($p.name -eq 'TIMEOUT' -and ($p.value -le 0 -or $p.value -gt 120)) {
                throw "Unexpected timeout: $key"
            }
        }
        $seen[$key]=$true
    }
    foreach ($key in $Cases.Keys) { if (!$seen.ContainsKey($key)) { throw "Missing mandatory CTest case: $key" } }
}

function Assert-CompleteJUnit([string]$Path,[string[]]$Expected) {
    if (!$Expected.Count) { throw 'An empty test set cannot pass.' }
    $report=[xml]::new()
    $report.XmlResolver=$null
    $report.Load($Path)
    $suite=$report.DocumentElement
    if ($suite.LocalName -cne 'testsuite' -or $suite.GetAttribute('tests') -ne [string]$Expected.Count) {
        throw 'Missing or incomplete CTest report.'
    }
    $seen=@{}
    foreach ($test in $suite.SelectNodes('./testcase')) {
        $name=$test.GetAttribute('name')
        if ($name -cnotin $Expected -or $seen.ContainsKey($name)) { throw "Unexpected or duplicate test result: $name" }
        if ($test.GetAttribute('status') -cne 'run' -or $test.SelectSingleNode('./failure|./skipped|./error')) {
            throw "Required test failed, skipped, or did not run: $name"
        }
        $seen[$name]=$true
    }
    foreach ($name in $Expected) { if (!$seen.ContainsKey($name)) { throw "Missing test result: $name" } }
    foreach ($attr in 'failures','disabled','skipped','errors') {
        if ($suite.HasAttribute($attr) -and $suite.GetAttribute($attr) -ne '0') { throw "Nonzero JUnit $attr" }
    }
}

function Invoke-GateChild([string]$Executable, [string[]]$Options, [string]$Directory, [int]$Seconds) {
    $start=[Diagnostics.ProcessStartInfo]::new()
    $start.FileName=$Executable
    $start.UseShellExecute=$false
    $start.WindowStyle='Hidden'
    $start.CreateNoWindow=$true
    $start.WorkingDirectory=$Directory
    $start.RedirectStandardOutput=$true
    $start.RedirectStandardError=$true
    foreach ($v in $Options) { $start.ArgumentList.Add($v) }
    foreach ($v in @($start.Environment.Keys)) {
        if ($v -like 'SHER_*' -or $v -like 'CTEST_*') { [void]$start.Environment.Remove($v) }
    }
    $start.Environment['SHER_BIND_ADDRESS']='127.0.0.1'
    $p=[Diagnostics.Process]::Start($start)
    try {
        $stdout=$p.StandardOutput.ReadToEndAsync()
        $stderr=$p.StandardError.ReadToEndAsync()
        if (!$p.WaitForExit($Seconds*1000)) {
            # Only this invocation and its descendants. Never kill by image name.
            if (!$p.HasExited) {
                try { $p.Kill($true) } catch { if (!$p.HasExited) { throw } }
            }
            if (!$p.WaitForExit(3000)) { throw 'Timeout: process exit not confirmed. Stop further tests and inspect the job.' }
            throw "Timeout after $Seconds seconds. Candidate blocked; do not assume a skipped test passed."
        }
        if (!$stdout.Wait(3000) -or !$stderr.Wait(3000)) { throw 'Child output did not close. Candidate blocked.' }
        return [pscustomobject]@{ Code=$p.ExitCode; Out=$stdout.Result; Err=$stderr.Result }
    } finally { $p.Dispose() }
}
