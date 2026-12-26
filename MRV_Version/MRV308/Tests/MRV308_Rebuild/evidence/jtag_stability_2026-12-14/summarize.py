"""Recalculate qualification totals from completed runs and verify raw readback files."""
from pathlib import Path
import hashlib
import json

b = Path(__file__).resolve().parent
expected = 'd3bff90603ac7bc36e7a27c1e99576ec9f2110b0a5883293664c1f73e9eadf12'
completed = ['direct_halted_readback_1'] + ['installed_cycle_' + str(i) for i in range(1, 4)]
summary = dict(qualification='direct wiring; GD32 halted; original JTAG timing',
               runs=[], register_pairs=0, register_failures=0, bypass_bits=0,
               bypass_bit_errors=0, complete_readbacks=0, readback_bits=0,
               installed_relay_cycles=3, running_comparison={})
for name in completed:
    r = json.loads((b / (name + '.json')).read_text())
    raw = (b / (name + '.bin')).read_bytes()
    assert r['success'] and r['comparison']['equal'] and not r['comparison']['bad_rows'], name
    assert len(raw) == 334125 and hashlib.sha256(raw).hexdigest() == expected, name
    pairs = sum(len(s['register_samples']) for s in r['speeds'])
    failures = sum(not (int(v['capture'], 16) & 3 == 1 and v['id'] == '0c1307fd' and
                       v['status'] == '00234180') for s in r['speeds'] for v in s['register_samples'])
    bits = sum(s['bypass_bits'] for s in r['speeds'])
    errors = sum(s['bypass_bit_errors'] for s in r['speeds'])
    assert failures == errors == 0, name
    summary['runs'].append(dict(name=name, register_pairs=pairs, bypass_bits=bits,
                                readback_sha256=expected, pause=r['parameters']['pause']))
    summary['register_pairs'] += pairs
    summary['register_failures'] += failures
    summary['bypass_bits'] += bits
    summary['bypass_bit_errors'] += errors
    summary['complete_readbacks'] += 1
    summary['readback_bits'] += len(raw) * 8
for name in ['baseline_running', 'direct_running']:
    r = json.loads((b / (name + '.json')).read_text())
    samples = [v for s in r['speeds'] for v in s['register_samples']]
    summary['running_comparison'][name] = dict(pairs=len(samples),
        failing_pairs=sum(not (int(v['capture'], 16) & 3 == 1 and v['id'] == '0c1307fd' and
                               v['status'] == '00234180') for v in samples))
summary['final_state'] = json.loads((b / 'final_state.json').read_text())
(b / 'summary.json').write_text(json.dumps(summary, indent=2), encoding='utf-8')
print(json.dumps({k: v for k, v in summary.items() if k not in ['runs', 'final_state']}, indent=2))
