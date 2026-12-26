<#
Compile and run tb_fast_path.v with Icarus Verilog (2026-12-04: PASS with Icarus 13.0 from tools\msys2\ucrt64\bin).

  .\run_fast_path.ps1                          # iverilog/vvp from PATH
  .\run_fast_path.ps1 -IcarusBin C:\iverilog\bin -Dump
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
    $defs = @()
    if ($Dump) { $defs += "-DDUMP" }
    & $iv -g2005 -Wall @defs -o tb_fast_path.vvp ..\rtl\fast_path.v ..\rtl\stream_glue.v tb_fast_path.v
    if ($LASTEXITCODE -ne 0) { throw "iverilog failed" }
    $out = & $vvp -n tb_fast_path.vvp 2>&1 | Tee-Object -FilePath tb_fast_path.log
    if (-not ($out | Select-String -SimpleMatch "-> PASS")) { Write-Host "FAILED - see tb_fast_path.log"; exit 1 }
    Write-Host "PASS"
} finally { Pop-Location }
