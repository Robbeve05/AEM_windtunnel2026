"""Wire-key invariants of the STATUS frame sent to the Raspberry Pi HMI.

The HMI parser (HMI/backend/esp32.py parse_status) rejects a whole STATUS
frame when one key occurs twice, so a duplicate key silently takes the HMI
offline (TCP connected, no fresh status). Regression for commit 4d5abbf,
which renamed output_write_ack_valid to a second output_ack_valid.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / 'ESP32' / 'src' / 'PiCommunicationTask.c'
STRING_LITERAL = re.compile(r'"((?:[^"\\]|\\.)*)"')
# key=value tokens; keys with a printf conversion (p%d, tap_age%d_ms, i2c_%02x)
# are generated per index and checked by their pattern only.
KEY = re.compile(r'(?:^|\s)([A-Za-z_][A-Za-z0-9_%]*)=')


def status_frame_format(text):
    """Concatenated string literals of every append to the STATUS buffer."""
    start = text.index('"STATUS ')
    end = text.index('reply(buffer);', start)
    region = text[start:end]
    # Drop log calls: they print to the console, not into the frame.
    region = re.sub(r'ESP_LOG[EWID]\([^;]*;', '', region)
    return ''.join(STRING_LITERAL.findall(region))


def status_keys(text):
    return KEY.findall(status_frame_format(text))


def duplicates(keys):
    seen, repeated = set(), []
    for key in keys:
        if key in seen and key not in repeated:
            repeated.append(key)
        seen.add(key)
    return repeated


class StatusKeyTests(unittest.TestCase):
    def test_every_status_key_is_unique(self):
        keys = status_keys(SOURCE.read_text(encoding='utf-8'))
        self.assertGreater(len(keys), 100)
        self.assertEqual(duplicates(keys), [])

    def test_output_ack_keys_keep_their_hmi_names(self):
        keys = status_keys(SOURCE.read_text(encoding='utf-8'))
        # Last-write I2C ACK and confirmed-image ACK are distinct HMI fields.
        self.assertTrue({'output_write_ack_valid', 'output_ack_valid'} <= set(keys))

    def test_detects_duplicate(self):
        sample = 'x "STATUS a=%d b=%d" snprintf(" c=%d a=%d"); reply(buffer);'
        self.assertEqual(duplicates(status_keys(sample)), ['a'])


if __name__ == '__main__':
    unittest.main()
