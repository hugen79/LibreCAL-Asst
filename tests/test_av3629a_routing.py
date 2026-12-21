import unittest
from unittest.mock import Mock, patch
from types import SimpleNamespace

from librecal_asst.av3629a import cli
from librecal_asst.av3629a.instrument import AV3629A, AvError


class RoutingTests(unittest.TestCase):
    def device(self, lag):
        v = AV3629A.__new__(AV3629A)
        pending = ['S'] * lag

        def query(cmd, **kwargs):
            if cmd == 'CALC:FORM?':
                return 'MLOGarithmic'
            if cmd == 'SENS:SWE:POIN?':
                return '2'
            if cmd == 'SYST:ERR?':
                return '0,"No Errors"'
            self.assertIn(cmd, ['CALC:DATA? SDATA', 'CALC:DATA? FDATA'])
            pending.append(cmd.split()[1][0])
            return '1,2,3,4' if pending.pop(0) == 'S' else '1,2'

        v.query = Mock(side_effect=query)
        v.write = Mock()
        v.close = Mock()
        return v, pending

    def test_immediate_replies(self):
        v, _ = self.device(0)
        v.check_data_routing()
        v.write.assert_not_called()

    def test_delayed_selectors_block_seed_and_leave_sdata(self):
        for lag in (1, 2, 12):
            v, pending = self.device(lag)
            with self.assertRaisesRegex(AvError, 'Unsafe'):
                v.seed_error_arrays()
            self.assertEqual(pending, ['S'] * lag)
            v.write.assert_not_called()

    def test_cli_refuses_before_sweep_or_hand_back(self):
        for func in (cli.cmd_calibrate, cli.cmd_verify):
            v, _ = self.device(12)
            with patch.object(cli, 'AV3629A', return_value=v), self.assertRaises(AvError):
                cli._open(SimpleNamespace(host='test', port=1024, func=func))
            v.close.assert_called_once()
            v.write.assert_not_called()

    def test_readback_failure_never_applies(self):
        v, _ = self.device(0)
        v.seed_error_arrays = Mock()
        v._write_terms = Mock()
        v._readback = Mock(return_value=1)
        v._apply = Mock()
        with self.assertRaisesRegex(AvError, 'refusing'):
            v.apply_terms(None)
        v._apply.assert_not_called()
