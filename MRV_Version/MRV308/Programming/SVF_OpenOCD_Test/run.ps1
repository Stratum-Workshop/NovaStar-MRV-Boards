param([string]$SvfPath)
$ErrorActionPreference = 'Stop'
$oldSvf = $env:MRV308_SVF
try {
    if ($SvfPath) {
        $env:MRV308_SVF = (Resolve-Path -LiteralPath $SvfPath).Path
    } else {
        $env:MRV308_SVF = Join-Path $PSScriptRoot 'mrv308_sram_test.svf'
    }
    $exe = Join-Path $PSScriptRoot 'bin\openocd.exe'
    $cfg = Join-Path $PSScriptRoot 'run.cfg'
    $log = Join-Path $PSScriptRoot 'last_run.log'
    $startInfo = New-Object System.Diagnostics.ProcessStartInfo
    $startInfo.FileName = $exe
    $startInfo.Arguments = '-f "' + $cfg + '"'
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $startInfo
    [void]$process.Start()
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    $process.WaitForExit()
    $logText = $stdout.Result + $stderr.Result
    [IO.File]::WriteAllText($log, $logText, [Text.Encoding]::UTF8)
    Write-Output $logText
    $programExitCode = $process.ExitCode
    $process.Dispose()
    if ($programExitCode -ne 0) {
        throw "OpenOCD failed with exit code $programExitCode. See $log"
    }
} finally {
    $env:MRV308_SVF = $oldSvf
}
