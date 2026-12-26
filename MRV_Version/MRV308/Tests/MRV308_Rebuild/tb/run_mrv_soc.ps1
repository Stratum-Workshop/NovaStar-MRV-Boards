<#
Build the soft-CPU firmware, then run tb_mrv_soc.v (mrv_soc + rv32_core + real firmware) in Icarus.

  .\run_mrv_soc.ps1 -IcarusBin ..\..\tools\msys2\ucrt64\bin [-Dump] [-NoFirmwareBuild]
Exit code 0 only if the testbench prints PASS.
#>
param([string] $IcarusBin = "", [switch] $Dump, [switch] $NoFirmwareBuild)
$ErrorActionPreference = "Stop"
if ($IcarusBin) { $env:PATH = "$IcarusBin;$env:PATH" }
Push-Location $PSScriptRoot
try {
    if (-not $NoFirmwareBuild) { & ..\fpga_fw\build.ps1 | Out-Null }
    $iv  = if ($IcarusBin) { Join-Path $IcarusBin "iverilog.exe" } else { "iverilog" }
    $vvp = if ($IcarusBin) { Join-Path $IcarusBin "vvp.exe" } else { "vvp" }
    $defs = @(); if ($Dump) { $defs += "-DDUMP" }
    & $iv -g2005 -Wall @defs -o tb_mrv_soc.vvp ..\rtl\rv32_core.v ..\rtl\mrv_soc.v tb_mrv_soc.v
    if ($LASTEXITCODE -ne 0) { throw "iverilog failed" }
    $out = & $vvp -n tb_mrv_soc.vvp 2>&1 | Tee-Object -FilePath tb_mrv_soc.log
    if (-not ($out | Select-String -SimpleMatch "-> PASS")) { Write-Host "FAILED - see tb_mrv_soc.log"; exit 1 }
    Write-Host ($out | Select-String -SimpleMatch "-> PASS")
} finally { Pop-Location }
