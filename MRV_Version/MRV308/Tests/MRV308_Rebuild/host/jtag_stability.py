"""Repeatable JTAG link qualification; every failed sample is retained (no retry-to-pass).

Only IDCODE, STATUS and BYPASS are used. Configuration and nonvolatile memory are
not written. Raw transport and aggregate results are stored under --output.
"""
import argparse
import datetime
import json
import random
import time
from pathlib import Path

from jtag_host import Bridge, EXPECTED_ID


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--port')
    p.add_argument('--speeds', type=int, nargs='+', default=[10, 100, 500, 1000])
    p.add_argument('--samples', type=int, default=128)
    p.add_argument('--long-scans', type=int, default=32)
    p.add_argument('--expected-status', type=lambda s: int(s, 0), default=0x00234180,
                   help='Complete expected STATUS value (default: verified factory boot)')
    p.add_argument('--halt', action='store_true')
    p.add_argument('--pause', action='store_true')
    p.add_argument('--power-cycle', action='store_true', help='GP14: OFF 1 s, ON, wait 3 s before testing')
    p.add_argument('--readback', action='store_true', help='Read all 1125 configuration rows after link tests')
    p.add_argument('--reference', type=Path, help='Require an exact full readback match to this verified image')
    args = p.parse_args()
    if args.samples < 1 or args.long_scans < 1 or any(k < 1 or k > 1000 for k in args.speeds):
        p.error('Positive sample/scan counts and speeds in 1..1000 kHz are required')
    if args.reference and not args.readback:
        p.error('--reference requires --readback')
    if args.readback and not args.halt:
        p.error('--readback requires --halt to exclude activity of the factory MCU')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.output.exists():
        p.error('Refusing to overwrite an existing result')
    result = dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                  parameters={k: str(v) if isinstance(v, Path) else v
                              for k, v in vars(args).items()}, speeds=[], success=False)
    br = Bridge(args.output.with_suffix('.jsonl'), port=args.port, need_pause=args.pause)
    result['bridge'] = br.info
    integrated = br.info.get('version', '').startswith('rebuild-')
    try:
        if args.power_cycle:
            if br.info.get('power_gpio') != 14 or not br.info.get('power_active_high'):
                raise RuntimeError('Bridge does not advertise the confirmed GP14 relay wiring')
            off = br.cmd('Q 0')
            if off.get('on') is not False:
                raise RuntimeError(off)
            time.sleep(1)
            on = br.cmd('Q 1')
            if on.get('on') is not True:
                raise RuntimeError(on)
            time.sleep(3)
            result['power_cycle'] = dict(off=off, on=on, off_seconds=1, boot_wait_seconds=3)
        if args.halt:
            result['halt'] = br.cmd('h', endkind='halted' if integrated else 'mdio_halted')
            if not result['halt'].get('success'):
                raise RuntimeError(result['halt'])
        rng = random.Random(0x30814)
        for khz in args.speeds:
            row = dict(khz=khz, register_samples=[], bypass_failures=[],
                       bypass_scans=0, bypass_bits=0, bypass_bit_errors=0,
                       register_failures=0)
            result['speeds'].append(row)
            br.frequency(khz)
            for i in range(args.samples):
                br.state('RESET')
                capture = br.ir(0xe0)
                ident = br.dr(32)
                status = br.reg(0x3c)
                sample = dict(index=i, capture=f'{capture:02x}',
                              id=f'{ident:08x}', status=f'{status:08x}')
                sample['ok'] = capture & 3 == 1 and ident == EXPECTED_ID and status == args.expected_status
                row['register_samples'].append(sample)
                row['register_failures'] += not sample['ok']
            for i in range(args.long_scans):
                br.state('RESET')
                br.ir(0xff)
                pattern = rng.getrandbits(4095)
                if args.pause:
                    lo = br.scan(False, 2048, pattern & ((1 << 2048)-1), pause=True)
                    hi = br.scan(False, 2048, pattern >> 2048)
                    got = lo | (hi << 2048)
                else:
                    got = br.dr(4096, pattern)
                expected = pattern << 1
                errors = bin(got ^ expected).count('1')
                row['bypass_scans'] += 1
                row['bypass_bits'] += 4096
                row['bypass_bit_errors'] += errors
                if errors:
                    row['bypass_failures'].append(dict(index=i, bit_errors=errors,
                        expected=f'{expected:01024x}', actual=f'{got:01024x}'))
            print(f'{khz} kHz: register failures {row["register_failures"]}/{args.samples}; '
                  f'BYPASS failures {len(row["bypass_failures"])}/{args.long_scans}, '
                  f'{row["bypass_bit_errors"]} bit errors/{row["bypass_bits"]} bits', flush=True)
        result['success'] = all(not r['register_failures'] and not r['bypass_failures']
                                for r in result['speeds'])
        if args.readback:
            from jtag_host import readback
            result['readback'] = readback(br, args.output.with_suffix('.bin'))
            if args.reference:
                import hashlib
                expected = args.reference.read_bytes()
                actual = args.output.with_suffix('.bin').read_bytes()
                if len(expected) != 1125 * 297:
                    raise ValueError('Reference must contain exactly 1125 x 297 bytes')
                bad = [i for i in range(1125) if actual[i*297:(i+1)*297] != expected[i*297:(i+1)*297]]
                result['comparison'] = dict(reference=str(args.reference),
                    reference_sha256=hashlib.sha256(expected).hexdigest(),
                    equal=actual == expected, bad_rows=bad)
                result['success'] = result['success'] and actual == expected
                print(f'Readback: {len(bad)} differing rows; SHA256 {hashlib.sha256(actual).hexdigest()}', flush=True)
    except Exception as exc:
        result['exception'] = repr(exc)
        raise
    finally:
        try:
            try:
                br.ir(0xff)
                br.state('IDLE')
            finally:
                br.cmd('J X')
                if args.halt:
                    result['restore'] = br.cmd('z', endkind='released' if integrated else 'released_stock_mcu')
        finally:
            br.close()
            args.output.write_text(json.dumps(result, indent=2), encoding='utf-8')
    return 0 if result['success'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
