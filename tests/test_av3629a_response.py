import unittest
from unittest.mock import Mock, patch

from librecal_asst.av3629a.instrument import AvError
from librecal_asst.av3629a.response import display_response, response_divisor


class ResponseTests(unittest.TestCase):
    def test_complex_response(self):
        raw, ref = [1j, .8-.4j], [.5+.1j, -.6j]
        for m, s, d in zip(raw, ref, response_divisor(raw, ref)):
            self.assertAlmostEqual(m / d, s)

    def test_invalid_through(self):
        for raw, ref in [([], []), ([1], []), ([0], [1]), ([1], [0]), ([float('nan')], [1])]:
            with self.assertRaises(AvError):
                response_divisor(raw, ref)

    def test_occupied_memory_protected(self):
        v, cal = Mock(), Mock()
        v.identify.return_value = 'CETC41,AV3629A,unit,1.2.5'
        v.measurements.return_value = {'S12': 'trace'}
        v.query.side_effect = ['trace', 'MLOG', 'NORM', 'OFF', 'LIN', 'ON', '1,0,1,0']
        with self.assertRaisesRegex(AvError, 'occupied'):
            display_response(v, cal)
        v.write.assert_not_called()
        cal.set_port.assert_not_called()

    @patch('librecal_asst.av3629a.response.time.sleep')
    @patch('librecal_asst.av3629a.response.interp_params', return_value=[[], [], [1, 1]])
    def test_failed_load_disables_div_and_releases_ports(self, *_):
        v, cal = Mock(), Mock()
        v.identify.return_value = 'CETC41,AV3629A,unit,1.2.5'
        v.measurements.return_value = {'S12': 'trace'}
        v.axis.return_value = [1, 2]
        v.points.return_value = 2
        v.read_selected.return_value = [1, 1]
        cal.identify.return_value = {'stable': True}
        cal.get_port.return_value = 'NONE'
        cal.coefficient.return_value = [(1, []), (2, [])]
        modes, triggers = iter(['NORM', 'DIV']), iter(['ON', 'OFF'])

        def query(cmd, **kwargs):
            if cmd == 'CALC:MATH:FUNC?':
                return next(modes)
            if cmd == 'INIT:CONT?':
                return next(triggers)
            return {'CALC:PAR:SEL?': 'trace', 'CALC:FORM?': 'MLOG', 'SENS:CORR:STAT?': 'OFF',
                    'SENS:SWE:TYPE?': 'LIN', 'CALC:DATA? SMEM': '1,0,1,0', '*OPC?': '1',
                    'CALC:DATA? FDATA': '0,0'}[cmd]

        v.query.side_effect = query
        with self.assertRaisesRegex(AvError, 'isolation'):
            display_response(v, cal, replace=True)
        self.assertEqual([c.args[0] for c in v.write.call_args_list[-2:]],
                         ['CALC:MATH:FUNC NORM', 'INIT:CONT ON'])
        self.assertEqual([c.args for c in cal.set_port.call_args_list[-2:]],
                         [(1, 'NONE'), (2, 'NONE')])
