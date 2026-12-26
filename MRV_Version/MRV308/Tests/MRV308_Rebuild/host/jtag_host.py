"""MRV308 Pico bridge JTAG transport, the verified board's SVF subset and the burst load.

Hardware-verified 2026-12-04 with bridge-6.0 (probe, readback, svf: the row SVF of
xist_bit2svf). Burst added 2026-12-05 for audit 07 finding 2; 2026-12-14 board attempts
with rebuild-6.2 still end in DONE=0 (evidence/test_run_2026-12-14_175816):

  direct / validate-direct  cable.exe --out normal: full row programming + F6/B2 EBR words,
                            checked against the ASCII .bit. The default clean profile removes
                            the failing startup burst. 2026-12-15: clean DONE=1 and full row
                            readback verified; CPU/hostname acceptance still fails.

  burst / validate-burst  play HqFPGA's xist_bit2burstsvf output (LSC_BITSTREAM_BURST 0x7A, every
                          .bit line from line 16 - configuration rows AND EBR initialisation - in
                          one continuous DR shift through Pause-DR). Needs bridge-6.1 (scan end
                          state "P"). The SVF is cross-checked line by line against the ASCII .bit
                          before anything is sent, and DONE (STATUS 0x3C bit 8) is required after.
  svf                     now refuses an image whose build record shows EBR initialisation lines
                          (the row SVF drops them: RAM-backed registers would read zero) unless
                          --configuration-only is given, and needs --record or that flag.

All loads are SRAM (volatile) configuration: nothing here writes the FPGA's or the board's Flash.
"""
import argparse
import datetime
import hashlib
import json
import re
import sys
import time
from pathlib import Path

B = Path(__file__).parent
EXPECTED_ID = 0x0C1307FD
# bridge-6.x: pico_jtag/ (verified baseline + JTAG); rebuild-6.1: pico_bridge6/ (GD32 halt,
# PA4 SPI, MDIO) with the same jtag_extra.inc, for the volatile run with rebuild_bridge.py
BRIDGE_VERSIONS = ('bridge-6.0', 'bridge-6.1', 'bridge-6.2', 'rebuild-6.1', 'rebuild-6.2')
# SIR sequence xist_bit2burstsvf emits (HqFPGA 3.0.5): IDCODE, ISC enable/disable preamble, the
# burst, ISC disable, bypass. Any other instruction (Flash, erase, program) is refused.
BURST_IR_SEQUENCE = [0xE0, 0xC6, 0x26, 0x79, 0x79, 0xC6, 0x7A, 0x26, 0xFF]
EBR_LINE_BITS = 512


class Bridge:
    def __init__(self, log, port=None, need_pause=False):
        import serial
        from serial.tools.list_ports import comports
        ports = [p.device for p in comports() if p.vid == 0x2e8a]
        if port is None:
            assert len(ports) == 1, ports
            port = ports[0]
        self.log = open(log, 'a', encoding='utf-8')
        self.s = serial.Serial(port, 115200, timeout=15, write_timeout=15)
        self.s.reset_input_buffer()
        self.info = self.cmd('?')
        assert self.info.get('version') in BRIDGE_VERSIONS, self.info
        if need_pause:
            assert self.info.get('version') != 'bridge-6.0' and self.info.get('jtag_pause_end'), \
                ('burst load needs bridge-6.1 or rebuild-6.1 (scan end state P)', self.info)

    def close(self):
        self.s.close()
        self.log.close()

    def cmd(self, text, endkind=None):
        self.s.write((text + '\n').encode('ascii'))
        while True:
            line = self.s.readline()
            if not line:
                raise TimeoutError(text[:80])
            reply = json.loads(line)
            self.log.write(json.dumps({'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
                                       'command': text, 'response': reply}) + '\n')
            self.log.flush()
            if 'error' in reply:
                raise RuntimeError(reply)
            if endkind is None or reply.get('kind')==endkind:
                return reply

    def scan(self, ir, count, value, pause=False):
        assert 1 <= count <= 4096 and 0 <= value < (1 << count)
        reply = self.cmd('J {} {} {:x}{}'.format('I' if ir else 'D', count, value, ' P' if pause else ''))
        assert reply['kind'] == 'jtag_scan' and reply['bits'] == count and reply['ir'] == ir
        expected = ('IRPAUSE' if ir else 'DRPAUSE') if pause else 'IDLE'
        assert reply.get('state', expected) == expected, ('scan end state', reply, expected)
        return int(reply['tdo'], 16)

    def ir(self, value):
        return self.scan(True, 8, value)

    def dr(self, count, value=0):
        return self.scan(False, count, value)

    def run(self, cycles=400, us=0):
        return self.cmd('J R {} {}'.format(cycles, us))

    def state(self, name):
        return self.cmd('J S ' + name)

    def frequency(self, khz):
        return self.cmd('J F ' + str(khz))

    def reg(self, opcode, count=32):
        self.ir(opcode)
        return self.dr(count)


def probe(bridge):
    result = {'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'bridge': bridge.info, 'passive': bridge.cmd('J P'), 'speeds': []}
    try:
        for khz in [10, 100, 500, 1000]:
            bridge.frequency(khz)
            checks = []
            for _ in range(8):
                bridge.state('RESET')
                capture = bridge.ir(0xe0)
                ident = bridge.dr(32)
                assert capture & 3 == 1, ('IR capture', capture, khz)
                assert ident == EXPECTED_ID, ('IDCODE', hex(ident), khz)
                checks.append({'ir_capture': '{:02x}'.format(capture), 'idcode': '{:08x}'.format(ident)})
            bridge.ir(0xff)
            for pattern in [0, 0xffffffff, 0xa5a55a5a, 0x01234567]:
                returned = bridge.dr(33, pattern)
                assert returned == pattern << 1, ('BYPASS', hex(pattern), hex(returned))
            status = bridge.reg(0x3c)
            result['speeds'].append({'requested_khz': khz, 'id_checks': checks,
                                     'bypass_patterns_passed': 4, 'status': '{:08x}'.format(status),
                                     'done': bool(status & 0x100)})
            print('PASS {} kHz: 8 IDCODE reads, IR capture and 4 BYPASS patterns; STATUS={:08x}'.format(khz, status), flush=True)
        result['success'] = True
    finally:
        bridge.ir(0xff)
        bridge.state('IDLE')
        bridge.cmd('J X')
        (B/'jtag_probe.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    return result


def readback(bridge, output, isc=True):
    assert not output.exists(), output
    bridge.frequency(500)
    bridge.state('RESET')
    ident = bridge.reg(0xe0)
    assert ident == EXPECTED_ID
    status_before = bridge.reg(0x3c)
    assert status_before & 0x100, ('DONE clear', hex(status_before))
    result = {'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(), 'idcode': '{:08x}'.format(ident),
              'status_before': '{:08x}'.format(status_before), 'isc': isc}
    rows = []
    try:
        if isc:
            bridge.ir(0xc6)
            bridge.dr(8)
            bridge.run()
            control = bridge.reg(0x20)
            result['control_isc'] = '{:08x}'.format(control)
            assert control == 0x40000000, ('Unexpected ISC control; fresh power cycle needed', hex(control))
        bridge.ir(0x46)
        bridge.dr(8)
        bridge.run()
        bridge.ir(0x6a)
        bridge.run()
        for n in range(1125):
            rows.append(bridge.dr(2376))
            bridge.run()
            if n % 125 == 0 or n == 1124:
                print('READ {}/1125'.format(n+1), flush=True)
        raw = b''.join(r.to_bytes(297, 'little') for r in rows)
        output.write_bytes(raw)
        output.with_suffix('.txt').write_text(''.join('{:0594x}\n'.format(r) for r in rows), encoding='ascii')
        result.update(rows=len(rows), bits_per_row=2376, bytes=len(raw), sha256=hashlib.sha256(raw).hexdigest(),
                      nonzero_bytes=sum(v != 0 for v in raw))
    finally:
        if isc:
            bridge.ir(0x26)
            bridge.run()
        result['status_after'] = '{:08x}'.format(bridge.reg(0x3c))
        bridge.ir(0xff)
        bridge.cmd('J X')
        output.with_suffix('.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    print(json.dumps(result, indent=2), flush=True)
    return result


def parse_svf(path):
    text = re.sub(r'!.*', '', path.read_text(encoding='utf-8-sig'))
    assert not text.split(';')[-1].strip(), 'Unterminated SVF command'
    result = []
    last_ir = None
    allowed = {0xe0,0xc6,0xf0,0x22,0x20,0x0e,0x24,0x46,0x82,0x6a,0x5e,0x26,0xff,0x3c}
    for raw in text.split(';'):
        fields = raw.split()
        if not fields:
            continue
        op = fields[0].upper()
        if op in ['ENDIR','ENDDR']:
            assert fields[1:] == ['IDLE'], raw
            result.append((op,))
        elif op == 'STATE':
            assert len(fields) == 2 and fields[1] in ['IDLE','RESET'], raw
            result.append((op,fields[1]))
        elif op == 'RUNTEST':
            m = re.fullmatch(r'RUNTEST\s+IDLE\s+(\d+)\s+TCK(?:\s+([0-9.Ee+\-]+)\s+SEC)?\s*',raw.strip(),re.I)
            assert m, raw
            cycles = int(m[1]); us = int(float(m[2] or 0)*1e6+0.999999)
            assert cycles <= 2000000 and us <= 10000000
            result.append((op,cycles,us))
        elif op in ['SIR','SDR']:
            count = int(fields[1]); assert 1 <= count <= 4096
            values = dict((a.upper(),int(re.sub(r'\s','',v),16)) for a,v in re.findall(r'(TDI|TDO|MASK)\s*\(([0-9A-Fa-f\s]+)\)',raw,re.I))
            leftovers = re.sub(r'(TDI|TDO|MASK)\s*\([0-9A-Fa-f\s]+\)','',raw,flags=re.I).split()
            assert leftovers == [op,str(count)], raw
            assert 'TDI' in values and all(v < 1<<count for v in values.values()), raw
            if op == 'SIR':
                assert count == 8 and values['TDI'] in allowed, raw
                last_ir = values['TDI']
            elif last_ir == 0x0e:
                assert count == 8 and values['TDI'] == 1, 'Only SRAM erase is allowed'
            elif last_ir == 0x22:
                assert count == 32 and values['TDI'] == 0x40000000, 'Unexpected control write'
            if op=='SDR' and count==2376 and last_ir==0x6a:
                assert 'TDO' in values and values.get('MASK',(1<<count)-1)==(1<<count)-1, 'Full row verification required'
            result.append((op,count,values))
        else:
            raise ValueError('Unsupported SVF command: '+raw[:100])
    return result


def backup_in_isc(bridge, output, commands):
    assert not output.exists(), output
    expected=[];last_ir=None
    for command in commands:
        if command[0]=='SIR':last_ir=command[2]['TDI']
        elif command[0]=='SDR' and last_ir==0x82 and command[1]==2376:
            expected.append(command[2]['TDI'])
    assert len(expected)==1125
    control=bridge.reg(0x20)
    assert control==0x40000000, ('Unexpected ISC control',hex(control))
    bridge.ir(0x46);bridge.dr(8);bridge.run();bridge.ir(0x6a);bridge.run()
    rows=[]
    for n in range(1125):
        rows.append(bridge.dr(2376));bridge.run()
        if (n+1)%125==0:print('PRE-ERASE BACKUP {}/1125'.format(n+1),flush=True)
    raw=b''.join(r.to_bytes(297,'little') for r in rows)
    output.write_bytes(raw)
    result={'utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'rows':len(rows),
            'bits_per_row':2376,'bytes':len(raw),'sha256':hashlib.sha256(raw).hexdigest(),
            'matches_program_source':rows==expected,'matching_rows':sum(a==b for a,b in zip(rows,expected)),
            'read_before_sram_erase':True,'control_isc':'{:08x}'.format(control)}
    output.with_suffix('.json').write_text(json.dumps(result,indent=2),encoding='utf-8')
    print(json.dumps(result,indent=2),flush=True)
    assert rows==expected, 'Live FPGA differs from selected SVF; backup saved, refusing to erase'
    return result


def play_svf(bridge, path, commands, backup=None):
    # Fail on the first TDO mismatch. Never skip a failed row or DONE comparison.
    bridge.frequency(500)
    result = {'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(), 'svf': str(path),
              'svf_sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
              'commands': len(commands), 'executed': 0, 'tdo_comparisons': 0,
              'row_compares': 0, 'row_programs': 0, 'mismatches': 0, 'success': False}
    start = time.monotonic()
    last_ir = None
    try:
        for index, command in enumerate(commands):
            op = command[0]
            if op in ['ENDIR','ENDDR']:
                pass
            elif op == 'STATE':
                bridge.state(command[1])
            elif op == 'RUNTEST':
                bridge.run(command[1],command[2])
            else:
                count,values = command[1:]
                if op=='SIR' and values['TDI']==0x0e and backup is not None:
                    result['pre_erase_backup']=backup_in_isc(bridge,backup,commands)
                if op=='SIR' and values['TDI']==0x5e:
                    assert result['row_programs']==result['row_compares']==1125, 'Full verification required before PROGRAM DONE'
                actual = bridge.scan(op=='SIR',count,values['TDI'])
                if op == 'SIR':
                    last_ir = values['TDI']
                elif last_ir == 0x82 and count == 2376:
                    result['row_programs'] += 1
                if 'TDO' in values:
                    mask = values.get('MASK',(1<<count)-1)
                    result['tdo_comparisons'] += 1
                    if op == 'SDR' and count == 2376 and mask:
                        result['row_compares'] += 1
                    if (actual ^ values['TDO']) & mask:
                        result['mismatches'] += 1
                        result['failure'] = {'command_index':index,'operation':op,'bits':count,
                                             'actual':'{:x}'.format(actual),'expected':'{:x}'.format(values['TDO']),
                                             'mask':'{:x}'.format(mask),'last_ir':'{:02x}'.format(last_ir or 0)}
                        raise AssertionError('SVF TDO mismatch: '+json.dumps(result['failure']))
            result['executed'] = index+1
            if (index+1)%500 == 0 or index+1 == len(commands):
                print('SVF {}/{} programmed={} compared={}'.format(index+1,len(commands),result['row_programs'],result['row_compares']),flush=True)
        result['success'] = True
    finally:
        result['elapsed_seconds'] = time.monotonic()-start
        try:
            if not result['success']:
                bridge.ir(0x26)
                bridge.run()
            result['final_status'] = '{:08x}'.format(bridge.reg(0x3c))
            bridge.ir(0xff)
            bridge.cmd('J X')
        finally:
            (B/'svf_result.json').write_text(json.dumps(result,indent=2),encoding='utf-8')
    print(json.dumps(result,indent=2),flush=True)
    return result


def sha256_file(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def read_bit_lines(path):
    """ASCII .bit (HqFPGA bitgen) -> the bit lines from line 16 on, as '0'/'1' strings.
    Lines 1-14 are the text header, 15 is blank; 16-21 preamble, 22.. configuration rows,
    then EBR initialisation (512-bit lines, if any) and the postamble."""
    lines = Path(path).read_text(encoding='ascii').splitlines()
    assert len(lines) > 22 and not lines[14].strip(), 'not an HqFPGA ASCII .bit (blank line 15 expected)'
    body = [l.strip() for l in lines[15:]]
    while body and not body[-1]:
        body.pop()
    assert body and all(l and set(l) <= {'0', '1'} for l in body), 'ASCII .bit lines must be 0/1 only'
    return body


def bit_line_value(line):
    # the first character of a .bit line is shifted first (LSB of the SVF TDI value)
    return int(line[::-1], 2)


def ebr_init_lines(body):
    rows = len(body[6])
    return sum(1 for l in body[6:] if len(l) == EBR_LINE_BITS and len(l) != rows)


def parse_burst_svf(path):
    """Parse an xist_bit2burstsvf SVF. Returns (commands, data) where every command carries its
    end state and data is the list of (bits, value) shifted under LSC_BITSTREAM_BURST."""
    text = re.sub(r'!.*', '', Path(path).read_text(encoding='utf-8-sig'))
    assert not text.split(';')[-1].strip(), 'Unterminated SVF command'
    commands, data, irs = [], [], []
    endir, enddr, last_ir, in_burst, burst_closed, frequency = 'IDLE', 'IDLE', None, False, False, None
    for raw in text.split(';'):
        fields = raw.split()
        if not fields:
            continue
        op = fields[0].upper()
        if op in ('HDR', 'HIR', 'TDR', 'TIR'):
            assert fields[1:] == ['0'], 'header/trailer bits not supported: ' + raw
        elif op == 'FREQUENCY':
            frequency = float(fields[1])   # the bridge clock is set by --khz (<= 1000 kHz) instead
        elif op == 'ENDIR':
            assert len(fields) == 2 and fields[1].upper() in ('IDLE', 'IRPAUSE'), raw
            endir = fields[1].upper()
        elif op == 'ENDDR':
            assert len(fields) == 2 and fields[1].upper() in ('IDLE', 'DRPAUSE'), raw
            enddr = fields[1].upper()
        elif op == 'STATE':
            assert len(fields) == 2 and fields[1].upper() in ('IDLE', 'RESET') and not in_burst, raw
            commands.append(('STATE', fields[1].upper()))
        elif op == 'RUNTEST':
            m = re.fullmatch(r'RUNTEST\s+IDLE\s+(\d+)\s+TCK(?:\s+([0-9.Ee+\-]+)\s+SEC)?\s*', raw.strip(), re.I)
            assert m, raw
            cycles = int(m[1]); us = int(float(m[2] or 0) * 1e6 + 0.999999)
            assert cycles <= 2000000 and us <= 10000000, raw
            if in_burst:
                in_burst, burst_closed = False, True
            commands.append(('RUNTEST', cycles, us))
        elif op in ('SIR', 'SDR'):
            count = int(fields[1]); assert 1 <= count <= 4096, raw
            values = dict((a.upper(), int(re.sub(r'\s', '', v), 16)) for a, v in
                          re.findall(r'(TDI|TDO|MASK)\s*\(([0-9A-Fa-f\s]+)\)', raw, re.I))
            leftovers = re.sub(r'(TDI|TDO|MASK)\s*\([0-9A-Fa-f\s]+\)', '', raw, flags=re.I).split()
            assert [x.upper() for x in leftovers] == [op, str(count)], raw
            assert 'TDI' in values and all(v < 1 << count for v in values.values()), raw
            if op == 'SIR':
                assert count == 8 and not in_burst, raw
                last_ir = values['TDI']; irs.append(last_ir)
                assert irs == BURST_IR_SEQUENCE[:len(irs)], 'unexpected instruction sequence {}'.format(
                    ['{:02X}'.format(v) for v in irs])
                if last_ir == 0x7A:
                    in_burst = True
                end = endir
            else:
                if last_ir == 0xE0:
                    assert count == 32 and values.get('TDO') == EXPECTED_ID, 'IDCODE check expected: ' + raw
                elif last_ir == 0xC6:
                    assert count == 8 and values['TDI'] == 0 and 'TDO' not in values, raw
                elif last_ir == 0x7A:
                    assert in_burst and not burst_closed, 'burst data after the burst ended: ' + raw[:80]
                    assert set(values) == {'TDI'} and enddr == 'DRPAUSE', 'burst lines must be TDI-only, ENDDR DRPAUSE'
                    data.append((count, values['TDI']))
                else:
                    raise AssertionError('SDR not allowed after IR {:02X}: {}'.format(last_ir or 0, raw[:80]))
                end = enddr
            commands.append((op, count, values, end))
        else:
            raise ValueError('Unsupported SVF command: ' + raw[:100])
    assert irs == BURST_IR_SEQUENCE, 'incomplete instruction sequence'
    assert burst_closed and data, 'no burst data'
    return commands, data, frequency


def check_burst_against_bit(data, body):
    """Every burst SDR must be the matching .bit line from line 16 on; the first one is preceded by
    16 ones (the bitgen hex 'ffff' xist_bit2burstsvf appends). Returns a summary."""
    assert len(data) == len(body), 'burst has {} lines, .bit has {}'.format(len(data), len(body))
    for k, ((count, value), line) in enumerate(zip(data, body)):
        want_count, want = len(line), bit_line_value(line)
        if k == 0:
            want_count, want = want_count + 16, (want << 16) | 0xFFFF
        assert count == want_count and value == want, 'burst line {} differs from .bit line {}'.format(k + 1, k + 16)
    widths = {}
    for line in body:
        widths[len(line)] = widths.get(len(line), 0) + 1
    return {'lines': len(body), 'bits': sum(c for c, _ in data), 'line_widths': widths,
            'ebr_init_lines': ebr_init_lines(body)}


def load_record(path):
    record = json.loads(Path(path).read_text(encoding='utf-8'))
    record['_dir'] = Path(path).parent
    return record


def play_burst(bridge, path, commands, khz=500, check=None, out=None):
    """Play a validated burst SVF. TDO is compared where the SVF gives it (IDCODE); after the
    last command STATUS (0x3C) must show DONE (bit 8). Fails on the first mismatch."""
    assert 1 <= khz <= 1000
    bridge.frequency(khz)
    result = {'utc': datetime.datetime.now(datetime.timezone.utc).isoformat(), 'svf': str(path),
              'svf_sha256': sha256_file(path), 'khz': khz, 'bit_check': check, 'commands': len(commands),
              'executed': 0, 'burst_lines': 0, 'burst_bits': 0, 'tdo_comparisons': 0, 'success': False}
    start = time.monotonic()
    last_ir = None
    try:
        for index, command in enumerate(commands):
            op = command[0]
            if op == 'STATE':
                bridge.state(command[1])
            elif op == 'RUNTEST':
                bridge.run(command[1], command[2])
            else:
                count, values, end = command[1:]
                actual = bridge.scan(op == 'SIR', count, values['TDI'], pause=end.endswith('PAUSE'))
                if op == 'SIR':
                    last_ir = values['TDI']
                elif last_ir == 0x7A:
                    result['burst_lines'] += 1; result['burst_bits'] += count
                    if result['burst_lines'] % 100 == 0:
                        print('BURST {} lines'.format(result['burst_lines']), flush=True)
                if 'TDO' in values:
                    mask = values.get('MASK', (1 << count) - 1)
                    result['tdo_comparisons'] += 1
                    if (actual ^ values['TDO']) & mask:
                        result['failure'] = {'command_index': index, 'operation': op, 'bits': count,
                                             'actual': '{:x}'.format(actual), 'expected': '{:x}'.format(values['TDO'])}
                        raise AssertionError('SVF TDO mismatch: ' + json.dumps(result['failure']))
            result['executed'] = index + 1
        status = bridge.reg(0x3C)
        result['status'] = '{:08x}'.format(status)
        result['done'] = bool(status & 0x100)
        assert result['done'], 'DONE not set after the burst: STATUS={:08x}'.format(status)
        result['success'] = True
    except Exception as exc:
        result['error'] = {'type': type(exc).__name__, 'message': str(exc)}
        raise
    finally:
        result['elapsed_seconds'] = time.monotonic() - start
        cleanup_errors = []
        try:
            if not result['success']:
                bridge.ir(0x26)
                bridge.run()
                result['final_status'] = '{:08x}'.format(bridge.reg(0x3C))
        except Exception as exc:
            cleanup_errors.append({'stage': 'isc_disable_status', 'error': str(exc)})
        try:
            bridge.ir(0xFF)
        except Exception as exc:
            cleanup_errors.append({'stage': 'bypass', 'error': str(exc)})
        try:
            bridge.cmd('J X')
        except Exception as exc:
            cleanup_errors.append({'stage': 'release', 'error': str(exc)})
        completed = result['success']
        if cleanup_errors:
            result['cleanup_errors'] = cleanup_errors
            result['success'] = False
        (out or B / 'burst_result.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
        # A failed cleanup must not hide the original load failure. If loading itself
        # passed, propagate cleanup failure so the caller still restores the board.
        if completed and cleanup_errors:
            raise RuntimeError('Burst cleanup failed: ' + json.dumps(cleanup_errors))
    print(json.dumps(result, indent=2), flush=True)
    print('NOTE: DONE proves configuration, not EBR content. Check on the board: MAGIC/BUILD_ID, '
          'nonzero RAM-backed register defaults, stable cpu_restarts, MAC window round trip.', flush=True)
    return result


def validate_burst(a):
    commands, data, frequency = parse_burst_svf(a.svf)
    bit = a.bit
    if a.record:
        record = load_record(a.record)
        assert record.get('svf_burst_sha256') == sha256_file(a.svf), 'SVF is not the burst SVF of this build record'
        if bit is None:
            bit = record['_dir'] / 'mrv308_rebuild.bit'
        assert record.get('ascii_bit_sha256') in (None, sha256_file(bit)), 'ASCII .bit is not the one of this build record'
    assert bit is not None, 'burst needs --bit (ASCII .bit) or --record: the SVF is checked line by line against it'
    check = check_burst_against_bit(data, read_bit_lines(bit))
    check['bit'] = str(bit); check['bit_sha256'] = sha256_file(bit); check['svf_frequency_hz'] = frequency
    print('VALIDATED burst SVF: {} commands, {} lines / {} bits match the .bit, {} EBR init lines'.format(
        len(commands), check['lines'], check['bits'], check['ebr_init_lines']), flush=True)
    return commands, check


def rows_digest(commands):
    """SHA-256 of the rows programmed after ISC PROGRAM (0x82), lower-case 594-digit hex joined by
    newlines - the same digest run_build.ps1 stores as svf_rows_digest from the vendor row SVF."""
    rows, last_ir = [], None
    for c in commands:
        if c[0] == 'SIR':
            last_ir = c[2]['TDI']
        elif c[0] == 'SDR' and last_ir == 0x82 and c[1] == 2376:
            rows.append('{:0594x}'.format(c[2]['TDI']))
    return hashlib.sha256('\n'.join(rows).encode('ascii')).hexdigest()


def rows_svf_guard(a, commands=None):
    """Audit 07 finding 2: the row SVF (xist_bit2svf) carries no EBR initialisation."""
    if a.record:
        record = load_record(a.record)
        linked = record.get('svf_rows_only_sha256') == sha256_file(a.svf) or \
            (commands is not None and record.get('svf_rows_digest') == rows_digest(commands))
        assert linked, 'SVF is not the row SVF of this build record (file hash and row digest differ)'
        ebr = record.get('bit_ebr_init_lines')
        if ebr == 0:
            return {'record': str(a.record), 'bit_ebr_init_lines': 0, 'configuration_only': False}
        assert a.configuration_only, ('image has {} EBR initialisation lines the row SVF drops; use the burst '
                                      'action, or --configuration-only for a rows-only test'.format(ebr))
        return {'record': str(a.record), 'bit_ebr_init_lines': ebr, 'configuration_only': True}
    assert a.configuration_only, ('svf needs --record (build_record.json, to prove the image has no EBR init) '
                                  'or --configuration-only (rows only; EBR content not loaded)')
    return {'record': None, 'configuration_only': True}


def main():
    p=argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('action',choices=['probe','readback','svf','validate-svf','burst','validate-burst','direct','validate-direct'])
    p.add_argument('--svf',type=Path)
    p.add_argument('--bit',type=Path,help='ASCII .bit for the burst/direct data check')
    p.add_argument('--record',type=Path,help='build_record.json of the image (run_build.ps1)')
    p.add_argument('--configuration-only',action='store_true',
                   help='svf: accept that the row SVF does not load EBR initialisation')
    p.add_argument('--khz',type=int,default=500,help='burst/direct TCK, 1..1000 kHz (bridge limit)')
    p.add_argument('--out',type=Path,default=B/'fpga_pico_readback.bin')
    p.add_argument('--no-isc',action='store_true')
    p.add_argument('--backup-before-erase',type=Path)
    p.add_argument('--port')
    p.add_argument('--log',type=Path,default=B/'jtag_transport.jsonl')
    p.add_argument('--result',type=Path,help='new JSON result path for burst/direct')
    p.add_argument('--direct-profile',choices=['clean','vendor'],default='clean',help='direct: clean removes the failing vendor burst preamble')
    p.add_argument('--plan',type=Path,help='direct: export a validated command plan (no serial connection for validate-direct)')
    a=p.parse_args()
    commands=None
    if a.action in ['direct','validate-direct']:
        sys.path.insert(0, str(B.resolve()))  # also support isolated Python (-I)
        import jtag_direct
        if not a.svf or not (a.bit or a.record):
            p.error('direct requires --svf and --bit or --record')
        bit = a.bit or a.record.parent / 'mrv308_rebuild.bit'
        commands, check = jtag_direct.validate_direct(a.svf, bit, a.record)
        print('VALIDATED direct SRAM/EBR SVF: ' + json.dumps(check), flush=True)
        if a.plan:
            if a.plan.exists():
                p.error('Choose a new --plan path; refusing to overwrite ' + str(a.plan))
            plan = dict(variant='vendor_direct', commands=jtag_direct.prepare_commands(commands,a.direct_profile),
                        check=dict(check,profile=a.direct_profile), persistent_writes=False)
            a.plan.write_text(json.dumps(plan,indent=2),encoding='utf-8')
        if a.action == 'validate-direct':
            return
    if a.action in ['svf','validate-svf']:
        assert a.svf
        commands=parse_svf(a.svf)
        print('VALIDATED {} commands'.format(len(commands)),flush=True)
        guard=rows_svf_guard(a,commands) if a.action=='svf' or a.record or a.configuration_only else None
        if guard: print('EBR guard: '+json.dumps(guard),flush=True)
        if a.action=='validate-svf':return
    if a.action in ['burst','validate-burst']:
        assert a.svf
        commands,check=validate_burst(a)
        if a.action=='validate-burst':return
    if a.backup_before_erase is not None:
        assert not a.backup_before_erase.exists(), 'Choose a new backup path before entering ISC'
    bridge=Bridge(a.log,a.port,need_pause=a.action=='burst')
    try:
        if a.action in ['readback','svf','burst','direct'] and 'halted' in bridge.info and not bridge.info['halted']:
            raise RuntimeError('GD32 is running: use host/rebuild_bridge.py halt before JTAG configuration '
                               'or readback; factory MCU activity corrupts this link')
        if a.action=='probe':probe(bridge)
        elif a.action=='readback':readback(bridge,a.out,not a.no_isc)
        elif a.action=='svf':play_svf(bridge,a.svf,commands,a.backup_before_erase)
        elif a.action=='burst':play_burst(bridge,a.svf,commands,a.khz,check,a.result)
        elif a.action=='direct':jtag_direct.play_direct(bridge,a.svf,commands,check,a.khz,a.result,a.direct_profile)
    finally:
        bridge.close()


if __name__=='__main__':main()
