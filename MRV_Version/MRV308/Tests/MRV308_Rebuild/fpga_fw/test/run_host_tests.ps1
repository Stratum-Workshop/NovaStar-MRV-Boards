<#
Build the soft-CPU firmware for the PC (-DHOST) with the host model of mrv_soc and run the
protocol tests (test_fw.c). Generates build\busy503.h from rtl/busy503.txt.

  .\run_host_tests.ps1 [-Gcc C:\toolchains\w64devkit\bin\gcc.exe]
Exit code 0 only if every check passes.
#>
param([string] $Gcc = "gcc")
$ErrorActionPreference = "Stop"
Push-Location $PSScriptRoot
try {
    # Generate only the host-test header; no cross compiler or FPGA build needed.
    New-Item -ItemType Directory -Force ..\build | Out-Null
    $busy = [IO.File]::ReadAllBytes((Resolve-Path ..\..\rtl\busy503.txt))
    $body = ($busy | ForEach-Object { '0x{0:X2}' -f $_ }) -join ','
    Set-Content ..\build\busy503.h -Encoding ascii -Value "#define BUSY503_LEN $($busy.Length)u`nstatic const unsigned char busy503[BUSY503_LEN] = { $body };"
    $src = @("..\main.c", "..\net.c", "..\dhcp.c", "..\tcp.c", "host_soc.c", "test_fw.c")
    & $Gcc -DHOST -std=c99 -O1 -g -Wall -Wextra -Wno-unused-parameter -I.. -I..\build -I. @src -o test_fw.exe
    if ($LASTEXITCODE -ne 0) { throw "host build failed" }
    $out = & .\test_fw.exe 2>&1 | Tee-Object -FilePath test_fw.log
    if ($LASTEXITCODE -ne 0) { Write-Host "FAILED - see test_fw.log"; exit 1 }
    Write-Host ($out | Select-Object -Last 1)
} finally { Pop-Location }
