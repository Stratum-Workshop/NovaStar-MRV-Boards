<# Generate and validate the manufacturer's full SRAM + EBR SVF. No board I/O.
   -Python selects a Python 3 interpreter; validation does not need pyserial. #>
param(
    [Parameter(Mandatory=$true)] [string] $BuildDir,
    [Parameter(Mandatory=$true)] [string] $OutDir,
    [string] $Python = 'python',
    [string] $Cable = ''
)
$ErrorActionPreference = 'Stop'
if (-not $Cable) { $Cable = Join-Path $PSScriptRoot '..\..\..\..\..\Apps\HQFPGA\build\hqdnload\cable.exe' }
$BuildDir = (Resolve-Path $BuildDir).Path
$Cable = (Resolve-Path $Cable).Path
$recordPath = Join-Path $BuildDir 'build_record.json'
$record = Get-Content $recordPath -Raw | ConvertFrom-Json
$bit = Join-Path $BuildDir 'mrv308_rebuild.bit'
if ((Get-FileHash $bit -Algorithm SHA256).Hash.ToLower() -ne $record.ascii_bit_sha256) { throw 'ASCII .bit differs from build record' }
New-Item -ItemType Directory -Force $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path
$copy = Join-Path $OutDir 'mrv308_rebuild_direct.bit'
$svf = Join-Path $OutDir 'mrv308_rebuild_direct.svf'
if ((Test-Path $copy) -or (Test-Path $svf)) { throw 'Choose a new output directory; conversion artifacts already exist' }
Copy-Item -LiteralPath $bit -Destination $copy
Push-Location (Split-Path $Cable)
try { & $Cable --CovertFile $copy --bit2BurstAndsvf --out normal --model SL12K *> (Join-Path $OutDir 'converter.log') }
finally { Pop-Location }
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $svf)) { throw 'Manufacturer conversion failed; see converter.log' }
& $Python -I (Join-Path $PSScriptRoot 'jtag_host.py') validate-direct --svf $svf --bit $bit --record $recordPath
if ($LASTEXITCODE -ne 0) { throw 'Direct SVF validation failed; do not program it' }
$provenance = [ordered]@{
    build_record = $recordPath; build_id = $record.build_id
    ascii_bit_sha256 = $record.ascii_bit_sha256
    direct_svf = $svf; direct_svf_sha256 = (Get-FileHash $svf -Algorithm SHA256).Hash.ToLower()
    converter = $Cable; converter_sha256 = (Get-FileHash $Cable -Algorithm SHA256).Hash.ToLower()
    persistent_writes = $false
}
[IO.File]::WriteAllText((Join-Path $OutDir 'direct_provenance.json'), ($provenance | ConvertTo-Json -Depth 6), [Text.UTF8Encoding]::new($false))
Write-Output "Validated full SRAM/EBR SVF: $svf"
