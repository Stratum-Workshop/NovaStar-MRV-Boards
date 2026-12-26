<#
Compile and run tb_rv32_core.v (soft CPU, docs/01 §8.5) with Icarus Verilog.

  .\run_rv32_core.ps1 -IcarusBin ..\..\tools\msys2\ucrt64\bin
  .\run_rv32_core.ps1 -IcarusBin <bin> -Dump
Exit code 0 only if the testbench prints PASS. 2026-12-04: PASS (24306 checks; three injected
core bugs - SLTU, SH strobes, SRA fill - each caught within 30 instructions).
#>
param([string] $IcarusBin = "", [switch] $Dump)
$ErrorActionPreference = "Stop"
# ivlpp/ivl (lib\ivl) load the runtime DLLs from IcarusBin: put it on this process's PATH only
if ($IcarusBin) { $env:PATH = "$IcarusBin;$env:PATH" }
Push-Location $PSScriptRoot
try {
    $iv  = if ($IcarusBin) { Join-Path $IcarusBin "iverilog.exe" } else { "iverilog" }
    $vvp = if ($IcarusBin) { Join-Path $IcarusBin "vvp.exe" } else { "vvp" }
    $defs = @(); if ($Dump) { $defs += "-DDUMP" }
    & $iv -g2005 -Wall @defs -o tb_rv32_core.vvp ..\rtl\rv32_core.v tb_rv32_core.v
    if ($LASTEXITCODE -ne 0) { throw "iverilog failed" }
    $out = & $vvp -n tb_rv32_core.vvp 2>&1 | Tee-Object -FilePath tb_rv32_core.log
    if (-not ($out | Select-String -SimpleMatch "-> PASS")) { Write-Host "FAILED - see tb_rv32_core.log"; exit 1 }
    & $iv -g2005 -s tb_rv32_reset -o tb_rv32_reset.vvp ..\rtl\rv32_core.v tb_rv32_reset.v
    if ($LASTEXITCODE -ne 0) { throw "reset regression compile failed" }
    $resetOut = & $vvp -n tb_rv32_reset.vvp 2>&1 | Tee-Object -FilePath tb_rv32_reset.log
    if (-not ($resetOut | Select-String -SimpleMatch "-> PASS")) { Write-Host "FAILED - see tb_rv32_reset.log"; exit 1 }
    Write-Host "PASS"
} finally { Pop-Location }
