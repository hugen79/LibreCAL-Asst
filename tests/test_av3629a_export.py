import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

from librecal_asst.av3629a.export import ORDER, capture, write_s2p
from librecal_asst.av3629a.instrument import AvError


class ExportTests(unittest.TestCase):
    def test_touchstone_order_and_no_overwrite(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / 'dut.s2p'
            write_s2p(path, [300000], {s: [complex(i, -i)] for i, s in enumerate(ORDER, 1)})
            lines = path.read_text().splitlines()
            self.assertEqual(lines[1], '# Hz S RI R 50')
            self.assertEqual(list(map(float, lines[2].split())), [300000, 1,-1, 2,-2, 3,-3, 4,-4])
            with self.assertRaises(FileExistsError):
                write_s2p(path, [], {})

    @patch('librecal_asst.av3629a.export.time.sleep')
    def test_capture_and_restore(self, _):
        v = Mock()
        v.identify.return_value = 'CETC41,AV3629A,unit,1.2.5'
        v.measurements.return_value = {s: s for s in ORDER}
        v.points.return_value = 2
        v.correction_type.return_value = 'SPARSOLT'
        v.correction_on.return_value = True
        state = {'CALC:PAR:SEL?': 'S12', 'INIT:CONT?': 'ON', 'CALC:FORM?': 'MLOG',
                 'TRIG:SOUR?': 'IMM', 'SENS:SWE:TYPE?': 'LIN', 'SENS:FREQ:STAR?': '1',
                 'SENS:FREQ:STOP?': '2', '*OPC?': '1'}
        divisors = {'S21': 2j, 'S12': -.5j}

        def query(cmd, **kwargs):
            s = state['CALC:PAR:SEL?']
            if cmd == 'CALC:MATH:FUNC?':
                return 'DIV' if s in divisors else 'NORM'
            if cmd == 'CALC:DATA? SMEM':
                return f'0,{divisors[s].imag},0,{divisors[s].imag}'
            if cmd == 'CALC:DATA? FDATA':
                return '0,0' if state['CALC:FORM?'] == 'MLOG' else phase
            return state[cmd]

        v.query.side_effect = query
        v.select.side_effect = lambda s: state.update({'CALC:PAR:SEL?': s})
        v.write.side_effect = lambda cmd: state.update({cmd.split()[0]+'?': cmd.split()[1]})
        v.read_selected.side_effect = lambda s: [divisors.get(s, 1)] * 2
        phase = '0,0'
        self.assertEqual(capture(v)[1], {s: [1, 1] for s in ORDER})
        v.single_sweep.assert_called_once()
        phase = '90,90'
        with self.assertRaisesRegex(AvError, 'Panel mismatch'):
            capture(v)
        self.assertEqual(state['CALC:PAR:SEL?'], 'S12')
        self.assertEqual(state['INIT:CONT?'], 'ON')
        self.assertEqual(state['CALC:FORM?'], 'MLOG')
