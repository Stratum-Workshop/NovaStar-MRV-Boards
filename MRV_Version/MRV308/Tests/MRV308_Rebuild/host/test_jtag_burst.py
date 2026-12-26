"""Offline tests of jtag_host.py's burst load and row-SVF EBR guard (audit 07, finding 2).

    python -I host/test_jtag_burst.py [burst.svf ascii.bit]

FakeBridge answers the real "J ..." command strings the way pico_jtag/jtag_extra.inc does
(bridge-6.1; tested in C by pico_jtag/test/test_jtag_extra.c) over a TAP model. Its device model
reports DONE only if the bits shifted under LSC_BITSTREAM_BURST (0x7A) form ONE continuous DR
shift (one Capture-DR, one Update-DR) equal to 16 ones + every .bit line from line 16, character
by character - computed from the .bit text independently of jtag_host's hex conversion.
With a real burst SVF and its ASCII .bit as arguments the same checks run on them as well.
No serial port, no hardware.
"""
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import jtag_host as jh  # noqa: E402

NAMES = ['RESET', 'IDLE', 'DRSELECT', 'DRCAPTURE', 'DRSHIFT', 'DREXIT1', 'DRPAUSE', 'DREXIT2', 'DRUPDATE',
         'IRSELECT', 'IRCAPTURE', 'IRSHIFT', 'IREXIT1', 'IRPAUSE', 'IREXIT2', 'IRUPDATE']
S = {n: i for i, n in enumerate(NAMES)}
NEXT = [(1, 0), (1, 2), (3, 9), (4, 5), (4, 5), (6, 8), (6, 7), (4, 8), (1, 2), (10, 0), (11, 12), (11, 12),
        (13, 15), (13, 14), (11, 15), (1, 2)]


class FakeBridge(jh.Bridge):
    def __init__(self, expected_stream, pause_supported=True):
        self.info = {'version': 'bridge-6.1' if pause_supported else 'bridge-6.0', 'jtag_pause_end': pause_supported}
        self.pause_supported = pause_supported
        self.state_ = S['RESET']
        self.ir_shift, self.ir_reg = [], 0xFF
        self.dr_capture_value, self.dr_index = 0, 0
        self.segments, self.cur = [], None
        self.expected = expected_stream
        self.configured = False
        self.log_cmds = []

    def close(self):
        pass

    # --- TAP model, one TCK at a time ---
    def tick(self, tms, tdi=0):
        st, out = self.state_, 0
        if st == S['DRCAPTURE']:
            self.dr_index = 0
            self.dr_capture_value = {0xE0: jh.EXPECTED_ID, 0x3C: 0x100 if self.configured else 0}.get(self.ir_reg, 0)
            if self.ir_reg == 0x7A:
                self.cur = []
        if st == S['IRCAPTURE']:
            self.ir_shift = []
        if st == S['DRSHIFT']:
            out = (self.dr_capture_value >> self.dr_index) & 1 if self.dr_index < 64 else 0
            self.dr_index += 1
            if self.ir_reg == 0x7A:
                self.cur.append(tdi)
        if st == S['IRSHIFT']:
            out = 1 if len(self.ir_shift) == 0 else 0     # IR capture 0b01
            self.ir_shift.append(tdi)
        if st == S['DRUPDATE'] and self.ir_reg == 0x7A and self.cur is not None:
            self.segments.append(self.cur); self.cur = None
        if st == S['IRUPDATE']:
            self.ir_reg = sum(b << i for i, b in enumerate(self.ir_shift[-8:]))
            if self.ir_reg == 0x26 and self.segments:     # ISC DISABLE after a burst: wake up
                self.configured = len(self.segments) == 1 and self.segments[0] == self.expected
        if st == S['RESET']:
            self.ir_reg = 0xE0
        self.state_ = NEXT[st][tms]
        return out

    def move(self, goal):
        if goal == S['RESET']:
            for _ in range(8):
                self.tick(1)
            return
        prev = {self.state_: None}; queue = [self.state_]
        while goal not in prev:
            s = queue.pop(0)
            for bit in (0, 1):
                n = NEXT[s][bit]
                if n not in prev:
                    prev[n] = (s, bit); queue.append(n)
        path = []; pos = goal
        while pos != self.state_:
            s, bit = prev[pos]; path.append(bit); pos = s
        for bit in reversed(path):
            self.tick(bit)

    # --- the bridge text protocol (jtag_extra.inc) ---
    def cmd(self, text, endkind=None):
        self.log_cmds.append(text)
        f = text.split()
        assert f[0] == 'J', text
        op = f[1]
        if op == 'F':
            assert 1 <= int(f[2]) <= 1000
            return {'kind': 'jtag_frequency'}
        if op == 'X':
            return {'kind': 'jtag_released'}
        if op == 'S':
            self.move(S[f[2]]); return {'kind': 'jtag_state', 'state': NAMES[self.state_]}
        if op == 'R':
            self.move(S['IDLE'])
            for _ in range(int(f[2])):
                self.tick(0)
            return {'kind': 'jtag_runtest'}
        if op in 'ID':
            count, hexv = int(f[2]), f[3]
            pause = len(f) > 4 and f[4] == 'P'
            assert len(f) <= 4 + pause, text
            if pause and not self.pause_supported:
                pause = False                 # a bridge-6.0-like player: every scan ends in IDLE
            value = int(hexv, 16)
            self.move(S['IRSHIFT' if op == 'I' else 'DRSHIFT'])
            out = 0
            for i in range(count):
                out |= self.tick(int(i == count - 1), (value >> i) & 1) << i
            self.move(S[('IRPAUSE' if op == 'I' else 'DRPAUSE') if pause else 'IDLE'])
            return {'kind': 'jtag_scan', 'ir': op == 'I', 'bits': count, 'tdo': '{:x}'.format(out),
                    'state': NAMES[self.state_]}
        raise AssertionError(text)


def expected_stream(body):
    return [1] * 16 + [int(c) for line in body for c in line]


def synth_bit(path, rows=8, width=40, ebr=3, seed=1):
    import random
    r = random.Random(seed)
    bits = lambda n: ''.join(r.choice('01') for _ in range(n))
    header = ['XIST ASCII Bitstream'] + ['header {}'.format(i) for i in range(2, 15)] + ['']
    body = [bits(n) for n in (80, 64, 64, 32, 32, 32)] + [bits(width) for _ in range(rows - 1)] + [bits(width + 16)]
    body += [bits(512) for _ in range(ebr)] + [bits(n) for n in (64, 80, 64, 64)]
    path.write_text('\n'.join(header + body) + '\n', encoding='ascii')
    return body


def synth_burst_svf(path, body, extra_ir=None, flip=None):
    """The command shape of HqFPGA 3.0.5 xist_bit2burstsvf (see build/run_build.ps1)."""
    out = ['STATE RESET;', 'HDR\t0;', 'HIR\t0;', 'TDR\t0;', 'TIR\t0;', 'ENDDR\tDRPAUSE;', 'ENDIR\tIRPAUSE;',
           'FREQUENCY\t50.00e+006 HZ;', 'STATE\tIDLE;', 'SIR\t8\tTDI  (E0);',
           'SDR\t32\tTDI  (00000000)\n\t\tTDO  (0C1307FD)\n\t\tMASK (FFFFFFFF);',
           'SIR\t8\tTDI  (C6);', 'RUNTEST\tIDLE\t4 TCK;', 'SIR\t8\tTDI  (26);', 'RUNTEST\tIDLE\t4 TCK;',
           'SIR  8   TDI  (79);', 'RUNTEST IDLE   4 TCK;', 'SIR\t8\tTDI  (79);', 'RUNTEST\tIDLE 2 TCK;']
    if extra_ir is not None:
        out.append('SIR\t8\tTDI  ({:02X});'.format(extra_ir))
    out += ['SIR\t8\tTDI  (C6);', 'SDR\t8\tTDI  (00);', 'RUNTEST\tIDLE\t4 TCK\t1.00E-003 SEC;', 'SIR\t8\tTDI  (7A);']
    for k, line in enumerate(body):
        v, n = jh.bit_line_value(line), len(line)
        if k == 0:
            v, n = (v << 16) | 0xFFFF, n + 16
        if flip == k:
            v ^= 1 << (n // 2)
        out.append('! Shift in Data Row = {}\nSDR  {}   TDI   ({:0{}x});'.format(k + 1, n, v, (n + 3) // 4))
    out += ['RUNTEST IDLE 100 TCK;', 'SIR\t8\tTDI  (26);', 'RUNTEST\tIDLE\t4 TCK\t1.00E+000 SEC;',
            'SIR\t8\tTDI  (FF);', 'RUNTEST\tIDLE\t100 TCK\t1.00E-001 SEC;']
    path.write_text('\n'.join(out) + '\n', encoding='ascii')


FAILS = []


def check(cond, msg):
    print(('PASS ' if cond else 'FAIL ') + msg, flush=True)
    if not cond:
        FAILS.append(msg)


def raises(fn, needle):
    try:
        fn()
    except (AssertionError, ValueError) as e:
        return needle in str(e)
    return False


class Args:
    def __init__(self, **kw):
        self.__dict__.update(dict(svf=None, bit=None, record=None, configuration_only=False), **kw)


def burst_case(tag, svf, bit, tmp):
    commands, data, _ = jh.parse_burst_svf(svf)
    body = jh.read_bit_lines(bit)
    summary = jh.check_burst_against_bit(data, body)
    check(summary['lines'] == len(body), '{}: burst lines = .bit lines from line 16 ({})'.format(tag, len(body)))
    fake = FakeBridge(expected_stream(body))
    res = jh.play_burst(fake, svf, commands, 500, summary, out=tmp / (tag + '_result.json'))
    check(res['success'] and res['done'], '{}: played; device saw one continuous burst; DONE set'.format(tag))
    check(len(fake.segments) == 1 and fake.segments[0] == expected_stream(body),
          '{}: one Capture/Update-DR under 0x7A, {} bits = 16 ones + .bit text'.format(tag, len(fake.segments[0])))
    check(sum(' P' in c for c in fake.log_cmds) >= len(body), '{}: every burst scan ends in Pause'.format(tag))
    old = FakeBridge(expected_stream(body), pause_supported=False)
    check(raises(lambda: jh.play_burst(old, svf, commands, 500, summary, out=tmp / (tag + '_old.json')), 'scan end state'),
          '{}: a bridge that ends scans in IDLE (bridge-6.0) is caught at the first scan'.format(tag))
    idle = [c if c[0] not in ('SIR', 'SDR') else c[:3] + ('IDLE',) for c in commands]
    dev = FakeBridge(expected_stream(body))
    check(raises(lambda: jh.play_burst(dev, svf, idle, 500, summary, out=tmp / (tag + '_idle.json')), 'DONE not set')
          and len(dev.segments) == len(body),
          '{}: device model: IDLE between lines splits the burst into {} pieces, no DONE (why the row-SVF '
          'player cannot load EBR)'.format(tag, len(dev.segments)))
    return summary


def main():
    tmp = Path(tempfile.mkdtemp(prefix='jtagburst_'))
    bit = tmp / 'synth.bit'; body = synth_bit(bit, ebr=3)
    svf = tmp / 'synth_burst.svf'; synth_burst_svf(svf, body)
    s = burst_case('synthetic', svf, bit, tmp)
    check(s['ebr_init_lines'] == 3, 'synthetic: 3 EBR init lines detected')
    commands, _, _ = jh.parse_burst_svf(svf)

    class BrokenBridge(FakeBridge):
        def cmd(self, text, endkind=None):
            # Fail during the data transfer, then fail both cleanup instructions.
            if text.startswith('J D 96 ') or text in ('J I 8 26', 'J I 8 ff'):
                self.log_cmds.append(text)
                raise ValueError('injected ' + text[:20])
            return super().cmd(text, endkind)

    broken = BrokenBridge(expected_stream(body))
    result_path = tmp / 'cleanup_failure.json'
    check(raises(lambda: jh.play_burst(broken, svf, commands, out=result_path), 'injected J D 96'),
          'load failure is preserved when cleanup also fails')
    failed = json.loads(result_path.read_text())
    check(broken.log_cmds[-1] == 'J X' and len(failed.get('cleanup_errors', [])) == 2,
          'JTAG pins are released even if ISC disable and BYPASS both fail')
    check(not failed['success'] and failed.get('error', {}).get('message', '').startswith('injected J D 96'),
          'result file retains the original load error and cleanup errors')

    class ReleaseFailure(FakeBridge):
        def cmd(self, text, endkind=None):
            if text == 'J X':
                raise ValueError('injected release failure')
            return super().cmd(text, endkind)

    try:
        jh.play_burst(ReleaseFailure(expected_stream(body)), svf, commands, out=result_path)
    except RuntimeError as exc:
        release_failed = 'Burst cleanup failed' in str(exc)
    else:
        release_failed = False
    failed = json.loads(result_path.read_text())
    check(release_failed and failed['done'] and not failed['success']
          and failed['cleanup_errors'][0]['stage'] == 'release',
          'DONE with a failed pin release is reported as a failed operation')
    bad = tmp / 'flip.svf'; synth_burst_svf(bad, body, flip=len(body) - 6)
    _, data, _ = jh.parse_burst_svf(bad)
    check(raises(lambda: jh.check_burst_against_bit(data, body), 'differs from .bit'), 'one flipped bit in an EBR line is refused')
    bad2 = tmp / 'erase.svf'; synth_burst_svf(bad2, body, extra_ir=0x0E)
    check(raises(lambda: jh.parse_burst_svf(bad2), 'unexpected instruction sequence'), 'an extra instruction (0x0E) is refused')
    noebr = tmp / 'noebr.bit'; body0 = synth_bit(noebr, ebr=0, seed=2)
    check(jh.ebr_init_lines(body0) == 0, 'no EBR lines in a rows-only image (last row and postamble not counted)')

    # row-SVF guard
    rows_svf = tmp / 'rows.svf'; rows_svf.write_text('STATE RESET;\n', encoding='ascii')
    rec = tmp / 'build_record.json'
    def write_rec(ebr, sha=None):
        rec.write_text(json.dumps({'bit_ebr_init_lines': ebr, 'svf_rows_only_sha256': sha or jh.sha256_file(rows_svf)}))
    write_rec(324)
    check(raises(lambda: jh.rows_svf_guard(Args(svf=rows_svf, record=rec)), 'EBR initialisation'),
          'row SVF of an image with 324 EBR lines refused')
    check(jh.rows_svf_guard(Args(svf=rows_svf, record=rec, configuration_only=True))['configuration_only'],
          '... accepted only as --configuration-only')
    write_rec(0)
    check(jh.rows_svf_guard(Args(svf=rows_svf, record=rec))['configuration_only'] is False, 'row SVF with 0 EBR lines accepted')
    write_rec(None)
    check(raises(lambda: jh.rows_svf_guard(Args(svf=rows_svf, record=rec)), 'EBR'), 'unknown EBR count refused')
    write_rec(0, sha='00' * 32)
    check(raises(lambda: jh.rows_svf_guard(Args(svf=rows_svf, record=rec)), 'not the row SVF'), 'SVF/record mismatch refused')
    check(raises(lambda: jh.rows_svf_guard(Args(svf=rows_svf)), '--configuration-only'), 'no record and no flag refused')
    cmds = [('SIR', 8, {'TDI': 0x82}, 'IDLE'), ('SDR', 2376, {'TDI': 0x5A5}, 'IDLE'), ('SDR', 2376, {'TDI': 1}, 'IDLE')]
    rec.write_text(json.dumps({'bit_ebr_init_lines': 0, 'svf_rows_only_sha256': '00' * 32,
                               'svf_rows_digest': jh.rows_digest(cmds)}))
    check(jh.rows_svf_guard(Args(svf=rows_svf, record=rec), cmds)['configuration_only'] is False,
          'prepare_svf.py copy linked to the record by its row digest')
    check(raises(lambda: jh.rows_svf_guard(Args(svf=rows_svf, record=rec), cmds[:2]), 'row digest differ'),
          'row digest of other rows refused')

    if len(sys.argv) == 3:
        burst_case('real', Path(sys.argv[1]), Path(sys.argv[2]), tmp)

    print('test_jtag_burst: {}'.format('{} FAILED'.format(len(FAILS)) if FAILS else 'all passed'))
    return 1 if FAILS else 0


if __name__ == '__main__':
    sys.exit(main())
