<#
Build and run the host unit tests of the GD32 firmware (test plan T-6).
All ten suites passed on 2026-12-14; rerun after the repository reorganization.

  .\run_tests.ps1                 # first of gcc, clang, cl found on PATH
  .\run_tests.ps1 -Cc clang
The tests compile the firmware sources unchanged for the host (they are plain C99 with
no hardware access): test_sntp (sntp.c, T-6), test_journal (journal.c with a NOR Flash
model), test_store (store.c: records, ping-pong, MAC; golden vectors shared with the
host tools), test_recovery (jrec.c: jobs rebuilt after power cuts, checkpoint samples),
test_calib (calib.c against a physical model of the board's analog inputs), test_http
(http.c + jsonw.c through a model of the TCP slot rings: limits, parsing, shared buffer),
test_telemetry (telemetry.c: /api/s, /api/id, /api/ctr checked against /api/meta),
test_iperf3 (iperf3_ctrl.c: server and client control flows byte for byte, profile limits),
test_jobs (jobs.c with iperf3_ctrl.c and the journal against FPGA register, slot and Flash models)
and test_main (main.c: boot order, slot selection, trial confirmation, loop cadence, console).
Output goes to <name>.log; exit code 0 only if all pass.
Also available as `make test` in fw/ (gcc).
#>
param([string] $Cc = "")
$ErrorActionPreference = "Stop"
Push-Location $PSScriptRoot
try {
    if (-not $Cc) { $Cc = @("gcc", "clang", "cl") | Where-Object { Get-Command $_ -ErrorAction SilentlyContinue } | Select-Object -First 1 }
    if (-not $Cc) { throw "no C compiler (gcc, clang or cl) on PATH" }
    $failed = @()
    $tests = [ordered]@{
        test_sntp    = @("..\sntp.c")
        test_journal = @("..\journal.c")
        test_store   = @("..\store.c", "..\journal.c")     # hal_uid / spiflash_* are stubbed in the test
        test_recovery = @("..\jrec.c", "..\journal.c")     # interrupted-job rebuild, checkpoint samples
        test_calib   = @("..\calib.c")                     # ADC, UART, store, SNTP stubbed in the test
        test_http    = @("..\http.c", "..\jsonw.c")        # TCP slot model; renderers, jobs, Flash stubbed
        test_telemetry = @("..\telemetry.c", "..\calib.c", "..\sntp.c", "..\jsonw.c", "..\pico.c")   # FPGA, ADC, job stubbed; Pico heartbeat parser
        test_iperf3  = @("..\iperf3_ctrl.c")               # recording hooks stand in for jobs.c
        test_jobs    = @("..\jobs.c", "..\iperf3_ctrl.c", "..\journal.c", "..\jrec.c", "..\jsonw.c")   # FPGA, slots, Flash modelled
        test_main    = @("..\pico.c")                      # #includes ..\main.c (APP_NO_MAIN); everything else it calls stubbed
    }
    foreach ($name in $tests.Keys) {
        $src = $tests[$name]
        $exe = Join-Path $PSScriptRoot "$name.exe"
        if ($Cc -eq "cl") { & cl /nologo /W4 /I.. /Fe:$exe "$name.c" @src }
        else { & $Cc -std=c99 -Wall -Wextra -O1 -I.. -o $exe "$name.c" @src -lm }
        if ($LASTEXITCODE -ne 0) { $failed += "$name (compile)"; continue }
        & $exe 2>&1 | Tee-Object -FilePath "$name.log"
        if ($LASTEXITCODE -ne 0) { $failed += $name }
    }
    if ($failed) { Write-Host "FAILED: $($failed -join ', ') - see the .log files"; exit 1 }
} finally { Pop-Location }
