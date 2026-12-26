"""Verify all firmware bytes against the primitive INITVAL memory layout."""
import re
import tempfile
import unittest
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
import emit_ebr9

ROOT = Path(__file__).resolve().parents[1]


class EbrBackendTests(unittest.TestCase):
    def setUp(self):
        self.parent = (ROOT / 'build/diagnostics').resolve()
        self.parent.mkdir(parents=True, exist_ok=True)
        self.temp = tempfile.TemporaryDirectory(prefix='test_ebr9_', dir=self.parent)
        self.directory = Path(self.temp.name).resolve()
        self.assertEqual(self.directory.parent, self.parent)
        self.source = self.directory / 'input.v'
        self.source.write_bytes((ROOT / 'rtl/mrv_soc.v').read_bytes())
        self.lanes = ROOT / 'fpga_fw/build'

    def tearDown(self):
        self.assertEqual(Path(self.temp.name).resolve().parent, self.parent)
        self.temp.cleanup()

    def run_emit(self, suffix=''):
        output = self.directory / ('output'+suffix+'.v')
        manifest = self.directory / ('manifest'+suffix+'.json')
        result = emit_ebr9.emit(self.source, self.lanes, output, manifest)
        return output, result

    def test_all_24576_bytes_and_memory_boundaries(self):
        output, result = self.run_emit()
        cells = re.findall(r'xsBRAM8KS #\((.*?)\) (codeb?_\d_\d)\(', output.read_text(), re.S)
        self.assertEqual(len(cells), 24)
        count = 0
        for parameters, name in cells:
            kind, lane, part = name.split('_')
            suffix = 'b' if kind == 'codeb' else ''
            expected = bytes(int(v,16) for v in (self.lanes / f'fw_lane{lane}{suffix}.hex').read_text().splitlines())
            values = dict(re.findall(r'INITVAL_([0-9A-F]{2})\("0x([0-9A-F]{80})"\)', parameters))
            self.assertEqual(len(values),32)
            physical = []
            for block in range(32):
                bits = int(values[f'{block:02X}'],16)
                for word in range(16):
                    cell = (bits >> (word*20)) & ((1<<20)-1)
                    self.assertEqual(cell & 0xE0100, 0)  # two padding bits and both parity bits
                    physical.extend((cell & 255, (cell >> 9) & 255))
            self.assertEqual(bytes(physical), expected[int(part)*1024:(int(part)+1)*1024])
            count += len(physical)
        self.assertEqual(count,24576)
        self.assertEqual(result['output_sha256'],emit_ebr9.sha(output))

    def test_repeatable(self):
        first, _ = self.run_emit('1')
        second, _ = self.run_emit('2')
        self.assertEqual(first.read_bytes(),second.read_bytes())

    def test_existing_output_is_preserved(self):
        output=self.directory/'output.v';output.write_text('keep')
        with self.assertRaises(ValueError):
            emit_ebr9.emit(self.source,self.lanes,output,self.directory/'manifest.json')
        self.assertEqual(output.read_text(),'keep')

    def test_unsupported_bank_rejected_before_output(self):
        self.source.write_text(self.source.read_text().replace('parameter RAM_B_AW = 11,','parameter RAM_B_AW = 10,'))
        with self.assertRaises(ValueError):self.run_emit()
        self.assertFalse((self.directory/'output.v').exists())


if __name__ == '__main__':
    unittest.main()
