"""STATUS frames shaped exactly like the firmware's must reach the HMI.

The frame is generated from the STATUS format strings in
ESP32/src/PiCommunicationTask.c, so a firmware key that the HMI parser
rejects (e.g. a duplicate key, regression of commit 4d5abbf) fails here.
"""

import asyncio
import importlib.util
import re
import unittest
from pathlib import Path

from backend import esp32
from backend.esp32 import ESP32Client, parse_status, parse_status_checked

ROOT = Path(__file__).resolve().parents[3]
FIRMWARE = ROOT / 'ESP32' / 'src' / 'PiCommunicationTask.c'
_spec = importlib.util.spec_from_file_location(
    'status_keys', ROOT / 'archive' / 'tests' / 'ESP32' / 'test_status_keys.py'
)
status_keys = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(status_keys)

# Representative values for string fields the parser validates.
OVERRIDES = {'mode': 'AUTO', 'state': 'READY', 'fault': 'NONE', 'last_fault': 'NONE'}
TOKEN = re.compile(r'([A-Za-z_][A-Za-z0-9_%]*)=(%[-0-9.]*l?[dufsx])')


def firmware_shaped_status(source_text):
    """One STATUS line with every key the firmware sends, in firmware order."""
    fields = []
    for key, conversion in TOKEN.findall(status_keys.status_frame_format(source_text)):
        key = key.replace('%d', '0')
        if key in OVERRIDES:
            value = OVERRIDES[key]
        elif conversion.endswith('f'):
            value = '1.000'
        elif conversion.endswith('s'):
            value = 'OK'
        else:
            value = '1'
        fields.append(f'{key}={value}')
    return 'STATUS ' + ' '.join(fields)


class FirmwareStatusFrameTests(unittest.TestCase):
    def test_firmware_shaped_frame_is_accepted(self):
        line = firmware_shaped_status(FIRMWARE.read_text(encoding='utf-8'))
        self.assertGreater(len(line.split()), 100)
        data, reason = parse_status_checked(line)
        self.assertIsNone(reason)
        self.assertEqual(data['output_write_ack_valid'], 1)
        self.assertEqual(data['output_ack_valid'], 1)

    def test_duplicate_key_reason(self):
        line = firmware_shaped_status(FIRMWARE.read_text(encoding='utf-8')) + ' output_ack_valid=0'
        self.assertIsNone(parse_status(line))
        self.assertEqual(parse_status_checked(line), (None, 'duplicate key output_ack_valid'))


class StatusRejectLoggingTests(unittest.IsolatedAsyncioTestCase):
    async def test_rejection_logged_once_per_reason(self):
        good = firmware_shaped_status(FIRMWARE.read_text(encoding='utf-8'))
        bad = good + ' output_ack_valid=0'
        client = ESP32Client('127.0.0.1', 1)
        client._reader = asyncio.StreamReader()
        client._reader.feed_data(f'{bad}\n{bad}\n{good}\n'.encode('ascii'))
        client._reader.feed_eof()
        with self.assertLogs(esp32.logger, 'WARNING') as logs:
            with self.assertRaises(ConnectionError):
                await client._read(lambda frame: None)
        rejected = [m for m in logs.output if 'STATUS rejected' in m]
        self.assertEqual(len(rejected), 1)
        self.assertIn('duplicate key output_ack_valid', rejected[0])
        self.assertGreater(client._last, 0)  # The valid frame was still taken.


if __name__ == '__main__':
    unittest.main()
