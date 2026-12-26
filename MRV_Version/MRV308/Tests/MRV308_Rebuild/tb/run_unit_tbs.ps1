<#
Compile and run the unit testbenches for spi_regs_slave, icmp_engine and dhcp_client with
Icarus Verilog (2026-12-04: all three PASS with Icarus 13.0, -IcarusBin ..\..\tools\msys2\ucrt64\bin).

  .\run_unit_tbs.ps1                                  # all three, iverilog/vvp from PATH
  .\run_unit_tbs.ps1 -Only dhcp_client -IcarusBin C:\iverilog\bin -Dump
Each log goes to tb_<name>.log. Exit code 0 only if every selected bench prints "-> PASS".
tb_dhcp_client simulates ~330 s of DHCP time at CLK_HZ = 10 kHz (~3.5 M cycles).
#>
param([string] $IcarusBin = "", [string[]] $Only = @("spi_regs_slave", "icmp_engine", "dhcp_client"), [switch] $Dump)
$ErrorActionPreference = "Stop"
# ivlpp/ivl (lib\ivl) load the runtime DLLs from IcarusBin: put it on this process's PATH only
if ($IcarusBin) { $env:PATH = "$IcarusBin;$env:PATH" }
Push-Location $PSScriptRoot
$failed = @()
try {
    $iv  = if ($IcarusBin) { Join-Path $IcarusBin "iverilog.exe" } else { "iverilog" }
    $vvp = if ($IcarusBin) { Join-Path $IcarusBin "vvp.exe" } else { "vvp" }
    foreach ($name in $Only) {
        $defs = @(); if ($Dump) { $defs += "-DDUMP" }
        Write-Host "=== $name"
        & $iv -g2005 -Wall @defs -o "tb_$name.vvp" "..\rtl\$name.v" "tb_$name.v"
        if ($LASTEXITCODE -ne 0) { $failed += "$name (compile)"; continue }
        $out = & $vvp -n "tb_$name.vvp" 2>&1 | Tee-Object -FilePath "tb_$name.log"
        if (-not ($out | Select-String -SimpleMatch "-> PASS")) { $failed += $name }
    }
} finally { Pop-Location }
if ($failed) { Write-Host "FAILED: $($failed -join ', ') - see the tb_*.log files"; exit 1 }
Write-Host "PASS"
