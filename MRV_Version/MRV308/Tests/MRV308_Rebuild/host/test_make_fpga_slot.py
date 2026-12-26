"""Offline regression tests for build-record timing gates; no board access.

    python -I host/test_make_fpga_slot.py
"""
import contextlib
import io
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import make_fpga_slot as slot


class TimingGateTests(unittest.TestCase):
    def test_phy_mode_matches_the_build_constraints(self):
        record = {'phy_timing': {'tx_mask': 0x100, 'tx_value': 0x100, 'rx_mask': 8, 'rx_value': 0}}
        slot.phy_timing_gate(record, 0x109, 0x11)
        with self.assertRaisesRegex(SystemExit, 'RX=.*conflicts'):
            slot.phy_timing_gate(record, 0x109, 0x19)
        with self.assertRaisesRegex(SystemExit, 'TX=.*conflicts'):
            slot.phy_timing_gate(record, 0x009, 0x11)

    def test_old_records_and_invalid_phy_contracts(self):
        slot.phy_timing_gate({}, 0x109, 0x11)
        for value in ([], {'tx_mask': '256'}, {'tx_mask': 0x100, 'tx_value': 1}):
            with self.subTest(value=value):
                with self.assertRaisesRegex(SystemExit, 'invalid phy_timing'):
                    slot.phy_timing_gate({'phy_timing': value}, 0x109, 0x11)

    def gate(self, waivers, diagnostic=False, checked=()):
        record = {
            'timing_accepted': False,
            'timing_accepted_with_waivers': True,
            'timing_waivers_applied': waivers,
            'timing': {'internal_met': False, 'domains': []},
        }
        with contextlib.redirect_stdout(io.StringIO()):
            return slot.timing_gate(record, diagnostic, checked)

    def test_single_waiver_in_old_and_new_records(self):
        waiver = {'id': 'W-RXHOLD-1', 'board_check': 'B-RXH'}
        for value in (waiver, [waiver]):
            with self.subTest(value=value):
                with self.assertRaisesRegex(SystemExit, 'B-RXH'):
                    self.gate(value)
                self.assertEqual(self.gate(value, diagnostic=True), (slot.KIND_DIAG, False))
                self.assertEqual(self.gate(value, checked=['W-RXHOLD-1']), (slot.KIND_RELEASE, True))

    def test_every_waiver_requires_its_own_check(self):
        waivers = [{'id': 'W-A'}, {'id': 'W-B'}]
        with self.assertRaisesRegex(SystemExit, 'W-B'):
            self.gate(waivers, checked=['W-A'])
        self.assertEqual(self.gate(waivers, checked=['W-A', 'W-B']), (slot.KIND_RELEASE, True))

    def test_empty_waivers_do_not_authorize_release(self):
        for value in (None, [], {}):
            with self.subTest(value=value):
                with self.assertRaises(SystemExit):
                    self.gate(value)
                self.assertEqual(self.gate(value, diagnostic=True), (slot.KIND_DIAG, False))

    def test_malformed_waivers_are_rejected(self):
        for value in ('W-RXHOLD-1', [None], [{}], [{'id': None}], [{'id': 42}], [{'id': ' '}]):
            with self.subTest(value=value):
                with self.assertRaisesRegex(SystemExit, 'invalid timing_waivers_applied'):
                    self.gate(value, checked=[None, 42, ' '])

    def test_unwaived_timing_failure_still_blocks_release(self):
        with self.assertRaisesRegex(SystemExit, 'timing not accepted'):
            slot.timing_gate({'timing_accepted': False}, False)

    def test_accepted_timing_does_not_require_waivers(self):
        self.assertEqual(slot.timing_gate({'timing_accepted': True}, False), (slot.KIND_RELEASE, False))


if __name__ == '__main__':
    unittest.main()
