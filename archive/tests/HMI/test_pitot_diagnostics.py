import os

os.environ['QT_QPA_PLATFORM'] = 'offscreen'
import asyncio
import time
import unittest
from unittest.mock import patch

from PySide6.QtWidgets import QApplication
from test_esp32_ethernet import FRAME

import theme
from backend.esp32 import ESP32Client, parse_status
from desktop import FlowChart, HMIWindow, pitot_reject_reason


class PitotDiagnosticsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def test_wire_types_and_invalid_numeric(self):
        frame = (
            FRAME
            + ' pitot_raw_count=8192 pitot_status_bits=0 pitot_raw_pressure_pa=-12.5 pitot_sample_seq=42 pitot_calibrated=1'
        )
        parsed = parse_status(frame)
        self.assertEqual(parsed['pitot_raw_count'], 8192)
        self.assertEqual(parsed['pitot_raw_pressure_pa'], -12.5)
        self.assertEqual(parsed['pitot_sample_seq'], 42)
        self.assertIsNone(parse_status(frame.replace('-12.5', 'nan')))

    def test_graph_sequence_calibration_invalid_and_stale(self):
        with patch.object(HMIWindow, '_get', lambda *a, **k: None):
            w = HMIWindow()
        d = dict(
            pitot_sample_seq=1,
            pitot_age_ms=0,
            pitot_read_ok=1,
            pitot_valid=0,
            pitot_calibrated=0,
            pitot_raw_pressure_pa=-20.0,
            pitot_corrected_pressure_pa=2.0,
            pitot_filtered_pressure_pa=1.0,
            pitot_airspeed_ms=0.0,
        )
        data = dict(pitot_diagnostics=d, pitot_transport_fresh=True)
        w._render_pitot(data)
        self.assertEqual(w.pitot_state.text(), 'CALIBRATING')
        self.assertEqual(len(w.pitot_history), 1)
        self.assertIsNone(w.pitot_history[0]['speed'])
        w._render_pitot(data)
        self.assertEqual(len(w.pitot_history), 1)
        d.update(pitot_sample_seq=2, pitot_calibrated=1, pitot_valid=1, pitot_airspeed_ms=3.0)
        w._render_pitot(data)
        self.assertEqual(w.pitot_state.text(), 'LIVE')
        self.assertEqual(w.pitot_speed_chart.points[-1]['speed'], 3.0)
        self.assertLess(w.pitot_chart.y_min, 0)
        # One failed read keeps the held firmware value: no INVALID flicker.
        d.update(pitot_sample_seq=3, pitot_read_ok=0, pitot_acquisition_result='I2C_NACK')
        w._render_pitot(data)
        self.assertEqual(w.pitot_state.text(), 'LIVE')
        self.assertEqual(w.pitot_speed_chart.points[-1]['speed'], 3.0)
        # The firmware dropped the held value: show its reason.
        d.update(pitot_sample_seq=4, pitot_valid=0, pitot_reject_reason='EXPIRED')
        w._render_pitot(data)
        self.assertEqual(w.pitot_state.text(), 'INVALID · I2C_NACK')
        d.update(pitot_read_ok=1, pitot_valid=1, pitot_reject_reason='NONE', pitot_acquisition_result='OK')
        w.pitot_last_progress -= 1
        w._render_pitot(data)
        self.assertEqual(w.pitot_state.text(), 'STALE')
        data['pitot_transport_fresh'] = False
        w._render_pitot(data)
        self.assertEqual(w.pitot_state.text(), 'STALE')
        w.pitot_chart.grab()
        w.close()

    def test_reject_reason_prefers_specific_acquisition_result(self):
        self.assertIsNone(pitot_reject_reason({}))
        self.assertIsNone(pitot_reject_reason({'pitot_reject_reason': 'NONE'}))
        self.assertEqual(
            pitot_reject_reason({'pitot_reject_reason': 'NO_MEASUREMENT', 'pitot_acquisition_result': 'I2C_NACK'}),
            'I2C_NACK',
        )
        self.assertEqual(
            pitot_reject_reason({'pitot_reject_reason': 'SENSOR_DIAGNOSTIC', 'pitot_acquisition_result': 'I2C_NACK'}),
            'SENSOR_DIAGNOSTIC',
        )
        self.assertEqual(
            pitot_reject_reason({'pitot_reject_reason': 'EXPIRED', 'pitot_acquisition_result': 'OK'}), 'EXPIRED'
        )

    def test_overview_note_shows_reject_reason(self):
        with patch.object(HMIWindow, '_get', lambda *a, **k: None):
            w = HMIWindow()
        drive = dict(stale=False, state='READY', mode='MANUAL', fault='NONE', sensor_ok=0, motor_ok=1)
        data = dict(
            esp32=drive,
            sample={},
            system={'connection': 'ONLINE'},
            pitot_diagnostics=dict(pitot_reject_reason='NO_MEASUREMENT', pitot_acquisition_result='I2C_NACK'),
        )
        w._render_flow(data, drive, live=False, online=True)
        self.assertEqual(w.airspeed_note.text(), 'Pitot invalid · I2C_NACK')
        data['pitot_diagnostics'] = {}
        w._render_flow(data, drive, live=False, online=True)
        self.assertEqual(w.airspeed_note.text(), 'No Pitot data')
        w.close()


def series_pixels(chart, color):
    image = chart.grab().toImage()
    return [
        (x, y) for x in range(image.width()) for y in range(image.height()) if image.pixelColor(x, y).name() == color
    ]


class FlowChartPaintTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app = QApplication.instance() or QApplication([])

    def setUp(self):
        self.chart = FlowChart((('speed', 0, False),), 'Airspeed [m/s]')
        self.chart.resize(600, 300)
        self.chart.show()
        self.color = theme.current().colors.graph_series[0]

    def tearDown(self):
        self.chart.close()

    def test_zero_airspeed_line_is_painted_on_baseline(self):
        # Stationary fan: ~0 m/s lies on the baseline and must stay visible.
        now = time.monotonic()
        self.chart.set_points([{'t': now - 10 + i * 0.1, 'speed': 0.0} for i in range(100)], 45)
        pixels = series_pixels(self.chart, self.color)
        self.assertGreater(len(pixels), 100)
        self.assertGreater(max(x for x, _ in pixels) - min(x for x, _ in pixels), 50)

    def test_isolated_sample_between_gaps_is_painted(self):
        now = time.monotonic()
        self.chart.set_points([{'t': now - 2}, {'t': now - 1, 'speed': 20.0}, {'t': now - 0.5}, {'t': now}], 45)
        self.assertTrue(series_pixels(self.chart, self.color))

    def test_window_overview_chart_receives_and_paints_samples(self):
        with patch.object(HMIWindow, '_get', lambda *a, **k: None):
            w = HMIWindow()
        w.resize(1600, 900)
        w.show()
        for seq in range(1, 21):
            speed = 0.2
            drive = dict(stale=False, state='READY', mode='MANUAL', fault='NONE', sensor_ok=1, pv=speed, motor_ok=1)
            w._on_status(
                dict(
                    simulation=False,
                    sensor_fresh=True,
                    pitot_transport_fresh=True,
                    esp32=drive,
                    sample=dict(airspeed_ms=speed, host_timestamp=f'ts{seq}'),
                    pitot_diagnostics=dict(
                        pitot_sample_seq=seq,
                        pitot_age_ms=5,
                        pitot_read_ok=seq % 2,  # Intermittent NACKs.
                        pitot_valid=1,
                        pitot_calibrated=1,
                        pitot_raw_pressure_pa=0.02,
                        pitot_corrected_pressure_pa=0.02,
                        pitot_filtered_pressure_pa=0.02,
                        pitot_airspeed_ms=speed,
                    ),
                    measurement={},
                    system={'connection': 'ONLINE'},
                    events=[],
                ),
                None,
            )
            w.pitot_last_progress = time.monotonic()
        self.assertEqual(len(w.chart.points), 20)
        self.assertEqual(len([p for p in w.pitot_history if p.get('speed') is not None]), 20)
        self.assertTrue(series_pixels(w.chart, self.color))
        w.close()


class PitotTCPTests(unittest.IsolatedAsyncioTestCase):
    async def test_tcp_calibration_sequences_reach_controller(self):
        from types import SimpleNamespace

        from main import Controller

        c = Controller.__new__(Controller)
        c.calibration = SimpleNamespace(publish=lambda _: None)
        received = []
        ready = asyncio.Event()

        async def callback(frame):
            await c._esp32_status(frame)
            received.append(c.esp32_frame.copy())
            if len(received) >= 3:
                ready.set()

        async def handler(reader, writer):
            try:
                for seq in (1, 1, 2):
                    line = (
                        FRAME.replace('sensor_ok=1', 'sensor_ok=0')
                        + f' pitot_sample_seq={seq} pitot_zero_samples=5 pitot_calibrated=0 pitot_raw_pressure_pa=12.5'
                    )
                    wire = (line + '\n').encode()
                    writer.write(wire[:25])
                    await writer.drain()
                    writer.write(wire[25:])
                    await writer.drain()
                    await asyncio.sleep(0.02)
                await reader.read()
            finally:
                writer.close()
                await writer.wait_closed()

        server = await asyncio.start_server(handler, '127.0.0.1', 0)
        client = ESP32Client('127.0.0.1', server.sockets[0].getsockname()[1])
        task = asyncio.create_task(client.run(callback, lambda *a: None))
        try:
            await asyncio.wait_for(ready.wait(), 2)
            self.assertEqual([f['pitot_sample_seq'] for f in received[:3]], [1, 1, 2])
            self.assertEqual(c.esp32_frame['pitot_raw_pressure_pa'], 12.5)
        finally:
            task.cancel()
            await asyncio.gather(task, return_exceptions=True)
            server.close()
            await server.wait_closed()


if __name__ == '__main__':
    unittest.main()
