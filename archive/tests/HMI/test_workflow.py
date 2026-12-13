import csv
import json
import tempfile
import time
import unittest
from pathlib import Path
from unittest.mock import patch

from fastapi.testclient import TestClient

import main
from backend.cp import calculate_cp
from backend.measurements import Measurements
from backend.models import Tap


class WorkflowTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.base = Path(self.temp.name)
        (self.base / 'config').mkdir()
        config = json.loads((main.BASE / 'config/config.json').read_text())
        config['simulation'] = True
        config['simulate_usb'] = True
        (self.base / 'config/config.json').write_text(json.dumps(config))
        self.controller = main.Controller(self.base)
        self.patch = patch.object(main, 'Controller', return_value=self.controller)
        self.patch.start()
        self.client = TestClient(main.app).__enter__()

    def tearDown(self):
        self.client.__exit__(None, None, None)
        self.patch.stop()
        self.temp.cleanup()

    def post(self, path, body=None):
        result = self.client.post('/api/' + path, json=body or {})
        self.assertEqual(result.status_code, 200, result.text)
        return result.json()

    def test_full_workflow_and_independent_controls(self):
        self.controller.simulation = False
        self.assertEqual(self.client.post('/api/measurement/start', json={'name': 'Test'}).status_code, 400)
        self.assertEqual(self.client.post('/api/tunnel/setpoint', json={'airspeed_ms': 41}).status_code, 400)
        self.assertEqual(self.client.post('/api/measurement/start', json={'name': '../bad'}).status_code, 422)
        self.controller.simulation = True
        self.post('tunnel/setpoint', {'airspeed_ms': 1})
        self.post('tunnel/start')
        # Drive the physics deterministically rather than waiting for spin-up.
        self.controller.tunnel.read(20)
        self.assertEqual(self.controller.tunnel.state, 'RUNNING')
        self.post('tunnel/setpoint', {'airspeed_ms': 15})
        self.controller.tunnel.read(20)
        started = self.post('measurement/start', {'name': 'Verification_Run_01'})
        self.assertEqual(self.client.post('/api/measurement/start', json={'name': 'Duplicate'}).status_code, 400)
        time.sleep(0.25)
        # A remote STOP stops the fan but leaves the recording running.
        self.post('tunnel/stop')
        self.assertEqual(self.controller.tunnel.state, 'STOPPING')
        self.assertEqual(self.controller.measurements.state, 'RECORDING')
        result = self.post('measurement/stop')
        self.assertGreater(result['samples'], 0)
        folder = self.controller.measurements.folder_for(started['id'])
        self.assertEqual(
            {p.name for p in folder.iterdir()},
            {'raw_data.csv', 'processed_data.csv', 'cp_curve.csv', 'experiment.json'},
        )
        with (folder / 'raw_data.csv').open() as stream:
            rows = list(csv.DictReader(stream))
        self.assertEqual(len(rows), result['samples'])
        self.assertIn('host_timestamp', rows[0])
        curve = self.post(f"measurements/{started['id']}/cp", {'air_density': 1.2})
        self.assertTrue(all(p['cp'] is not None for p in curve))
        self.post('storage/export/' + started['id'])
        self.assertTrue((self.controller.storage.usb / started['id'] / 'raw_data.csv').exists())
        self.assertTrue(folder.exists())
        self.assertTrue(self.client.get('/api/measurements').json()[0]['exported'])
        self.post('storage/eject')
        self.assertEqual(self.client.post('/api/storage/export/' + started['id']).status_code, 400)
        self.post('storage/reconnect')
        self.post('storage/export-all')
        self.assertEqual(self.client.get('/api/measurements/' + started['id']).status_code, 200)

    def test_dynamic_tuning_endpoint_is_advisory_and_keeps_saved_fit(self):
        identifier = '20261107T120000-abcdef12'
        folder = self.controller.calibration.directory / identifier
        folder.mkdir(parents=True)
        fit = dict(advisory_only=True, transitions=[dict(K_ms_per_hz=0.8, tau_s=2, L_s=0.2, model_valid=False)])
        path = folder / 'dynamics.json'
        path.write_text(json.dumps(fit), encoding='utf-8')
        result = self.client.get(f'/api/calibration/fan/runs/{identifier}/dynamics?lambda_s=0.8')
        self.assertEqual(result.status_code, 200, result.text)
        candidate = result.json()['transitions'][0]['candidate_pi']
        self.assertEqual(candidate['kp'], 2.5)
        # Ti = Ti_base / KI_SCALE (Ki scale 1.5 in AppConfig.h and fan_dynamics).
        self.assertAlmostEqual(candidate['ti_s'], 2 / 1.5)
        self.assertEqual(json.loads(path.read_text()), fit)
        for value in ('nan', 'inf', '0', '-1', '61'):
            self.assertEqual(
                self.client.get(f'/api/calibration/fan/runs/{identifier}/dynamics?lambda_s={value}').status_code, 400
            )
        del fit['transitions'][0]['L_s']
        path.write_text(json.dumps(fit), encoding='utf-8')
        legacy = self.client.get(f'/api/calibration/fan/runs/{identifier}/dynamics')
        self.assertEqual(legacy.status_code, 200)
        self.assertNotIn('candidate_pi', legacy.json()['transitions'][0])

    def test_simulated_cp_and_real_cp_gate(self):
        self.controller.config.pressure_taps = [Tap(name='p1', x_c=0.5, surface='upper')]
        m = self.controller.measurements
        m.start('Simulated_Cp', 25)
        m.append(dict(airspeed_ms=10.0, static_pressure_pa=100000, pressure_pa=[99950], errors=[]), 10.0)
        result = m.stop()
        curve = m.recalculate(result['id'], 1.0)
        self.assertEqual(len(curve), 1)
        self.assertAlmostEqual(curve[0]['cp'], -1.0)
        meta_path = m.folder / 'experiment.json'
        metadata = json.loads(meta_path.read_text())
        metadata['config']['simulation'] = False
        meta_path.write_text(json.dumps(metadata))
        with self.assertRaises(ValueError):
            m.recalculate(result['id'], 1.0)

    def test_remote_stop_simulation(self):
        self.post('tunnel/start')
        self.controller.tunnel.read(20)
        self.post('tunnel/stop')
        self.assertIn(self.controller.tunnel.state, ('STOPPING', 'STOPPED'))
        self.assertEqual(self.controller.events[0]['message'], 'Remote STOP requested')

    def test_remote_stop_esp32_uses_controlled_stop_command(self):
        sent = []

        class FakeEsp32:
            def __init__(self, error=None):
                self.error = error

            async def command(self, command):
                sent.append(command)
                if self.error is not None:
                    raise self.error
                return 'OK STOP_REQUESTED'

        c = self.controller
        with (
            patch.object(c, 'simulation', False),
            patch.object(c, 'esp32_mode', True),
            patch.object(c, 'status', lambda: {'stub': True}),
            patch.object(c, 'esp32', FakeEsp32()),
        ):
            self.assertEqual(self.client.post('/api/tunnel/stop').status_code, 200)
            self.assertEqual(sent, ['STOP'])
            for error in (ConnectionError('stale'), TimeoutError()):
                c.esp32 = FakeEsp32(error)
                result = self.client.post('/api/tunnel/stop')
                self.assertEqual(result.status_code, 503)
                self.assertIn('physical STOP', result.json()['detail'])
        self.assertEqual(sent, ['STOP', 'STOP', 'STOP'])

    def test_websocket_reconnect(self):
        for _ in range(2):
            with self.client.websocket_connect('/ws/live') as socket:
                frame = socket.receive_json()
                self.assertIn('measurement', frame)
                self.assertTrue(frame['simulation'])

    def test_pressure_filter_setting_persists_and_validates(self):
        result = self.post('settings/pressure-filter', {'cutoff_hz': 2.5})
        self.assertEqual(result, {'cutoff_hz': 2.5, 'command_sent': False, 'device_confirmed': False})
        self.assertEqual(self.controller.config.filter_cutoff_hz, 2.5)
        saved = json.loads((self.base / 'config/config.json').read_text())
        self.assertEqual(saved['filter_cutoff_hz'], 2.5)
        self.assertEqual(self.client.get('/api/status').json()['pressure_filter']['configured_cutoff_hz'], 2.5)
        self.assertEqual(self.client.post('/api/settings/pressure-filter', json={'cutoff_hz': 10.1}).status_code, 422)

    def test_recording_rate_limits_only_saved_samples(self):
        measurements = self.controller.measurements
        measurements.start('Rate_Limited', 1)
        sample = {'airspeed_ms': 2.0, 'pressure_pa': [], 'errors': []}
        self.assertTrue(measurements.append(sample, 10.0))
        self.assertFalse(measurements.append(sample, 10.5))
        self.assertTrue(measurements.append(sample, 11.0))
        result = measurements.stop()
        self.assertEqual(result['samples'], 2)
        self.assertEqual(result['recording_rate_hz'], 1)
        self.assertAlmostEqual(result['actual_sample_rate_hz'], 1.0)

    def test_complete_csv_download_includes_more_than_preview_rows(self):
        measurements = self.controller.measurements
        started = measurements.start('Complete_CSV', 100)
        sample = {'airspeed_ms': 2.0, 'pressure_pa': [], 'errors': []}
        timestamp = time.monotonic()
        for index in range(205):
            self.assertTrue(measurements.append(sample, timestamp + index * 0.04))
        result = measurements.stop()
        self.assertAlmostEqual(result['actual_sample_rate_hz'], 25.0)

        response = self.client.get(f"/api/measurements/{started['id']}/files/raw_data.csv")
        self.assertEqual(response.status_code, 200, response.text)
        self.assertEqual(len(response.text.splitlines()), 206)
        self.controller.storage.export(started['id'])
        exported = self.controller.storage.usb / started['id'] / 'raw_data.csv'
        self.assertEqual(len(exported.read_text(encoding='utf-8').splitlines()), 206)

    def test_recording_rate_validation(self):
        self.assertEqual(
            self.client.post(
                '/api/measurement/start',
                json={'name': 'Invalid_Rate', 'recording_rate_hz': 101},
            ).status_code,
            422,
        )

    def test_cp_and_recovery(self):
        tap = [{'name': 'P1', 'surface': 'upper', 'x_c': 0.2}]
        sample = dict(airspeed_ms=10, static_pressure_pa=100000, pressure_pa=[99950])
        self.assertEqual(calculate_cp(sample, tap, 1)[0]['cp'], -1)
        sample['airspeed_ms'] = 0
        self.assertIsNone(calculate_cp(sample, tap, 1)[0]['cp'])
        # Test interrupted-file recovery in isolation. Closing the live controller's
        # files races its background acquisition thread and contaminates later tests.
        interrupted = Measurements(self.base / 'interrupted', self.controller.config)
        interrupted.start('Interrupted')
        interrupted._close()
        recovered = Measurements(interrupted.root, self.controller.config)
        self.assertEqual(recovered.list()[0]['state'], 'ERROR')
        with self.assertRaises(ValueError):
            recovered.folder_for('../outside')

    def test_calibration_routes_and_40_limit(self):
        self.assertEqual(self.client.post('/api/tunnel/setpoint', json={'airspeed_ms': 40}).status_code, 200)
        self.assertEqual(self.client.post('/api/tunnel/setpoint', json={'airspeed_ms': 40.1}).status_code, 400)
        self.assertEqual(self.client.get('/api/calibration/fan/status').json()['state'], 'IDLE')
        self.assertEqual(self.client.get('/api/calibration/fan/runs').json(), [])
        self.assertEqual(self.client.post('/api/calibration/fan/prepare', json={}).status_code, 400)
        self.assertEqual(self.client.post('/api/calibration/fan/reset').status_code, 400)
        self.assertEqual(self.client.get('/api/calibration/fan/runs/invalid/files/calibration.json').status_code, 400)
        with self.client.websocket_connect('/ws/live') as ws:
            self.assertIn('calibration', ws.receive_json())

    def test_graph_scale_can_exceed_motor_limit_without_changing_any_commands(self):
        self.assertEqual(self.controller.config.max_airspeed_ms, 40)
        self.assertEqual(self.controller.config.graph_max_airspeed_ms, 50)
        result = self.post("settings/graph-airspeed", {"graph_max_airspeed_ms": 55})
        self.assertEqual(result["graph_max_airspeed_ms"], 55)
        self.assertEqual(self.client.get("/api/config").json()["graph_max_airspeed_ms"], 55)
        persisted = json.loads((self.base / "config/config.json").read_text())
        self.assertEqual(persisted["graph_max_airspeed_ms"], 55)
        # Display-only setting must NOT permit an unsafe motor setpoint.
        self.assertEqual(self.controller.config.max_airspeed_ms, 40)
        self.assertEqual(self.client.post("/api/tunnel/setpoint", json={"airspeed_ms": 41}).status_code, 400)
        for invalid in (0, 39.99, 120.01, 999):
            self.assertEqual(
                self.client.post("/api/settings/graph-airspeed", json={"graph_max_airspeed_ms": invalid}).status_code,
                422,
            )
        self.assertEqual(self.controller.config.graph_max_airspeed_ms, 55)

    def test_config_is_single_source_of_operating_limits(self):
        from backend.models import Config

        source = json.loads((main.BASE / 'config/config.json').read_text(encoding='utf-8'))
        model = Config.model_validate(source)
        self.assertEqual(model.max_airspeed_ms, 40)
        self.assertEqual(model.graph_max_airspeed_ms, 50)
        self.assertEqual(model.min_manual_frequency_hz, 10)
        self.assertEqual(model.max_manual_frequency_hz, 50)
        self.assertEqual(model.calibration_defaults.frequencies(), list(range(10, 51, 5)))
        self.assertEqual(self.client.get('/api/config').json()['min_manual_frequency_hz'], 10)
        for changes in (
            {'max_airspeed_ms': 41},
            {'max_manual_frequency_hz': 51},
            {'min_manual_frequency_hz': 55},
            {'min_manual_frequency_hz': 5},  # below the minimum running frequency
            {'calibration_defaults': {**source['calibration_defaults'], 'start_hz': 5}},
        ):
            with self.assertRaises(ValueError):
                Config.model_validate({**source, **changes})

    def test_manual_command_requires_ready_and_configured_10_to_50_hz(self):
        # Simulation does not fake hardware readiness for manual motor commands.
        for requested in (0, 5, 9.99, 10, 50, 50.01, 60):
            result = self.client.post('/api/tunnel/frequency', json={'hz': requested})
            self.assertNotEqual(result.status_code, 200)
        self.assertEqual(self.client.post('/api/tunnel/mode', json={'mode': 'MANUAL'}).status_code, 400)
        self.assertEqual(self.client.post('/api/tunnel/start').status_code, 200)  # Simulator only.
        self.assertEqual(self.client.post('/api/tunnel/stop').status_code, 200)  # Remote STOP allowed.


if __name__ == '__main__':
    unittest.main()
