param([ValidateSet('vendor','refresh250ms','sram_erase','vendor_direct')] [string] $Variant = 'refresh250ms', [string] $Port = 'COM23', [switch] $RecoveryOnly, [ValidateRange(1,1000)] [int] $Khz = 500, [string] $PlanPath = '', [switch] $CpuDiagnostics, [string] $CpuProbeBuildDir = '', [switch] $EbrSmoke, [switch] $EbrByteEnableTest, [switch] $CpuProbeInitOnly, [switch] $PreparePhy)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Numerics
if (-not $PlanPath) { $PlanPath = Join-Path $PSScriptRoot "plan_$Variant.json" }
$plan = Get-Content $PlanPath -Raw | ConvertFrom-Json
$probeWords = @(); $probeHashes = @{}
if ($CpuProbeBuildDir) {
    $CpuProbeBuildDir = (Resolve-Path $CpuProbeBuildDir).Path
    foreach ($bank in @('', 'b')) {
        $depth = if ($bank) { 2048 } else { 4096 }
        $lanes = @()
        foreach ($lane in 0..3) {
            $file = Join-Path $CpuProbeBuildDir "fw_lane${lane}${bank}.hex"
            $values = [IO.File]::ReadAllLines($file)
            if ($values.Count -ne $depth -or @($values | Where-Object { $_ -notmatch '^[0-9a-fA-F]{2}$' }).Count) { throw "Invalid lane file $file" }
            $lanes += ,$values
            $probeHashes[(Split-Path $file -Leaf)] = (Get-FileHash $file -Algorithm SHA256).Hash.ToLower()
        }
        for ($i=0; $i -lt $depth; $i++) { $probeWords += ($lanes[3][$i]+$lanes[2][$i]+$lanes[1][$i]+$lanes[0][$i]).ToLower() }
    }
}
$directory = Join-Path $PSScriptRoot ("hardware_{0}_{1}" -f $Variant, (Get-Date).ToUniversalTime().ToString('HHmmss'))
New-Item -ItemType Directory $directory | Out-Null
$serial = New-Object System.IO.Ports.SerialPort $Port,115200,None,8,one
$serial.ReadTimeout = 15000; $serial.WriteTimeout = 15000
$serial.DtrEnable = $true; $serial.RtsEnable = $true
$log = New-Object IO.StreamWriter (Join-Path $directory 'transport.jsonl'),$false,([Text.UTF8Encoding]::new($false))
$log.AutoFlush = $true
$result = [ordered]@{ started_utc=[DateTimeOffset]::UtcNow.ToString('o'); variant=$Variant; khz=$Khz; check=$plan.check; persistent_writes=$false; executed=0; done=$false; factory_restored=$false }
function Send-Command([string] $Text, [string] $EndKind = '') {
    $serial.WriteLine($Text)
    do {
        $line = $serial.ReadLine()
        $reply = $line | ConvertFrom-Json
        $log.WriteLine((@{ utc=[DateTimeOffset]::UtcNow.ToString('o'); command=$Text; response=$reply } | ConvertTo-Json -Depth 8 -Compress))
        if ($reply.error) { throw "Bridge error on ${Text}: $line" }
    } while ($EndKind -and $reply.kind -ne $EndKind)
    return $reply
}
function Cycle-Power {
    $off = Send-Command 'Q 0'; if ($off.on -ne $false) { throw 'Power OFF failed' }
    Start-Sleep -Seconds 1
    $on = Send-Command 'Q 1'; if ($on.on -ne $true) { throw 'Power ON failed' }
    Start-Sleep -Seconds 3
}
function Halt-And-Check-Factory {
    $halt = Send-Command 'h' 'halted'; if (-not $halt.success) { throw 'MCU halt failed' }
    [void](Send-Command 'J F 100')
    for ($i = 0; $i -lt 8; $i++) {
        [void](Send-Command 'J S RESET')
        $capture = Send-Command 'J I 8 e0'
        $id = Send-Command 'J D 32 0'
        [void](Send-Command 'J I 8 3c')
        $status = Send-Command 'J D 32 0'
        if (([Convert]::ToUInt32($capture.tdo,16) -band 3) -ne 1 -or $id.tdo -ne '0c1307fd' -or $status.tdo -ne '00234180') {
            throw "Factory mismatch: id=$($id.tdo), status=$($status.tdo)"
        }
    }
}
function Set-Probe-Address([int] $Address) {
    if ($Address -lt 0 -or $Address -ge 6144) { throw 'Code probe address outside 24 KiB SRAM' }
    $reply = Send-Command ('W 0042 {0:x4}' -f $Address)
    if (-not $reply.ok) { throw 'Code probe address write failed' }
}
function Read-Probe-Word([int] $Address) {
    Set-Probe-Address $Address
    $reply = Send-Command 'R 0044 4'
    if (-not $reply.ok) { throw 'Code probe read failed' }
    return $reply.hex
}
function Run-Code-Probe {
    $result.code_probe = [ordered]@{ lane_hashes=$probeHashes; init_only=[bool]$CpuProbeInitOnly; initial=@(); write_test_passed=$false; uploaded_words=0; verified_words=0; released=$false }
    $hold = Send-Command 'R 003c 4'
    if (-not $hold.ok -or $hold.hex -ne '00000001') { throw 'Probe image must start with CPU held in reset' }
    Set-Probe-Address 4660
    $result.code_probe.address_register = Send-Command 'R 0040 4'
    if ($result.code_probe.address_register.hex -ne '00001234') { throw 'SPI probe address register write/read failed (before EBR access)' }
    foreach ($address in @(0,1,2,3,7,4095,4096,4463,6143)) {
        $actual = Read-Probe-Word $address
        $result.code_probe.initial += @{ address=$address; actual=$actual; expected=$probeWords[$address] }
    }
    # Research: release the JTAG test logic before exercising user EBR ports.
    [void](Send-Command 'J S RESET')
    [void](Send-Command 'J I 8 ff')
    [void](Send-Command 'J R 400 0')
    [void](Send-Command 'J X')
    $result.code_probe.after_tap_reset = @()
    foreach ($address in @(0,1,2,3,7,4095,4096,4463,6143)) {
        $actual = Read-Probe-Word $address
        $result.code_probe.after_tap_reset += @{ address=$address; actual=$actual; expected=$probeWords[$address] }
    }
    $old = $result.code_probe.initial[0].actual
    Set-Probe-Address 0
    [void](Send-Command 'W 0048 a5c39e71')
    $result.code_probe.address_after_word_write = Send-Command 'R 0040 4'
    if ($result.code_probe.address_after_word_write.hex -ne '00000001') { throw 'Code probe address auto-increment failed' }
    $roundtrip = Read-Probe-Word 0
    $result.code_probe.write_test_actual = $roundtrip
    $result.code_probe.write_test_passed = ($roundtrip -eq 'a5c39e71')
    Set-Probe-Address 0
    [void](Send-Command ('W 0048 ' + $old))
    if (-not $result.code_probe.write_test_passed) { throw 'Code EBR write/read failed while CPU held' }
    Set-Probe-Address 0
    if (-not $CpuProbeInitOnly) { foreach ($word in $probeWords) {
        $reply = Send-Command ('W 0048 ' + $word)
        if (-not $reply.ok) { throw 'Code SRAM write failed' }
        $result.code_probe.uploaded_words++
        if ($result.code_probe.uploaded_words % 512 -eq 0) { Write-Output "CPU SRAM uploaded $($result.code_probe.uploaded_words)/6144 words" }
    }
    }
    for ($address=0; $address -lt 6144; $address++) {
        $actual = Read-Probe-Word $address
        if ($actual -ne $probeWords[$address]) { throw ('Code SRAM mismatch at word {0:x}: {1} != {2}' -f $address,$actual,$probeWords[$address]) }
        $result.code_probe.verified_words++
        if ($result.code_probe.verified_words % 512 -eq 0) { Write-Output "CPU SRAM verified $($result.code_probe.verified_words)/6144 words" }
    }
    # Precharge word zero before reset release: the original core leaves mem_valid
    # asserted during reset, so mem_ready may otherwise acknowledge the old probe word.
    $result.code_probe.release_word = Read-Probe-Word 0
    if ($result.code_probe.release_word -ne $probeWords[0]) { throw 'Code word zero not ready before CPU release' }
    [void](Send-Command 'W 003f 00')
    $released = Send-Command 'R 003c 4'
    $result.code_probe.released = ($released.ok -and $released.hex -eq '00000000')
    if (-not $result.code_probe.released) { throw 'CPU probe release failed' }
    Start-Sleep -Milliseconds 250
}
function Run-Ebr-Smoke {
    $result.ebr_smoke = [ordered]@{ passed=$false; reads=@() }
    [void](Send-Command 'W 001f 5a')
    $result.ebr_smoke.scratch = Send-Command 'R 001c 4'
    if ($result.ebr_smoke.scratch.hex -ne '0000005a') { throw 'Smoke scratch register failed' }
    if ($EbrByteEnableTest) {
        [void](Send-Command 'W 001f 00'); [void](Send-Command 'W 0012 0000')
        $disabled0 = Send-Command 'R 0018 4'
        [void](Send-Command 'W 001f 03')
        $enabled0 = Send-Command 'R 0018 4'
        [void](Send-Command 'W 001f 00'); [void](Send-Command 'W 0012 0001')
        $disabled1 = Send-Command 'R 0018 4'
        [void](Send-Command 'W 001f 03')
        $enabled1 = Send-Command 'R 0018 4'
        $result.ebr_smoke.byte_enable_reads = @{ disabled0=$disabled0.hex; enabled0=$enabled0.hex; disabled1=$disabled1.hex; enabled1=$enabled1.hex }
    }
    $matches = 0
    foreach ($address in @(0,1,2,7,255,256,511,512,1023)) {
        [void](Send-Command ('W 0012 {0:x4}' -f $address))
        $q8 = Send-Command 'R 0014 4'
        $q18 = Send-Command 'R 0018 4'
        $expected8 = '{0:x8}' -f (($address -band 255) -bxor 165)
        $expected18 = switch ($address -band 511) { 0 {'000155aa'} 1 {'0002aa55'} default {'00000000'} }
        $result.ebr_smoke.reads += @{ address=$address; q8=$q8.hex; expected8=$expected8; q18=$q18.hex; expected18=$expected18 }
        if ($q8.hex -eq $expected8 -and $q18.hex -eq $expected18) { $matches++ }
    }
    [void](Send-Command 'W 0012 0000')
    [void](Send-Command 'W 0017 c7')
    [void](Send-Command 'W 001b 3c')
    $result.ebr_smoke.write8 = Send-Command 'R 0014 4'
    $result.ebr_smoke.write18 = Send-Command 'R 0018 4'
    $result.ebr_smoke.passed = ($matches -eq 9 -and $result.ebr_smoke.write8.hex -eq '000000c7' -and $result.ebr_smoke.write18.hex -eq '00003c3c')
    Write-Output ('EBR_SMOKE ' + ($result.ebr_smoke | ConvertTo-Json -Depth 6 -Compress))
}
try {
    $serial.Open(); Start-Sleep -Milliseconds 150; $serial.DiscardInBuffer()
    $result.bridge = Send-Command '?'
    if ($result.bridge.version -ne 'rebuild-6.2' -or $result.bridge.power_gpio -ne 14 -or -not $result.bridge.jtag_pause_end) { throw 'Unexpected bridge' }
    if (-not $RecoveryOnly) {
    Cycle-Power
    Halt-And-Check-Factory
    [void](Send-Command "J F $Khz")
    Write-Output "Factory verified; running $Variant in SRAM at $Khz kHz"
    foreach ($item in $plan.commands) {
        $reply = Send-Command $item.text
        if ($item.state -and ($reply.state -ne $item.state -or $reply.bits -ne $item.bits)) { throw "Scan response mismatch: $($item.text.Substring(0,20))" }
        if ($item.operation -eq 'SIR' -and ([Convert]::ToUInt32($reply.tdo,16) -band 3) -ne 1) { throw 'Bad IR capture' }
        if ($null -ne $item.tdo) {
            $actual = [Numerics.BigInteger]::Parse(('0' + $reply.tdo), [Globalization.NumberStyles]::AllowHexSpecifier)
            $expected = [Numerics.BigInteger]::Parse(('0' + $item.tdo), [Globalization.NumberStyles]::AllowHexSpecifier)
            $maskText = if ($null -ne $item.mask) { $item.mask } else { ('f' * [int][Math]::Ceiling($item.bits / 4)) }
            $mask = [Numerics.BigInteger]::Parse(('0' + $maskText), [Globalization.NumberStyles]::AllowHexSpecifier)
            if ([Numerics.BigInteger]::op_BitwiseAnd([Numerics.BigInteger]::op_ExclusiveOr($actual, $expected), $mask) -ne 0) {
                throw "TDO mismatch at command $($result.executed): $($item.text.Substring(0,[Math]::Min(30,$item.text.Length)))"
            }
        }
        $result.executed++
        if ($result.executed % 250 -eq 0) { Write-Output "$($result.executed) commands" }
    }
    [void](Send-Command 'J I 8 3c')
    $status = Send-Command 'J D 32 0'
    $result.status = $status.tdo
    $result.done = ([Convert]::ToUInt32($status.tdo,16) -band 256) -ne 0
    Write-Output "RESULT $Variant STATUS=$($result.status) DONE=$($result.done)"
    if ($result.done) {
        # PLL lock + the top-level reset counter need time after PROGRAM DONE.
        Start-Sleep -Milliseconds 250
        $result.identity = Send-Command 'R 0000 12'
        if ($EbrSmoke) { Run-Ebr-Smoke } else {
        if ($CpuProbeBuildDir) { Run-Code-Probe }
        $result.cpu_restarts_before = Send-Command 'R 002c 4'
        Start-Sleep -Seconds 2
        $result.cpu_restarts_after = Send-Command 'R 002c 4'
        if ($CpuDiagnostics) {
            $result.cpu_diagnostics = Send-Command 'R 0030 12'
            Write-Output ("CPU_DIAGNOSTICS " + ($result.cpu_diagnostics | ConvertTo-Json -Compress))
        }
        $result.hostname = Send-Command 'R 0108 32'
        $hostHex = $result.hostname.hex
        $hostBytes = for ($b = 0; $b -lt $hostHex.Length; $b += 2) { [Convert]::ToByte($hostHex.Substring($b,2),16) }
        $hostname = [Text.Encoding]::ASCII.GetString([byte[]]$hostBytes).TrimEnd([char]0)
        $result.cpu_gate_passed = ($result.identity.hex.StartsWith('4d524231') -and $hostname -eq 'MRV308_Rebuild' -and $result.cpu_restarts_before.hex -eq '00000000' -and $result.cpu_restarts_after.hex -eq '00000000')
        $result.phy_clock = Send-Command 'j 2 a43 19'
        if ($PreparePhy) {
            # Match the release SDC / manifest mode, as host/rebuild_bridge.py bringup does.
            # Preserve every unrelated bit. These MDIO writes are volatile.
            $tx = Send-Command 'j 2 d08 11'; $rx = Send-Command 'j 2 d08 15'
            if (-not $tx.success -or -not $rx.success) { throw 'PHY timing mode read failed' }
            $result.phy_before = @{ tx=$tx; rx=$rx }
            $txValue = [Convert]::ToUInt32($tx.after,16) -bor 256
            $rxValue = [Convert]::ToUInt32($rx.after,16) -band 65527
            if ($txValue -ne [Convert]::ToUInt32($tx.after,16)) { $result.phy_prepare_tx = Send-Command ('j 2 d08 11 {0:x4}' -f $txValue) }
            if ($rxValue -ne [Convert]::ToUInt32($rx.after,16)) { $result.phy_prepare_rx = Send-Command ('j 2 d08 15 {0:x4}' -f $rxValue) }
        }
        $result.phy_tx_delay = Send-Command 'j 2 d08 11'
        $result.phy_rx_delay = Send-Command 'j 2 d08 15'
        if ($PreparePhy) {
            $result.phy_mode_matched = ($result.phy_tx_delay.success -and $result.phy_rx_delay.success -and
                (([Convert]::ToUInt32($result.phy_tx_delay.after,16) -band 256) -eq 256) -and
                (([Convert]::ToUInt32($result.phy_rx_delay.after,16) -band 8) -eq 0))
            if (-not $result.phy_mode_matched) { throw 'PHY timing mode verification failed' }
        }
        $result.phy_link = Send-Command 'j 2 a43 1a'
        $result.mac_before = Send-Command 'R 0100 6'
        [void](Send-Command 'W 0100 02aa12345678')
        $result.mac_roundtrip = Send-Command 'R 0100 6'
        [void](Send-Command ("W 0100 " + $result.mac_before.hex))
        $result.mac_restored = Send-Command 'R 0100 6'
        $result.cpu_gate_passed = ($result.cpu_gate_passed -and $result.mac_roundtrip.hex -eq '02aa12345678' -and $result.mac_restored.hex -eq $result.mac_before.hex)
        Write-Output ("IDENTITY " + ($result.identity | ConvertTo-Json -Compress))
        Write-Output ("HOSTNAME " + ($result.hostname | ConvertTo-Json -Compress))
        }
    }
    }
} catch {
    $result.error = $_.Exception.ToString()
    Write-Output "EXPERIMENT FAILED: $($result.error)"
} finally {
    if ($serial.IsOpen) {
        try { Cycle-Power; Halt-And-Check-Factory; $result.factory_restored = $true }
        catch { $result.restore_error = $_.Exception.ToString() }
        try { [void](Send-Command 'J X') } catch { $result.jtag_release_error = $_.Exception.ToString() }
        try { $result.release = Send-Command 'z' 'released'; Start-Sleep -Seconds 3; $result.final_bridge = Send-Command '?'; $result.final_power = Send-Command 'Q ?' }
        catch { $result.release_error = $_.Exception.ToString() }
        $serial.Close()
    }
    $serial.Dispose(); $log.Dispose()
    $result | ConvertTo-Json -Depth 12 | Set-Content -Encoding utf8 (Join-Path $directory 'result.json')
    Write-Output "SAVED $directory; factory_restored=$($result.factory_restored)"
}
$gatePassed = if ($EbrSmoke) { $result.ebr_smoke.passed } else { $result.cpu_gate_passed }
if ($result.error -or -not $result.factory_restored -or (-not $RecoveryOnly -and (-not $result.done -or $result.status -ne '002341a0' -or -not $gatePassed))) { exit 1 }
