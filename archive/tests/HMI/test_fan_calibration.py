import asyncio
import csv
import json
import tempfile
import types
import unittest
from pathlib import Path
from unittest.mock import patch

from test_fan_dynamics import synthetic_run

from backend import fan_calibration as fc
from backend.fan_dynamics import identify
from backend.models import Config


class FakeESP:
    def __init__(self):
        self.fresh = True
        self.commands = []
        self.frame = dict(
            state='READY',
            mode='AUTO',
            motor_ok=1,
            sensor_ok=1,
            actual_hz=0.0,
            applied_hz=0.0,
            pv=0.0,
            pressure_pa=0.0,
            temperature_c=20.0,
            sample_seq=0,
            filter_hz=1.59,
            air_density=1.225,
            estop_pressed=0,
            reset_required=0,
        )

    def snapshot(self):
        return dict(self.frame, connected=self.fresh, stale=not self.fresh)

    async def command(self, c):
        self.commands.append(c)
        if c == 'MODE MANUAL':
            self.frame['mode'] = 'MANUAL'
        if c.startswith('FREQ '):
            f = float(c.split()[1])
            self.frame.update(actual_hz=f, applied_hz=f, pv=f * 0.7, pressure_pa=f * f * 0.3)
        if c.startswith("CAL_BEGIN "):
            words = [int(w) for w in c.split()[1:]]
            self.upload = dict(version=words[0], crc=words[-1], models=words[2] if words[0] == 2 else 0)
            self.upload_models = []
        if c.startswith("CAL_MODEL "):
            self.upload_models.append([int(w) for w in c.split()[1:]])
        if c == "CAL_COMMIT":
            # Like the firmware: every transfer is stored uncommissioned.
            self.frame.update(
                cal_valid=1,
                cal_active=1,
                cal_source="CALIBRATED",
                cal_crc=self.upload["crc"],
                cal_version=self.upload["version"],
                cal_models=self.upload["models"],
                cal_schedule_valid=int(self.upload["version"] == 2),
                cal_commissioned=0,
            )
        if c.startswith("CAL_COMMISSION "):
            if int(c.split()[1]) != self.frame.get("cal_crc") or self.frame.get("cal_version") != 2:
                raise ValueError("ERR CAL_COMMISSION")
            self.frame["cal_commissioned"] = 1
        if c == "CAL_RESET":
            self.frame.update(
                cal_valid=0,
                cal_active=0,
                cal_source="DEFAULT",
                cal_crc=0,
                cal_version=0,
                cal_models=0,
                cal_schedule_valid=0,
                cal_commissioned=0,
            )
        return "OK TEST"


class DataTests(unittest.TestCase):
    def test_sequence_crc_validation(self):
        self.assertEqual(fc.CalibrationConfig().frequencies(), list(range(10, 51, 5)))
        self.assertEqual(fc.crc32([(10000, 10000), (20000, 25000)]), 364007285)
        for velocities in ([1], [1, 1], [2, 1]):
            with self.assertRaises(ValueError):
                fc.lookup_points([dict(mean_pv=v, target_hz=10 + i * 5) for i, v in enumerate(velocities)])
        for kwargs in (
            {'step_hz': 0},
            {'end_hz': 55},
            {'average_s': 4},
            {'end_hz': 11},
            {'start_hz': float('nan')},
            {'start_hz': 5},  # below the minimum continuous running frequency
        ):
            with self.assertRaises(ValueError):
                fc.CalibrationConfig(**kwargs)
        # No static point below the minimum running frequency (the firmware
        # refuses such a CAL_POINT).
        with self.assertRaises(ValueError):
            fc.lookup_points([dict(mean_pv=5, target_hz=9.999), dict(mean_pv=10, target_hz=15)])
        self.assertEqual(
            fc.lookup_points([dict(mean_pv=5, target_hz=10), dict(mean_pv=10, target_hz=15)]),
            [(5000, 10000), (10000, 15000)],
        )


class SequenceTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.esp = FakeESP()
        self.now = 100.0
        self.clock = patch.object(fc, 'time', types.SimpleNamespace(monotonic=lambda: self.now))
        self.clock.start()
        self.cal = fc.FanCharacteristicCalibrator(
            self.esp,
            Path(self.tmp.name),
            Config.model_validate_json(
                (Path(__file__).resolve().parents[3] / 'HMI' / 'config' / 'config.json').read_text(encoding='utf-8')
            ),
        )

    async def asyncTearDown(self):
        await self.cal.cancel()
        self.clock.stop()
        self.tmp.cleanup()

    async def tick(self, unique=True):
        self.now += 0.05
        if unique:
            self.esp.frame['sample_seq'] += 1
        self.cal.publish(self.esp.frame)
        for _ in range(6):
            await asyncio.sleep(0)

    async def until(self, state, limit=500):
        for _ in range(limit):
            if self.cal.state == state:
                return
            if self.cal.state in ('ERROR', 'ABORTED'):
                self.fail(self.cal.message)
            await self.tick()
        self.fail(f'Expected {state}, got {self.cal.state}')

    async def arm(self):
        await self.cal.prepare(fc.CalibrationConfig())
        await self.until('ARMED')

    async def test_full_run_deploy_reset(self):
        await self.arm()
        for _ in range(10):
            await self.tick()
        self.assertEqual(self.cal.state, 'ARMED')
        self.assertEqual(self.esp.commands, ['MODE MANUAL', 'FREQ 0'])
        self.esp.frame['state'] = 'RUNNING'
        # Nine points, each at least the default 20 s minimum dwell (0.05 s ticks).
        await self.until('AWAITING_STOP', 6000)
        self.assertEqual(len(self.cal.points), 9)
        self.assertTrue(all(p['samples'] >= 100 for p in self.cal.points))
        # The average covers only the latest averaging window of the dwell.
        self.assertTrue(all(p['samples'] <= 102 for p in self.cal.points))
        self.assertEqual(
            [c for c in self.esp.commands if c.startswith('FREQ ')],
            ['FREQ 0'] + [f'FREQ {f:.3f}' for f in range(10, 51, 5)] + ['FREQ 10.000'],
        )
        # The ramp-down ends at the minimum running frequency; the V20 OFF1
        # ramp to 0 Hz follows the operator's physical STOP.
        self.assertEqual(self.esp.frame['applied_hz'], fc.MIN_RUNNING_FREQUENCY_HZ)
        self.esp.frame.update(state='READY', actual_hz=0.0, applied_hz=0.0)
        await self.tick()
        await self.cal.task
        self.assertEqual(self.cal.state, 'COMPLETED', self.cal.message)
        self.assertEqual(
            {p.name for p in (Path(self.tmp.name) / self.cal.run_id).iterdir()},
            {
                'calibration.json',
                'raw_samples.csv',
                'characteristic.csv',
                'inverse_lookup.csv',
                'dynamics.json',
                'dynamic_transitions.csv',
            },
        )
        await self.cal.deploy(self.cal.run_id)
        self.assertEqual(self.esp.frame['cal_valid'], 1)
        await self.cal.reset()
        self.assertEqual(self.esp.frame['cal_valid'], 0)
        self.assertEqual(len(self.cal.runs()), 1)
        self.assertFalse(any(c in ('START', 'RESET') for c in self.esp.commands))

    async def test_start_and_cancel(self):
        self.esp.frame['state'] = 'RUNNING'
        with self.assertRaises(ValueError):
            await self.cal.prepare(fc.CalibrationConfig())
        self.esp.frame['state'] = 'READY'
        await self.arm()
        with self.assertRaises(ValueError):
            self.cal.require_idle()
        await self.cal.cancel()
        self.assertEqual(self.cal.state, 'ABORTED')
        self.assertEqual(self.esp.commands[-1], 'FREQ 0')

    async def test_fault(self):
        await self.arm()
        before = len(self.esp.commands)
        self.esp.frame.update(state='FAULT', estop_pressed=1)
        await self.tick()
        await self.cal.task
        self.assertEqual(self.cal.state, 'ERROR')
        self.assertEqual(len(self.esp.commands), before)

    async def test_duplicates(self):
        await self.arm()
        self.esp.frame['state'] = 'RUNNING'
        await self.tick()
        for _ in range(25):
            await self.tick(False)
        await self.cal.task
        self.assertEqual(self.cal.state, 'ERROR')
        self.assertIn('unique', self.cal.message)

    async def test_stability_and_missing_sensor(self):
        self.assertFalse(self.cal._stable([(i * 0.05, {'pv': i * 0.05}) for i in range(61)]))
        self.assertTrue(self.cal._stable([(i * 0.05, {'pv': 10.0}) for i in range(61)]))
        await self.arm()
        self.esp.frame.update(state='RUNNING', sensor_ok=0)
        await self.tick()
        await self.cal.task
        self.assertEqual(self.cal.state, 'ERROR')

    async def test_frequency_timeout(self):
        await self.cal.prepare(fc.CalibrationConfig(ramp_timeout_s=30))
        await self.until('ARMED')
        self.esp.frame['state'] = 'RUNNING'
        await self.until('RAMPING')
        for _ in range(700):
            self.esp.frame.update(actual_hz=0.0, applied_hz=0.0)
            await self.tick()
            if self.cal.task.done():
                break
        await self.cal.task
        self.assertIn('trajectory timeout', self.cal.message)

    async def test_queue_and_paths(self):
        with self.assertRaises(ValueError):
            self.cal.file('../../outside')
        await self.cal.prepare(fc.CalibrationConfig())
        for _ in range(1000):
            self.cal.publish(self.esp.frame)
        self.assertEqual(self.cal.queue.qsize(), 128)


class GainScheduleWorkflowTests(unittest.IsolatedAsyncioTestCase):
    """Candidate -> approved -> transferred -> commissioned, against a fake ESP32."""

    RUN_ID = "20261201T120000-0123abcd"

    @classmethod
    def setUpClass(cls):
        rows, cls.points = synthetic_run()
        cls.dynamics = identify(rows, cls.points)

    async def asyncSetUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.esp = FakeESP()
        self.cal = fc.FanCharacteristicCalibrator(
            self.esp,
            Path(self.tmp.name),
            Config.model_validate_json(
                (Path(__file__).resolve().parents[3] / "HMI" / "config" / "config.json").read_text(encoding="utf-8")
            ),
        )
        points = self.points
        folder = Path(self.tmp.name) / self.RUN_ID
        folder.mkdir()
        with (folder / "characteristic.csv").open("w", newline="", encoding="utf-8") as file:
            writer = csv.DictWriter(file, fieldnames=list(points[0]))
            writer.writeheader()
            writer.writerows(points)
        (folder / "dynamics.json").write_text(json.dumps(self.dynamics), encoding="utf-8")
        meta = dict(
            id=self.RUN_ID,
            version=1,
            completion_status="COMPLETED",
            crc32=fc.crc32(fc.lookup_points(points)),
            deployment_status="NOT_DEPLOYED",
        )
        (folder / "calibration.json").write_text(json.dumps(meta), encoding="utf-8")
        self.folder = folder

    async def asyncTearDown(self):
        self.tmp.cleanup()

    async def test_candidate_approve_transfer_commission(self):
        view = self.cal.schedule_view(self.RUN_ID, 2.0)
        self.assertEqual(view["candidate"]["status"], "CANDIDATE")
        self.assertIsNone(view["approved"])
        self.assertFalse(view["active"]["matches_approved"])
        self.assertEqual(self.esp.commands, [], "Viewing a candidate must not send anything")

        approved = await self.cal.approve(self.RUN_ID, 2.0)
        self.assertEqual(approved["approval_status"], "APPROVED")
        self.assertEqual(approved["commissioning_status"], "NOT_COMMISSIONED")
        self.assertEqual(self.esp.commands, [], "Approval is HMI-only")
        crc = approved["crc32"]

        with self.assertRaises(ValueError):
            await self.cal.commission(self.RUN_ID, crc)  # Not transferred yet.

        await self.cal.deploy(self.RUN_ID)
        begin = next(c for c in self.esp.commands if c.startswith("CAL_BEGIN"))
        self.assertEqual(
            begin,
            f"CAL_BEGIN 2 5 4 2000 {approved['range_min_mmps']} {approved['range_max_mmps']} {crc}",
        )
        self.assertEqual(len(self.esp.upload_models), 4)
        self.assertEqual([m[1] for m in self.esp.upload_models], [0, 1, 2, 3])
        self.assertEqual(self.esp.frame["cal_version"], 2)
        self.assertEqual(self.esp.frame["cal_commissioned"], 0)
        view = self.cal.schedule_view(self.RUN_ID, 2.0)
        self.assertTrue(view["active"]["matches_approved"])
        self.assertEqual(view["approved"]["deployment_status"], "VERIFIED")

        with self.assertRaises(ValueError):
            await self.cal.commission(self.RUN_ID, crc + 1)
        commissioned = await self.cal.commission(self.RUN_ID, crc)
        self.assertEqual(commissioned["commissioning_status"], "COMMISSIONED")
        self.assertEqual(self.esp.frame["cal_commissioned"], 1)
        self.assertIn(f"CAL_COMMISSION {crc}", self.esp.commands)

        # Any new transfer invalidates commissioning on both sides.
        await self.cal.deploy(self.RUN_ID)
        self.assertEqual(self.esp.frame["cal_commissioned"], 0)
        self.assertEqual(
            self.cal.approved_schedule(self.RUN_ID)["commissioning_status"],
            "NOT_COMMISSIONED",
        )
        self.assertFalse(any(c in ("START", "RESET") for c in self.esp.commands))

    async def test_tampered_or_invalid_schedule_is_never_transferred(self):
        with self.assertRaises(ValueError):
            await self.cal.approve(self.RUN_ID, 1.5)  # Only the ESP32 central lambda (2 s).
        self.assertFalse((self.folder / "schedule.json").exists())
        await self.cal.approve(self.RUN_ID, 2.0)
        path = self.folder / "schedule.json"
        schedule = json.loads(path.read_text(encoding="utf-8"))
        schedule["models"][0]["tau_ms"] += 1
        path.write_text(json.dumps(schedule), encoding="utf-8")
        with self.assertRaises(ValueError):
            await self.cal.deploy(self.RUN_ID)
        self.assertFalse(any(c.startswith("CAL_BEGIN") for c in self.esp.commands))

    async def test_without_approval_the_static_characteristic_is_transferred(self):
        await self.cal.deploy(self.RUN_ID)
        begin = next(c for c in self.esp.commands if c.startswith("CAL_BEGIN"))
        self.assertTrue(begin.startswith("CAL_BEGIN 1 5 "))
        self.assertFalse(any(c.startswith("CAL_MODEL") for c in self.esp.commands))
        self.assertEqual(self.esp.frame["cal_schedule_valid"], 0)

    async def test_schedule_changes_require_ready_and_stopped(self):
        await self.cal.approve(self.RUN_ID, 2.0)
        self.esp.frame["state"] = "RUNNING"
        with self.assertRaises(ValueError):
            await self.cal.deploy(self.RUN_ID)
        with self.assertRaises(ValueError):
            await self.cal.commission(self.RUN_ID, self.cal.approved_schedule(self.RUN_ID)["crc32"])
        self.assertEqual(self.esp.commands, [])
