import unittest
from unittest.mock import Mock

from librecal_asst.av3629a.instrument import AV3629A, AvError, _error_is_clean


class ErrorQueueTests(unittest.TestCase):
    def test_localized_empty_queue(self):
        for reply in ['No Errors\n', '没有错误', '无错误', 'No error', '0', '+0,"No error"', '0,No error']:
            with self.subTest(reply=reply):
                self.assertTrue(_error_is_clean(reply))

    def test_reject_bad_or_missing_replies(self):
        for reply in ['', '<no answer>', 'No Errors pending?', '-113,No error', '该轨迹已经存在。']:
            with self.subTest(reply=reply):
                self.assertFalse(_error_is_clean(reply))

    def test_english_queue(self):
        device = AV3629A.__new__(AV3629A)
        error = 'Not query command.DISP:WIND1:TRAC2:FEED?【Err】'
        device.error = Mock(side_effect=[error, 'No Errors', error])
        self.assertEqual(device.drain_errors(), [error])
        with self.assertRaises(AvError):
            device.check('read')
