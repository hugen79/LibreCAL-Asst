import unittest
from unittest.mock import Mock

from librecal_asst.av3656b import (AV3656B, AvError, KEYS, banks, compare, parse_coef, addressed,
                                   _Channel, _missing_channel, _native_save_warning, _seed_filename,
                                   _window_max_states, _restore_window_max_states)
from librecal_asst.solvers import PortTerms


class HybridTests(unittest.TestCase):
    def test_native_save_warning_and_seed_name(self):
        self.assertTrue(_native_save_warning("Can't complete calibration(can't complete integrant standard calibration)"))
        self.assertTrue(_native_save_warning('无法完成校准'))
        self.assertFalse(_native_save_warning('No Errors'))
        self.assertTrue(_seed_filename('LibreCAL-init.cst'))
        self.assertFalse(_seed_filename('bad name.cst'))
        self.assertFalse(_seed_filename('LibreCAL-init'))

    def test_seed_generation_is_ch1_only(self):
        dev = AV3656B.__new__(AV3656B)
        dev.channel = 2
        dev.link = Mock(channel=2)
        cal = Mock()
        with self.assertRaisesRegex(AvError, 'CH1 only'):
            dev.generate_seed(cal)
        cal.identify.assert_not_called()

    def test_generate_seed_refuses_existing_file_and_other_kits(self):
        for kit, files, error in (
                ('85033E', {'librecal-init.cst': '1'}, 'already exists'),
                ('85032F', {}, '85033E')):
            dev = AV3656B.__new__(AV3656B)
            v = dev.link = Mock(channel=1)
            v.query.side_effect = [kit, '10']
            dev._snapshot = Mock(return_value={'layout': 1})
            dev._memory_files = Mock(return_value=files)
            cal = Mock()
            cal.identify.return_value = {'stable': True, 'ports': 4}
            cal.get_port.return_value = 'NONE'
            with self.assertRaisesRegex(AvError, error):
                dev.generate_seed(cal)
            v.write.assert_not_called()

    def test_missing_channel_messages(self):
        for text in ('Channel not found.', '通道不存在', '没有发现通道', '未找到通道',
                     '通道未发现。', '通道未找到。'):
            self.assertTrue(_missing_channel(text))
        for text in ('No Errors', '没有错误', '', 'CH1'):
            self.assertFalse(_missing_channel(text))

    def test_window_max_state_capture_and_restore(self):
        v = Mock()
        v.query.side_effect = ['ON', 'OFF']
        self.assertEqual(_window_max_states(v, {1, 2}), {1: True, 2: False})
        v.check.assert_called_with('window maximize state')
        v.reset_mock()
        v.query.side_effect = ['OFF', 'ON']
        _restore_window_max_states(v, {1: True, 2: False})
        self.assertEqual([c.args[0] for c in v.command.call_args_list],
                         ['DISP:WIND1:MAX ON', 'DISP:WIND2:MAX OFF'])

    def test_supported_seed_layouts(self):
        dev = AV3656B.__new__(AV3656B)
        v = dev.link = Mock()
        v.channel = 1
        one = 'CH1_WIN1_LINE1_PARAM1,S11'
        four = ('CH1_WIN1_LINE1_PARAM1,S11,CH1_WIN1_LINE2_PARAM2,S21,'
                'CH1_WIN1_LINE3_PARAM3,S12,CH1_WIN1_LINE4_PARAM4,S22')
        v.query.side_effect = [one, '1']
        self.assertEqual(dev._layout(), 1)
        v.query.side_effect = [four, '1,2,3,4']
        self.assertEqual(dev._layout(), 4)
        v.query.side_effect = [four, '1,2,3']
        with self.assertRaises(AvError):
            dev._layout()

    def test_auto_init_skips_when_solt2_ready(self):
        dev = AV3656B.__new__(AV3656B)
        v = dev.link = Mock()
        v.channel = 1
        v.query.side_effect = ['SPARSOLT', 'SOLT2']
        dev.calibrate = Mock(return_value={'ok': True})
        log = lambda _: None
        cal = object()
        self.assertEqual(dev.calibrate_auto(cal, log=log), {'ok': True})
        dev.calibrate.assert_called_once_with(cal, log=log)
        v.write.assert_not_called()

    def test_auto_init_generates_missing_seed(self):
        dev = AV3656B.__new__(AV3656B)
        v = dev.link = Mock()
        v.channel = 1
        v.query.side_effect = ['NONE', 'NONE']
        dev._snapshot = Mock(return_value={'layout': 1})
        dev._memory_files = Mock(return_value={})
        dev.generate_seed = Mock(return_value={'ok': True})
        dev.calibrate = Mock()
        log = lambda _: None
        cal = object()
        self.assertEqual(dev.calibrate_auto(cal, log=log), {'ok': True})
        dev.generate_seed.assert_called_once_with(cal, log=log, seed='LibreCAL-init.cst')
        v.write.assert_not_called()
        dev.calibrate.assert_not_called()

    def test_aliased_slots_are_not_applied(self):
        from unittest.mock import patch
        dev = AV3656B.__new__(AV3656B)
        v = dev.link = Mock()
        v.query.return_value = '1'
        slots = {key: [complex(i), complex(i, 1)] for i, key in enumerate(KEYS, 1)}
        coef = dict(slots)
        coef['ES,2,2'] = slots['ET,1,2']
        dev._coef = Mock(side_effect=coef.__getitem__)
        memory = {}
        def scorr(index, values=None):
            address = (index - 1) % 3 if index != 12 else 3
            if values is None:
                return memory[address]
            memory[address] = values
        v._scorr.side_effect = scorr
        with patch('librecal_asst.av3656b.time.sleep'), self.assertRaisesRegex(AvError, 'pre-apply SCORR1'):
            dev._upload(coef, slots)
        v._apply.assert_not_called()

    def test_batch_rejects_invalid_channel_list_before_io(self):
        from librecal_asst.av3656batch import batch
        cal = Mock()
        for channels in ([], [1,1], [0], [1,65]):
            with self.assertRaises(AvError):
                batch('unused', channels, cal)
        cal.identify.assert_not_called()

    def test_software_export_rejects_mismatched_sweep(self):
        device = AV3656B.__new__(AV3656B)
        device.link = Mock(channel=1)
        device.link.identify.return_value = 'sim'
        device.inspect = Mock()
        device.freq = [100000., 200000.]
        device.bw = 300
        with self.assertRaisesRegex(AvError, 'profile mismatch'):
            device.export(dict(mode='software-only', idn='sim', channel=1,
                               freq=[100000., 200000.], ifbw=30000), 'unused.s2p')
        device.link.write.assert_not_called()

    def test_software_export_order_and_no_upload(self):
        import tempfile
        from pathlib import Path
        from librecal_asst.av3656b import PARAMS
        device = AV3656B.__new__(AV3656B)
        v = device.link = Mock(channel=1)
        v.identify.return_value = 'sim'
        v.correction_on.return_value = False
        v.query.side_effect = ['trace', 'ON', '1', 'IMMediate']
        v.measurements.return_value = {'S11': 'trace'}
        device.inspect = Mock()
        device.freq = [100000., 200000.]
        device.grid = Mock(return_value=device.freq)
        device.bw = v.ifbw.return_value = 300
        device.sample = Mock(return_value={s: [complex(i/10,-i/10)]*2 for i,s in enumerate(PARAMS,1)})
        profile = dict(mode='software-only', idn='sim', channel=1, freq=device.freq, ifbw=300,
                       terms={k: [[int(k[:2] in ('ER','ET')),0]]*2 for k in KEYS})
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)/'check.s2p'
            device.export(profile, path)
            self.assertEqual(list(map(float, path.read_text().splitlines()[1].split())),
                             [100000., .1,-.1,.2,-.2,.3,-.3,.4,-.4])
        v.set_correction.assert_not_called()
        self.assertEqual([x.args[0] for x in v.command.call_args_list], ['INIT:CONT OFF', 'INIT:CONT ON'])

    def test_kit_classes_are_not_standard_numbers(self):
        dev = AV3656B.__new__(AV3656B)
        dev.inspect = Mock()
        dev.link = Mock()
        data = {'SEL': '10', 'NAME': '85033E'}
        for i, order in enumerate(('2,7','1,5','3,6','4','7,2','5,1','6,3','4'), 1):
            data[f'OLIST{i}'], data[f'ORD{i}'] = order, order[0]
        for i, label in enumerate(('SHORT M','OPEN M','LOAD M','THRU','SHORT F','LOAD F','OPEN F'), 1):
            data[f'STAN{i}:LAB'] = label
        def query(cmd):
            self.assertTrue(cmd.endswith('?'))
            return data[cmd[len('SENS:CORR:COLL:CKIT:'):-1]]
        dev.link.query.side_effect = query
        kit, classes = dev.kit_info()
        self.assertEqual(kit, ('10','85033E'))
        self.assertEqual(classes['S11A'], [(2,'OPEN M'), (7,'OPEN F')])
        self.assertEqual(classes['S22B'][0], (5,'SHORT F'))
        data['ORD1'] = '1'
        with self.assertRaises(AvError):
            dev.kit_info()
        dev.link.write.assert_not_called()

    def test_internal_window_blocks_even_complete_traces(self):
        link = _Channel.__new__(_Channel)
        link.query = Mock(side_effect=['1,33', 'No Errors'])
        link.write = Mock()
        with self.assertRaisesRegex(AvError, 'window 33'):
            with link.temporary_traces():
                self.fail('must stop before making changes')
        link.write.assert_not_called()

    def test_uninitialized_channel_never_touches_module(self):
        dev = AV3656B.__new__(AV3656B)
        dev.inspect = Mock(return_value=(201, 1e5, 8.5e9, 30000))
        dev.link = Mock()
        dev.link.query.return_value = 'NONE'
        cal = Mock()
        with self.assertRaisesRegex(AvError, 'not initialized'):
            dev.calibrate(cal, log=lambda _: None)
        dev.link.write.assert_not_called()
        cal.identify.assert_not_called()

    def test_channel_scope(self):
        for cmd, expected in [('INIT:IMM','INIT3:IMM'), ('INIT:CONT OFF','INIT:CONT OFF'),
                              ('CALC:DATA? SCORR12','CALC3:DATA? SCORR12'),
                              ('SENS:CORR:COEF:SAVE','SENS3:CORR:COEF:SAVE'),
                              ('CALC1:PAR:SEL?', 'CALC1:PAR:SEL?'), ('*OPC?', '*OPC?')]:
            self.assertEqual(addressed(cmd, 3), expected)

    def test_avoid_redundant_off(self):
        link = _Channel.__new__(_Channel)
        link.query = Mock(return_value='0')
        link.write = Mock()
        link.set_correction(False)
        link.write.assert_not_called()

    def test_count_prefix(self):
        for reply in ('2,1,2,3,4', '1,2,3,4'):
            self.assertEqual(parse_coef(reply, 2), [1+2j, 3+4j])
        for invalid in ('1,1,2,3,4', '1,2', '1,2,nan,4', '1,2,3,9e99'):
            with self.assertRaises(AvError):
                parse_coef(invalid, 2)

    def test_reverse_slot(self):
        terms = PortTerms([1., 2.], (1, 2))
        for idx, key in enumerate(KEYS, 1):
            name, r, s = key.split(',')
            target = int(r) if r == s else (int(r), int(s))
            getattr(terms, name.lower())[target] = [complex(idx), complex(idx, 1)]
        coef, slots = banks(terms)
        self.assertEqual(coef['ES,2,2'], [12, 12+1j])
        self.assertEqual(terms.es[2], [8, 8+1j])
        self.assertEqual([slots[k][0] for k in KEYS], list(range(1, 13)))
        self.assertEqual([k for k in KEYS if coef[k] != slots[k]], ['ES,2,2'])

    def test_reject_unknown_firmware_before_io(self):
        dev = AV3656B.__new__(AV3656B)
        dev.link = Mock()
        dev.link.identify.return_value = 'CETC41,AV3656B,example,1.3.1'
        with self.assertRaises(AvError):
            dev.inspect()
        dev.link.write.assert_not_called()

    def test_check_every_point(self):
        for trace in ([0, .1, 0], [0, float('inf'), 0], [0, 0]):
            with self.assertRaises(AvError):
                compare(trace, [0, 0, 0], 'S12', .05)
