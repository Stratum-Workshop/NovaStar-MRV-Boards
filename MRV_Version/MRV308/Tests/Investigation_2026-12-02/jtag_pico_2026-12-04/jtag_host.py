"""MRV308 bridge 6.0 JTAG transport and the verified board's SVF subset."""
import argparse
import datetime
import hashlib
import json
import re
import time
from pathlib import Path
import serial
from serial.tools.list_ports import comports

B = Path(__file__).parent
EXPECTED_ID = 0x0C1307FD


class Bridge:
    def __init__(self, log, port=None):
        ports = [p.device for p in comports() if p.vid == 0x2e8a]
        if port is None:
            assert len(ports) == 1, ports
            port = ports[0]
        self.log = open(log, 'a', encoding='utf-8')
        self.s = serial.Serial(port, 115200, timeout=15, write_timeout=15)
        self.s.reset_input_buffer()
        self.info = self.cmd('?')
        assert self.info.get('version') == 'bridge-6.0', self.info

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

    def scan(self, ir, count, value):
        assert 1 <= count <= 4096 and 0 <= value < (1 << count)
        reply = self.cmd('J {} {} {:x}'.format('I' if ir else 'D', count, value))
        assert reply['kind'] == 'jtag_scan' and reply['bits'] == count and reply['ir'] == ir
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


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('action',choices=['probe','readback','svf','validate-svf'])
    p.add_argument('--svf',type=Path)
    p.add_argument('--out',type=Path,default=B/'fpga_pico_readback.bin')
    p.add_argument('--no-isc',action='store_true')
    p.add_argument('--backup-before-erase',type=Path)
    p.add_argument('--port')
    p.add_argument('--log',type=Path,default=B/'jtag_transport.jsonl')
    a=p.parse_args()
    commands=None
    if a.action in ['svf','validate-svf']:
        assert a.svf
        commands=parse_svf(a.svf)
        print('VALIDATED {} commands'.format(len(commands)),flush=True)
        if a.action=='validate-svf':return
    if a.backup_before_erase is not None:
        assert not a.backup_before_erase.exists(), 'Choose a new backup path before entering ISC'
    bridge=Bridge(a.log,a.port)
    try:
        if a.action=='probe':probe(bridge)
        elif a.action=='readback':readback(bridge,a.out,not a.no_isc)
        elif a.action=='svf':play_svf(bridge,a.svf,commands,a.backup_before_erase)
    finally:
        bridge.close()


if __name__=='__main__':main()
