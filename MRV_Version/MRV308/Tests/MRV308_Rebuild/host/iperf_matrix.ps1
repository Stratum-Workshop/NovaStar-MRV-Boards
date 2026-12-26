<#
MRV308_Rebuild - mandatory iperf3 acceptance matrix (TEST-03/06/08, test plan I-1..I-5).
STATUS: written offline 2026-12-03, not run.

Runs the stock iperf3 client against the board, keeps every -J output unchanged,
and records the exact command, client version and route used (TEST-08).

  .\iperf_matrix.ps1 -BoardIp 192.168.1.60 -Iperf C:\tools\iperf3\iperf3.exe
  .\iperf_matrix.ps1 -BoardIp 192.168.1.60 -Iperf ... -UdpSteps 200,400,600,800,900,950,1000
#>
param(
    [Parameter(Mandatory)] [string] $BoardIp,
    [Parameter(Mandatory)] [string] $Iperf,
    [string] $BindIp = "",
    [int]    $Duration = 30,
    [int[]]  $UdpSteps = @(),
    [string] $OutDir = (Join-Path $PSScriptRoot ("..\evidence\" + (Get-Date -Format "yyyy-MM-dd_HHmmss") + "_iperf"))
)
$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force $OutDir | Out-Null

# ---- TEST-08: check the actual path before testing ------------------------------
$route = Find-NetRoute -RemoteIPAddress $BoardIp | Select-Object -First 2
$ifIndex = ($route | Where-Object { $_.InterfaceIndex } | Select-Object -First 1).InterfaceIndex
$adapter = Get-NetAdapter -InterfaceIndex $ifIndex
if ($adapter.InterfaceDescription -match "WireGuard|Wintun|TAP|VPN") {
    throw "Route to $BoardIp goes through '$($adapter.Name)' ($($adapter.InterfaceDescription)). Add the VPN exception for the board's CURRENT address first."
}
$ipIf = Get-NetIPInterface -InterfaceIndex $ifIndex -AddressFamily IPv4
$version = (& $Iperf --version 2>&1 | Out-String).Trim()
$bench = [ordered]@{
    started_utc    = (Get-Date).ToUniversalTime().ToString("o")
    board_ip       = $BoardIp
    iperf_path     = (Resolve-Path $Iperf).Path
    iperf_sha256   = (Get-FileHash $Iperf -Algorithm SHA256).Hash
    iperf_version  = $version
    os             = (Get-CimInstance Win32_OperatingSystem | ForEach-Object { "$($_.Caption) $($_.Version) build $($_.BuildNumber)" })
    adapter        = $adapter.InterfaceDescription
    adapter_name   = $adapter.Name
    link_speed     = $adapter.LinkSpeed
    mtu            = $ipIf.NlMtu
    source_ip      = ($route | Where-Object { $_.IPAddress } | Select-Object -First 1).IPAddress
    bind_ip        = $BindIp
}
$bench | ConvertTo-Json | Set-Content (Join-Path $OutDir "bench.json")

# ---- matrix ------------------------------------------------------------------------
$runs = [System.Collections.Generic.List[object]]::new()
function Add-Run([string]$id, [string[]]$extra) { $runs.Add([pscustomobject]@{ id = $id; args = $extra }) }
Add-Run "I-1_tcp_fwd" @("-P","1","-t","$Duration")
Add-Run "I-2_tcp_rev" @("-P","1","-t","$Duration","-R")
Add-Run "I-3_udp_fwd_100M" @("-u","-b","100M","-l","1400","-t","$Duration")
Add-Run "I-4_udp_rev_100M" @("-u","-b","100M","-l","1400","-t","$Duration","-R")
foreach ($m in $UdpSteps) {
    Add-Run "I-5_udp_fwd_${m}M" @("-u","-b","${m}M","-l","1400","-t","$Duration")
    Add-Run "I-5_udp_rev_${m}M" @("-u","-b","${m}M","-l","1400","-t","$Duration","-R")
}

$summary = foreach ($r in $runs) {
    $cliArgs = @("-c", $BoardIp) + $r.args + @("-J")
    if ($BindIp) { $cliArgs += @("-B", $BindIp) }
    $cmd = "$Iperf " + ($cliArgs -join " ")
    Write-Host "== $($r.id): $cmd"
    $t0 = (Get-Date).ToUniversalTime()
    $out = & $Iperf @cliArgs 2>&1 | Out-String
    $code = $LASTEXITCODE
    $file = Join-Path $OutDir "$($r.id).json"
    Set-Content -Path $file -Value $out -Encoding utf8
    $row = [ordered]@{ id = $r.id; command = $cmd; start_utc = $t0.ToString("o"); exit = $code; file = (Split-Path $file -Leaf) }
    try {
        $j = $out | ConvertFrom-Json
        if ($j.error) { $row.error = $j.error }
        $e = $j.end
        if ($e.sum_sent)     { $row.sent_mbps = [math]::Round($e.sum_sent.bits_per_second / 1e6, 1); $row.retransmits = $e.sum_sent.retransmits }
        if ($e.sum_received) { $row.recv_mbps = [math]::Round($e.sum_received.bits_per_second / 1e6, 1) }
        if ($e.sum)          { $row.udp_mbps = [math]::Round($e.sum.bits_per_second / 1e6, 1); $row.jitter_ms = $e.sum.jitter_ms
                               $row.lost = $e.sum.lost_packets; $row.packets = $e.sum.packets; $row.lost_pct = $e.sum.lost_percent }
    } catch { $row.error = "output is not JSON: $($_.Exception.Message)" }
    [pscustomobject]$row
}
$summary | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $OutDir "summary.json")
$summary | Format-Table id, exit, sent_mbps, recv_mbps, udp_mbps, lost_pct, jitter_ms, retransmits, error -AutoSize
Write-Host "Raw -J outputs and bench record: $OutDir"
