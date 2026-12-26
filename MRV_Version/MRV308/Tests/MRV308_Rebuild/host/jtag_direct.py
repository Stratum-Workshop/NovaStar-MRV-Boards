"""Direct SL2-12E SRAM/EBR loader for cable.exe --out normal SVFs.

Every configuration row and 72-bit EBR word is checked against the ASCII .bit.
The instruction sequence and SRAM-only erase operand are checked before I/O.
"""
import datetime
import json
import re
import time
from pathlib import Path
import jtag_host as jh

def validate_direct(svf, bit, record=None):
    svf, bit = (Path(svf), Path(bit))
    if record is not None:
        rec = jh.load_record(record)
        if rec.get('ascii_bit_sha256') != jh.sha256_file(bit):
            raise ValueError('ASCII .bit differs from the build record')
    body = jh.read_bit_lines(bit)
    rows = [jh.bit_line_value(line[:2376]) for line in body[6:6 + 1125]]
    blocks = []
    for i, line in enumerate(body):
        if len(line) != 128:
            continue
        header = int(line, 2).to_bytes(16, 'big')
        if not (header[:8].hex() == 'fffffffff6000000' and header[12:].hex() == 'b2100080'):
            raise ValueError('Direct SVF validation failed')
        data = ''.join(body[i + 1:i + 19])
        if not (len(data) == 128 * 72 and all((len(v) == 512 for v in body[i + 1:i + 19]))):
            raise ValueError('Direct SVF validation failed')
        blocks.append((int.from_bytes(header[8:12], 'big'), [jh.bit_line_value(data[n:n + 72]) for n in range(0, len(data), 72)]))
    if not (len(rows) == 1125 and 0 <= len(blocks) <= 48):
        raise ValueError('Direct SVF validation failed')
    if not jh.ebr_init_lines(body) == 18 * len(blocks):
        raise ValueError('Unparsed EBR data')
    text = re.sub('!.*', '', svf.read_text())
    text, fixes = re.subn('SDR 32  TDO  \\(00000000\\)', 'SDR 32 TDI (00000000)', text)
    if not fixes <= 1:
        raise ValueError('Direct SVF validation failed')
    allowed = [224, 121, 198, 122, 198, 240, 34, 32, 32, 14, 36, 70, 130]
    expected_irs = allowed + [op for _ in blocks for op in (246, 178)] + [70, 106, 34, 32, 32, 94, 38, 255]
    irs, commands, written_rows, verified_rows, written_blocks = ([], [], [], [], [])
    last_ir = None
    for raw in text.split(';'):
        raw = raw.strip()
        if not raw:
            continue
        op = raw.split()[0].upper()
        item = {'operation': op}
        if op == 'STATE':
            if not raw in ('STATE RESET', 'STATE IDLE'):
                raise ValueError('Direct SVF validation failed')
            item['text'] = 'J S ' + raw.split()[1]
        elif op == 'RUNTEST':
            match = re.fullmatch('RUNTEST\\s+IDLE\\s+(\\d+)\\s+TCK(?:\\s+([0-9.Ee+\\-]+)\\s+SEC)?', raw, re.I)
            if not match:
                raise ValueError(raw)
            cycles, us = (int(match[1]), int(float(match[2] or 0) * 1000000.0 + 0.999999))
            if not (cycles <= 400 and us <= 10000):
                raise ValueError('Direct SVF validation failed')
            item['text'] = 'J R {} {}'.format(cycles, us)
        else:
            if not op in ('SIR', 'SDR'):
                raise ValueError(raw)
            count = int(raw.split()[1])
            fields = re.findall('(TDI|TDO|MASK)\\s*\\(([0-9A-Fa-f\\s]+)\\)', raw)
            values = {key: int(re.sub('\\s', '', value), 16) for key, value in fields}
            if not (len(values) == len(fields) and 'TDI' in values):
                raise ValueError('Direct SVF validation failed')
            if not re.sub('(TDI|TDO|MASK)\\s*\\([0-9A-Fa-f\\s]+\\)', '', raw).split() == [op, str(count)]:
                raise ValueError('Direct SVF validation failed')
            if not (1 <= count <= 4096 and all((0 <= v < 1 << count for v in values.values()))):
                raise ValueError('Direct SVF validation failed')
            if op == 'SIR':
                if not count == 8:
                    raise ValueError('Direct SVF validation failed')
                last_ir = values['TDI']
                irs.append(last_ir)
                if not irs == expected_irs[:len(irs)]:
                    raise ValueError(irs)
            else:
                value = values['TDI']
                if last_ir == 224:
                    if not (count == 32 and values['TDO'] == jh.EXPECTED_ID and (values['MASK'] == 4294967295)):
                        raise ValueError('Direct SVF validation failed')
                elif last_ir == 198:
                    if not (count == 8 and value == 0):
                        raise ValueError('Direct SVF validation failed')
                elif last_ir == 122:
                    if not (count == 80 and value == 34621421292224511):
                        raise ValueError('Direct SVF validation failed')
                elif last_ir == 240:
                    if not (count == 1 and value == 0 and (values['TDO'] == 0)):
                        raise ValueError('Direct SVF validation failed')
                elif last_ir == 34:
                    if not (count == 32 and value in (1073741824, 3221225472)):
                        raise ValueError('Direct SVF validation failed')
                elif last_ir == 32:
                    if not (count == 32 and value == 0):
                        raise ValueError('Direct SVF validation failed')
                elif last_ir == 14:
                    if not (count == 8 and value == 1):
                        raise ValueError('Only SRAM erase permitted')
                elif last_ir == 36:
                    if not (count == 8 and value == 0 and (values['TDO'] == 0)):
                        raise ValueError('Direct SVF validation failed')
                elif last_ir == 70:
                    if not (count == 8 and value == 0):
                        raise ValueError('Direct SVF validation failed')
                elif last_ir == 130:
                    if not count == 2376:
                        raise ValueError('Direct SVF validation failed')
                    written_rows.append(value)
                elif last_ir == 246:
                    if not count == 32:
                        raise ValueError('Direct SVF validation failed')
                    written_blocks.append((value, []))
                elif last_ir == 178:
                    if not count == 72:
                        raise ValueError('Direct SVF validation failed')
                    written_blocks[-1][1].append(value)
                elif last_ir == 106:
                    if not (count == 2376 and value == 0 and (values.get('MASK', (1 << count) - 1) == (1 << count) - 1)):
                        raise ValueError('Direct SVF validation failed')
                    verified_rows.append(values['TDO'])
                else:
                    raise AssertionError(('Unapproved SDR', last_ir, raw))
            item.update(text='J {} {} {:x}'.format('I' if op == 'SIR' else 'D', count, values['TDI']), state='IDLE', bits=count)
            if 'TDO' in values:
                item.update(tdo='{:x}'.format(values['TDO']), mask='{:x}'.format(values.get('MASK', (1 << count) - 1)))
        commands.append(item)
    if not irs == expected_irs:
        raise ValueError('Direct SVF validation failed')
    if not written_rows == verified_rows == rows:
        raise ValueError('Configuration rows differ from .bit')
    if not written_blocks == blocks:
        raise ValueError('EBR addresses or data differ from .bit')
    summary = dict(configuration_rows=len(rows), readback_rows=len(verified_rows), ebr_blocks=len(blocks), ebr_words=sum((len(words) for _, words in blocks)), ebr_word_bits=72, bit_sha256=jh.sha256_file(bit), svf_sha256=jh.sha256_file(svf), id_label_fixes=fixes)
    return (commands, summary)


def prepare_commands(commands, profile='clean'):
    """The SL12 vendor prefix enters a failing burst path; direct SRAM needs none of it."""
    if profile == 'vendor':
        return list(commands)
    if profile != 'clean':
        raise ValueError('Unknown direct-load profile: ' + profile)
    expected = ['J I 8 79', 'J R 4 0', 'J I 8 c6', 'J R 4 0',
                'J I 8 7a', 'J D 80 7affffcdbdffff', 'J R 4 0']
    if [item['text'] for item in commands[4:11]] != expected:
        raise ValueError('Unexpected manufacturer prefix; refusing normalization')
    return list(commands[:4]) + list(commands[11:])


def play_direct(bridge, path, commands, check, khz=500, out=None, profile='clean'):
    """Program and verify SRAM/EBR; success requires DONE, not CPU acceptance."""
    if not 1 <= khz <= 1000:
        raise ValueError('TCK must be in 1..1000 kHz')
    out = Path(out or Path(__file__).with_name('direct_result.json'))
    if out.exists():
        raise ValueError('Choose a new --result path; refusing to overwrite ' + str(out))
    commands = prepare_commands(commands, profile)
    result = dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                  svf=str(path), svf_sha256=jh.sha256_file(path), bit_check=check, khz=khz,
                  executed=0, row_programs=0, row_compares=0, ebr_words=0,
                  tdo_comparisons=0, success=False, persistent_writes=False, profile=profile)
    started, last_ir = time.monotonic(), None
    bridge.frequency(khz)
    try:
        for index, item in enumerate(commands):
            fields = item['text'].split()
            op = item['operation']
            if op == 'STATE':
                bridge.state(fields[2])
            elif op == 'RUNTEST':
                bridge.run(int(fields[2]), int(fields[3]))
            else:
                count, value = int(fields[2]), int(fields[3], 16)
                if op == 'SIR' and value == 0x5E:
                    if (result['row_programs'] != 1125 or result['row_compares'] != 1125
                            or result['ebr_words'] != check['ebr_words']):
                        raise RuntimeError('Incomplete data/verification before PROGRAM DONE')
                actual = bridge.scan(op == 'SIR', count, value)
                if op == 'SIR':
                    last_ir = value
                    if actual & 3 != 1:
                        raise RuntimeError('Invalid IR capture at command {}'.format(index))
                elif last_ir == 0x82:
                    result['row_programs'] += 1
                elif last_ir == 0xB2:
                    result['ebr_words'] += 1
                if 'tdo' in item:
                    expected, mask = int(item['tdo'], 16), int(item['mask'], 16)
                    result['tdo_comparisons'] += 1
                    if (actual ^ expected) & mask:
                        raise RuntimeError('TDO mismatch at command {}: got {:x}, expected {:x}, mask {:x}'.format(
                            index, actual, expected, mask))
                    if op == 'SDR' and last_ir == 0x6A:
                        result['row_compares'] += 1
            result['executed'] = index + 1
            if (index + 1) % 1000 == 0:
                print('DIRECT {}/{}'.format(index + 1, len(commands)), flush=True)
        # The top-level reset counter and PLL settle after PROGRAM DONE. Immediate
        # SPI reads returned zeros on hardware before this interval had elapsed.
        time.sleep(0.25)
        status = bridge.reg(0x3C)
        result.update(status='{:08x}'.format(status), done=bool(status & 0x100))
        if not result['done']:
            raise RuntimeError('DONE not set after direct load: STATUS={:08x}'.format(status))
        # This is the complete status observed on verified SL2-12E SRAM loads.
        # In particular, do not accept the vendor prefix's 0x068341A0 just for DONE.
        result['status_matches_verified_sram'] = status == 0x002341A0
        if not result['status_matches_verified_sram']:
            raise RuntimeError('Unexpected SL2-12E SRAM status: {:08x}, expected 002341a0'.format(status))
        result['success'] = True
    except Exception as exc:
        result['error'] = dict(type=type(exc).__name__, message=str(exc))
        raise
    finally:
        result['elapsed_seconds'] = time.monotonic() - started
        cleanup_errors = []
        if not result['success']:
            try:
                bridge.ir(0x26)
                bridge.run()
            except Exception as exc:
                cleanup_errors.append(dict(stage='isc_disable', error=str(exc)))
        for stage, action in [('bypass', lambda: bridge.ir(0xFF)), ('release', lambda: bridge.cmd('J X'))]:
            try:
                action()
            except Exception as exc:
                cleanup_errors.append(dict(stage=stage, error=str(exc)))
        completed = result['success']
        if cleanup_errors:
            result.update(cleanup_errors=cleanup_errors, success=False)
        out.write_text(json.dumps(result, indent=2), encoding='utf-8')
        if completed and cleanup_errors:
            raise RuntimeError('Direct-load cleanup failed: ' + json.dumps(cleanup_errors))
    print(json.dumps(result, indent=2), flush=True)
    print('Configuration loaded. EBR/CPU acceptance still requires stable cpu_restarts and the hostname gate.', flush=True)
    return result
