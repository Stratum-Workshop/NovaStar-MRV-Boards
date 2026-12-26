"""Regression checks against the manufacturer SVF used for the successful DONE test."""
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import jtag_direct as direct

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = ROOT / 'evidence/fpga_research_2026-12-14/vendor_converter/candidate.svf'
BIT = ROOT / 'fixtures/20261214_145940_test_run_1214/mrv308_rebuild.bit'


class ScriptedBridge:
    def __init__(self, commands, done=True, mismatch=False):
        self.commands = iter(commands)
        self.done, self.mismatch = done, mismatch
        self.released, self.calls = False, 0
        self.last_ir = None
        self.cleaning = False

    def consume(self, text):
        self.calls += 1
        item = next(self.commands)
        if item['text'] != text:
            raise RuntimeError('Unexpected transport command')
        return item

    def frequency(self, khz):
        self.calls += 1

    def state(self, name):
        self.consume('J S ' + name)

    def run(self, cycles=400, us=0):
        if self.released:  # no simulated hardware work after release
            raise RuntimeError('released')
        # A failed load may send an ISC cleanup RUNTEST outside the SVF plan.
        if self.cleaning:
            return
        self.consume('J R {} {}'.format(cycles, us))

    def scan(self, ir, count, value):
        item = self.consume('J {} {} {:x}'.format('I' if ir else 'D', count, value))
        if ir:
            self.last_ir = value
            return 1
        actual = int(item.get('tdo', '0'), 16)
        if self.mismatch and self.last_ir == 0x6A:
            return actual ^ 1
        return actual

    def reg(self, opcode):
        return 0x002341A0 if self.done else 0x002340A0

    def ir(self, value):
        self.cleaning = True
        self.last_ir = value
        return 1

    def cmd(self, text):
        if text != 'J X':
            raise RuntimeError('Unexpected cleanup command')
        self.released = True


class DirectTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text = FIXTURE.read_text()
        cls.commands, cls.check = direct.validate_direct(FIXTURE, BIT)

    def mutated(self, old, new):
        self.assertIn(old, self.text)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        path = Path(tmp.name) / 'changed.svf'
        path.write_text(self.text.replace(old, new, 1))
        return path

    def test_complete_real_image(self):
        self.assertEqual(self.check['configuration_rows'], 1125)
        self.assertEqual(self.check['readback_rows'], 1125)
        self.assertEqual(self.check['ebr_words'], 2304)

    def test_flash_erase_operand_refused(self):
        path = self.mutated('TDI  (01);', 'TDI  (08);')
        with self.assertRaisesRegex(ValueError, 'SRAM erase'):
            direct.validate_direct(path, BIT)

    def test_changed_ebr_word_refused(self):
        path = self.mutated('4040801C00032BE0DE', '4040801C00032BE0DF')
        with self.assertRaisesRegex(ValueError, 'EBR addresses or data'):
            direct.validate_direct(path, BIT)

    def test_wrong_ebr_address_refused(self):
        path = self.mutated('SDR 32\tTDI (00001800);', 'SDR 32\tTDI (00001801);')
        with self.assertRaisesRegex(ValueError, 'EBR addresses or data'):
            direct.validate_direct(path, BIT)

    def test_guard_is_active_under_python_optimization(self):
        path = self.mutated('TDI  (01);', 'TDI  (08);')
        code = 'import sys; sys.path.insert(0, {!r}); import jtag_direct as d; d.validate_direct({!r}, {!r})'.format(
            str(ROOT / 'host'), str(path), str(BIT))
        result = subprocess.run([sys.executable, '-I', '-O', '-c', code], capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Only SRAM erase', result.stderr)

    def test_player_requires_done_and_full_readback(self):
        for done, mismatch in ((True, False), (False, False), (True, True)):
            with self.subTest(done=done, mismatch=mismatch), tempfile.TemporaryDirectory() as tmp:
                br = ScriptedBridge(direct.prepare_commands(self.commands), done, mismatch)
                out = Path(tmp) / 'result.json'
                if done and not mismatch:
                    result = direct.play_direct(br, FIXTURE, self.commands, self.check, out=out)
                    self.assertTrue(result['success'])
                    self.assertEqual(result['row_compares'], 1125)
                    self.assertEqual(result['ebr_words'], 2304)
                else:
                    with self.assertRaises(RuntimeError):
                        direct.play_direct(br, FIXTURE, self.commands, self.check, out=out)
                    self.assertFalse(json.loads(out.read_text())['success'])
                self.assertTrue(br.released)

    def test_done_with_error_status_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            br = ScriptedBridge(direct.prepare_commands(self.commands))
            br.reg = lambda opcode: 0x068341A0
            out = Path(tmp) / 'result.json'
            with self.assertRaisesRegex(RuntimeError, 'Unexpected SL2-12E SRAM status'):
                direct.play_direct(br, FIXTURE, self.commands, self.check, out=out)
            result = json.loads(out.read_text())
            self.assertTrue(result['done'])
            self.assertFalse(result['success'])
            self.assertTrue(br.released)


if __name__ == '__main__':
    unittest.main()
