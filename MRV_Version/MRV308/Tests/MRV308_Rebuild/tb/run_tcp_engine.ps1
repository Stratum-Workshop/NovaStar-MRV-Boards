<#
Compile and run tb_tcp_engine.v with Icarus Verilog (2026-12-04: PASS with Icarus 13.0 from tools\msys2\ucrt64\bin).

  .\run_tcp_engine.ps1                         # iverilog/vvp from PATH
  .\run_tcp_engine.ps1 -IcarusBin C:\iverilog\bin -Dump
Exit code 0 only if the testbench prints PASS.
#>
param([string] $IcarusBin = "", [switch] $Dump)
$ErrorActionPreference = "Stop"
# ivlpp/ivl (lib\ivl) load the runtime DLLs from IcarusBin: put it on this process's PATH only
if ($IcarusBin) { $env:PATH = "$IcarusBin;$env:PATH" }
Push-Location $PSScriptRoot
try {
    $iv  = if ($IcarusBin) { Join-Path $IcarusBin "iverilog.exe" } else { "iverilog" }
    $vvp = if ($IcarusBin) { Join-Path $IcarusBin "vvp.exe" } else { "vvp" }
    # tb_tcp_engine.v supplies the ROM path. Passing the same quoted string as a
    # native argument loses its quotes under Windows PowerShell 5.1.
    $defs = @()
    if ($Dump) { $defs += "-DDUMP" }
    & $iv -g2005 -Wall @defs -o tb_tcp_engine.vvp ..\rtl\tcp_engine.v tb_tcp_engine.v
    if ($LASTEXITCODE -ne 0) { throw "iverilog failed" }
    $out = & $vvp -n tb_tcp_engine.vvp 2>&1 | Tee-Object -FilePath tb_tcp_engine.log
    if (-not ($out | Select-String -SimpleMatch "-> PASS")) { Write-Host "FAILED - see tb_tcp_engine.log"; exit 1 }
    Write-Host "PASS"
} finally { Pop-Location }
