import csv
import json
import math
import random
import re
import tempfile
import unittest
from datetime import UTC, datetime, timedelta, timezone
from pathlib import Path

from backend import fan_dynamics
from backend.fan_dynamics import (
    FanDynamicEstimator,
    FanDynamicIdentifier,
    FanDynamics,
    FanDynamicsModel,
    analyze_calibration_folder,
    build_schedule,
    estimate_frequency_response,
    identify,
    identify_fan_dynamics,
    schedule_crc32,
    simc_parameters,
    simulate_candidate,
)

APP_CONFIG = Path(__file__).resolve().parents[3] / "ESP32" / "include" / "AppConfig.h"


def steady_airspeed(frequency_hz):
    """Synthetic nonlinear fan: falling local gain at higher frequency."""
    return 0.9 * frequency_hz - 0.004 * frequency_hz**2


def time_constant(airspeed_ms):
    """Synthetic operating-point dependent time constant (s)."""
    return 30.0 / (airspeed_ms + 5.0)


def synthetic_run(
    frequencies=(10, 15, 20, 25, 30),
    *,
    delay_s=0.3,
    dwell_s=20.0,
    ramp_hz_per_s=10.0,
    noise_ms=0.02,
    sample_s=0.05,
    seed=7,
):
    """Synthetic calibration records with ESP32 sample time and jittered HMI time."""
    generator = random.Random(seed)
    start = datetime(2026, 12, 1, tzinfo=UTC)
    dt = 0.005
    per_sample = round(sample_s / dt)
    history = [frequencies[0]] * (round(delay_s / dt) + 1)
    actual = float(frequencies[0])
    airspeed = steady_airspeed(actual)
    rows, points, step = [], [], 0
    for index, target in enumerate(frequencies):
        recorded = []
        for _ in range(round(dwell_s / dt)):
            actual += max(-ramp_hz_per_s * dt, min(ramp_hz_per_s * dt, target - actual))
            history.append(actual)
            delayed = history[-round(delay_s / dt) - 1]
            equilibrium = steady_airspeed(delayed)
            airspeed = equilibrium + (airspeed - equilibrium) * math.exp(-dt / time_constant(airspeed))
            step += 1
            if index and step % per_sample == 0:
                measured = airspeed + generator.gauss(0, noise_ms)
                recorded.append((actual, measured))
                rows.append(
                    dict(
                        timestamp=(start + timedelta(seconds=step * dt + generator.uniform(0, 0.04))).isoformat(),
                        sample_ms=round(step * dt * 1000),
                        valid=True,
                        actual_hz=actual,
                        pv=measured,
                        target_hz=target,
                        phase="RAMPING" if abs(actual - target) > 0.2 else "MEASURING",
                    )
                )
        if index:
            tail = [v for _, v in recorded[-100:]]
            mean = sum(tail) / len(tail)
            std = math.sqrt(sum((v - mean) ** 2 for v in tail) / len(tail))
        else:
            mean, std = steady_airspeed(target), noise_ms
        points.append(dict(target_hz=target, mean_actual_hz=target, mean_pv=mean, std_pv=std))
    return rows, points


class FanModelTests(unittest.TestCase):
    def test_existing_model_fitting_apis(self):
        samples = [(20, 16), (0, 0), (10, 8)]
        fitted = FanDynamicIdentifier().fit(samples)
        self.assertIsInstance(fitted, FanDynamicsModel)
        self.assertAlmostEqual(fitted.gain_ms_per_hz, 0.8)
        self.assertAlmostEqual(fitted.airspeed_for(10), 8)
        self.assertIs(FanDynamics, FanDynamicsModel)
        self.assertIs(FanDynamicEstimator, FanDynamicIdentifier)
        self.assertAlmostEqual(estimate_frequency_response(samples).gain_ms_per_hz, 0.8)
        self.assertAlmostEqual(identify_fan_dynamics(samples).gain_ms_per_hz, 0.8)
        self.assertAlmostEqual(FanDynamicsModel().airspeed_for(100), 40)

    def test_model_rejects_invalid_values(self):
        with self.assertRaises(ValueError):
            FanDynamicsModel(gain_ms_per_hz=0)
        with self.assertRaises(ValueError):
            FanDynamicsModel().airspeed_for(-1)


class OfflineIdentificationTests(unittest.TestCase):
    def _fixture(self):
        points = [
            {"target_hz": "10", "mean_actual_hz": "10", "mean_pv": "8"},
            {"target_hz": "20", "mean_actual_hz": "20", "mean_pv": "16"},
        ]
        start = datetime(2026, 11, 7, tzinfo=timezone.utc)
        rows = []
        airspeed = 8.0
        for index in range(16):
            frequency_hz = 10 + index * (10 / 15)
            equilibrium = 8 + 0.8 * (frequency_hz - 10)
            airspeed = equilibrium + (airspeed - equilibrium) * (1 - 2.718281828 ** (-0.1 / 0.3))
            rows.append(
                {
                    "timestamp": (start + timedelta(seconds=index * 0.1)).isoformat(),
                    "valid": "true",
                    "actual_hz": str(frequency_hz),
                    "pv": str(airspeed),
                    "target_hz": "20",
                    "phase": "RAMPING",
                }
            )
        return rows, points

    def test_identify_from_csv_rows(self):
        rows, points = self._fixture()
        result = identify(rows, points)
        self.assertTrue(result["advisory_only"])
        self.assertEqual(len(result["transitions"]), 2)
        self.assertEqual(result["transitions"][0]["status"], "BASELINE_ONLY")
        transition = result["transitions"][1]
        self.assertAlmostEqual(transition["K_ms_per_hz"], 0.8)
        self.assertIsNotNone(transition["tau_s"])

    def test_analyze_calibration_folder_writes_json(self):
        rows, points = self._fixture()
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary)
            for name, records in (
                ("raw_samples.csv", rows),
                ("characteristic.csv", points),
            ):
                with (folder / name).open("w", newline="", encoding="utf-8") as file:
                    writer = csv.DictWriter(file, fieldnames=records[0].keys())
                    writer.writeheader()
                    writer.writerows(records)

            result = analyze_calibration_folder(folder)
            saved = json.loads((folder / "dynamics.json").read_text(encoding="utf-8"))
            self.assertEqual(saved, result)
            self.assertTrue(saved["advisory_only"])
            self.assertTrue((folder / "dynamic_transitions.csv").is_file())

    def test_measured_ramp_and_delay_are_identified_without_approving_tuning(self):
        start = datetime(2026, 11, 7, tzinfo=timezone.utc)
        points = [dict(target_hz=10, mean_actual_hz=10, mean_pv=8), dict(target_hz=20, mean_actual_hz=20, mean_pv=16)]
        frequencies = [min(20, 10 + i * 0.5) for i in range(200)]
        rows = []
        measured = 8.0
        for i, frequency in enumerate(frequencies):
            if i:
                delayed_frequency = frequencies[i - 5] if i >= 5 else 10
                equilibrium = 8 + 0.8 * (delayed_frequency - 10)
                measured = equilibrium + (measured - equilibrium) * math.exp(-0.1 / 0.8)
            rows.append(
                dict(
                    timestamp=(start + timedelta(seconds=i * 0.1)).isoformat(),
                    valid=True,
                    actual_hz=frequency,
                    pv=measured,
                    target_hz=20,
                    phase="RAMPING",
                )
            )
        transition = identify(rows, points)['transitions'][1]
        self.assertAlmostEqual(transition['tau_s'], 0.8, delta=0.15)
        self.assertAlmostEqual(transition['L_s'], 0.4, delta=0.16)
        self.assertGreater(transition['r2'], 0.99)
        self.assertFalse(transition['model_valid'])
        self.assertFalse(transition['hardware_commissioned'])
        self.assertIn('ti_s', transition['candidate_pi'])
        self.assertNotIn('ki', transition['candidate_pi'])
        incomplete = identify(rows[::10], points)['transitions'][1]
        self.assertIn('warnings', incomplete)

    def test_simc_units_validation_and_simulation(self):
        pi = simc_parameters(0.8, 2, 0.2, 0.8)
        self.assertAlmostEqual(pi['kp'], 2.5)
        # Ti = Kp / Ki with Ki = KI_SCALE * Kp_base / Ti_base, so Ti = Ti_base / KI_SCALE.
        self.assertAlmostEqual(pi['ti_s'], 2 / fan_dynamics.FREQUENCY_MODEL_KI_SCALE)
        self.assertEqual(pi['td_s'], 0)
        for args in ((0, 2, 0, 1), (1, 0, 0, 1), (1, 2, -1, 1), (1, 2, 0, 0), (1, math.nan, 0, 1)):
            with self.assertRaises(ValueError):
                simc_parameters(*args)
        simulation = simulate_candidate(0.8, 2, 0.2, pi)
        self.assertTrue(simulation['advisory_only'])
        self.assertLess(abs(simulation['final_error_ms']), 0.02)
        self.assertTrue(all(0 <= row['actual_hz'] <= 50 for row in simulation['trace']))


class GainScheduleTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.rows, cls.points = synthetic_run()
        cls.dynamics = identify(cls.rows, cls.points)

    def test_limits_equal_esp32_app_config(self):
        text = APP_CONFIG.read_text(encoding="utf-8")
        defines = dict(re.findall(r"#define (SCHEDULE_[A-Z0-9_]+) ([0-9]+)u", text))
        self.assertEqual(len(defines), 11)
        for name, value in defines.items():
            self.assertEqual(getattr(fan_dynamics, name), int(value), name)

    def test_tuning_equals_esp32_app_config(self):
        text = APP_CONFIG.read_text(encoding="utf-8")
        lambda_ms = re.search(r"#define FREQUENCY_MODEL_LAMBDA_MS ([0-9]+)u", text)
        kp_scale = re.search(r"#define FREQUENCY_MODEL_KP_SCALE ([0-9.]+)f", text)
        ki_scale = re.search(r"#define FREQUENCY_MODEL_KI_SCALE ([0-9.]+)f", text)
        self.assertEqual(fan_dynamics.FREQUENCY_MODEL_LAMBDA_MS, int(lambda_ms.group(1)))
        self.assertEqual(fan_dynamics.FREQUENCY_MODEL_KP_SCALE, float(kp_scale.group(1)))
        self.assertEqual(fan_dynamics.FREQUENCY_MODEL_KI_SCALE, float(ki_scale.group(1)))
        # MATLAB point 1 (v = 20 m/s): K 0.80, tau 3.8 s, L 0.4 s, lambda 2 s.
        gains = fan_dynamics._simc_gains(0.80, 3.8, 0.4, 2.0)
        self.assertAlmostEqual(gains["kp_hz_per_mps"], 1.9791667, places=6)
        self.assertAlmostEqual(gains["ki_hz_per_m"], 0.78125, places=6)

    def test_crc_matches_firmware_vector(self):
        # Same configuration and value as test_fan_calibration.c synthetic_v2().
        points = list(
            zip(
                [8000, 12000, 16000, 20000, 24000],
                range(10000, 30001, 5000),
                strict=True,
            )
        )
        models = [
            dict(
                segment=j,
                gain_umps_per_hz=800000 - 20000 * j,
                tau_ms=3000 - 200 * j,
                delay_ms=300,
                fit_r2_permille=950,
                uncertainty_permille=80,
                delay_uncertainty_ms=100,
            )
            for j in range(4)
        ]
        self.assertEqual(schedule_crc32(points, models, 1500, 10000, 22000), 4061865016)

    def test_identification_uses_esp32_time_and_reports_uncertainty(self):
        transitions = self.dynamics["transitions"]
        self.assertEqual(transitions[0]["status"], "BASELINE_ONLY")
        for item in transitions[1:]:
            self.assertEqual(item["status"], "CANDIDATE", item["warnings"])
            self.assertEqual(item["time_base"], "ESP32_SAMPLE_MS")
            f0, f1 = item["target_hz"] - 5, item["target_hz"]
            expected_gain = (steady_airspeed(f1) - steady_airspeed(f0)) / 5
            self.assertAlmostEqual(item["K_ms_per_hz"], expected_gain, delta=0.02 * expected_gain)
            tau_mid = time_constant(item["operating_airspeed_ms"])
            self.assertAlmostEqual(item["tau_s"], tau_mid, delta=0.3 * tau_mid)
            self.assertAlmostEqual(item["L_s"], 0.3, delta=0.15)
            self.assertGreater(item["r2"], 0.99)
            self.assertLess(item["relative_uncertainty"], 0.25)
            self.assertGreater(item["relative_uncertainty"], 0)
            self.assertLess(item["L_uncertainty_s"], 0.3)
            self.assertFalse(item["model_valid"])
            self.assertFalse(item["hardware_commissioned"])
        # Lower speed, slower plant: the identified tau must follow it.
        self.assertGreater(transitions[1]["tau_s"], transitions[-1]["tau_s"])

    def test_short_or_unexcited_records_are_not_candidates(self):
        rows, points = synthetic_run(dwell_s=3.0)
        # A 3 s dwell never settles: the fits must be flagged, never accepted.
        for short in identify(rows, points)["transitions"][1:]:
            self.assertEqual(short["status"], "REVIEW_REQUIRED")
            self.assertIsNone(short["relative_uncertainty"])
            self.assertTrue(short["warnings"][2:])
        rows, points = synthetic_run(noise_ms=1.0)
        for point in points:
            point["std_pv"] = 1.0
        noisy = identify(rows, points)["transitions"][1]
        self.assertNotEqual(noisy["status"], "CANDIDATE")

    def test_schedule_is_exact_esp32_configuration(self):
        schedule = build_schedule(self.dynamics, self.points, 1.5)
        self.assertEqual(schedule["status"], "CANDIDATE")
        self.assertEqual([m["segment"] for m in schedule["models"]], [0, 1, 2, 3])
        velocities = [p["velocity_mmps"] for p in schedule["points"]]
        self.assertEqual(schedule["range_min_mmps"], (velocities[0] + velocities[1]) // 2)
        self.assertEqual(schedule["range_max_mmps"], (velocities[3] + velocities[4]) // 2)
        self.assertEqual(
            schedule["crc32"],
            schedule_crc32(
                [(p["velocity_mmps"], p["frequency_mhz"]) for p in schedule["points"]],
                schedule["models"],
                1500,
                schedule["range_min_mmps"],
                schedule["range_max_mmps"],
            ),
        )
        for model, gains in zip(schedule["models"], schedule["gains"], strict=True):
            self.assertEqual(fan_dynamics.model_rejections(model, 1500), [])
            k, tau, delay = (
                model["gain_umps_per_hz"] / 1e6,
                model["tau_ms"] / 1000,
                model["delay_ms"] / 1000,
            )
            kp_base = tau / (k * (1.5 + delay))
            ti_base = min(tau, 4 * (1.5 + delay))
            ki = fan_dynamics.FREQUENCY_MODEL_KI_SCALE * kp_base / ti_base
            self.assertAlmostEqual(gains["kp_hz_per_mps"], fan_dynamics.FREQUENCY_MODEL_KP_SCALE * kp_base)
            self.assertAlmostEqual(gains["ki_hz_per_m"], ki)
            self.assertAlmostEqual(gains["ti_s"], gains["kp_hz_per_mps"] / ki)
            self.assertAlmostEqual(gains["ki_hz_per_m"], gains["kp_hz_per_mps"] / gains["ti_s"])
        # Operating points ascend; Kp falls with airspeed here (tau falls faster than K).
        self.assertLess(schedule["gains"][0]["airspeed_ms"], schedule["gains"][-1]["airspeed_ms"])
        self.assertGreater(schedule["gains"][0]["kp_hz_per_mps"], schedule["gains"][-1]["kp_hz_per_mps"])

    def test_schedule_uses_longest_contiguous_range_and_never_fabricates(self):
        dynamics = json.loads(json.dumps(self.dynamics))
        dynamics["transitions"][2]["status"] = "REVIEW_REQUIRED"
        schedule = build_schedule(dynamics, self.points, 1.5)
        self.assertEqual([m["segment"] for m in schedule["models"]], [2, 3])
        excluded = {e["segment"]: e for e in schedule["segments"]}
        self.assertFalse(excluded[0]["included"])
        self.assertIn("Not part of the longest contiguous validated range", excluded[0]["reasons"])
        self.assertIn("Identification status REVIEW_REQUIRED", excluded[1]["reasons"])
        dynamics["transitions"][3]["status"] = "REVIEW_REQUIRED"
        none = build_schedule(dynamics, self.points, 1.5)
        self.assertEqual(none["status"], "NO_SCHEDULE")
        self.assertIsNone(none["crc32"])
        # Lambda below the identified delay is outside SIMC guidance.
        tight = build_schedule(self.dynamics, self.points, 0.1)
        self.assertEqual(tight["status"], "NO_SCHEDULE")
        self.assertIn("Lambda is below L (outside SIMC guidance)", tight["segments"][0]["reasons"])
        for invalid in (0.05, 61.0, math.nan):
            with self.assertRaises(ValueError):
                build_schedule(self.dynamics, self.points, invalid)

    def test_uncertain_model_is_rejected_like_the_esp32(self):
        dynamics = json.loads(json.dumps(self.dynamics))
        dynamics["transitions"][1]["relative_uncertainty"] = 0.3
        schedule = build_schedule(dynamics, self.points, 1.5)
        self.assertIn(
            "K/tau uncertainty above the ESP32 maximum",
            schedule["segments"][0]["reasons"],
        )
        self.assertEqual([m["segment"] for m in schedule["models"]], [1, 2, 3])


if __name__ == "__main__":
    unittest.main()
