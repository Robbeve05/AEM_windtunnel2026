"""Fan dynamics fitting and offline calibration-record analysis.

The fitting API estimates a simple static frequency-to-airspeed relationship.
The CSV analysis API estimates advisory first-order dynamics from existing
calibration records; neither API actuates the V20 or enables controller gains.
"""

from __future__ import annotations

import csv
import json
import math
from bisect import bisect_right
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
from statistics import fmean
from typing import Sequence


@dataclass
class FanDynamicsModel:
    """Simple low-order frequency-to-airspeed model."""

    gain_ms_per_hz: float = 0.8
    time_constant_s: float = 1.0
    dead_time_s: float = 0.0
    offset_ms: float = 0.0
    max_airspeed_ms: float = 40.0
    max_frequency_hz: float = 50.0
    valid: bool = True

    def __post_init__(self):
        if not math.isfinite(self.gain_ms_per_hz) or self.gain_ms_per_hz <= 0:
            raise ValueError('gain_ms_per_hz must be finite and positive')
        if not math.isfinite(self.time_constant_s) or self.time_constant_s <= 0:
            raise ValueError('time_constant_s must be finite and positive')
        if not math.isfinite(self.dead_time_s) or self.dead_time_s < 0:
            raise ValueError('dead_time_s must be finite and non-negative')
        if not math.isfinite(self.offset_ms):
            raise ValueError('offset_ms must be finite')
        if not math.isfinite(self.max_airspeed_ms) or self.max_airspeed_ms <= 0:
            raise ValueError('max_airspeed_ms must be finite and positive')
        if not math.isfinite(self.max_frequency_hz) or self.max_frequency_hz <= 0:
            raise ValueError('max_frequency_hz must be finite and positive')
        self.valid = bool(self.valid)

    def airspeed_for(self, frequency_hz: float, *, dt_s: float = 0.0) -> float:
        if not math.isfinite(frequency_hz):
            raise ValueError('frequency_hz must be finite')
        if frequency_hz < 0:
            raise ValueError('frequency_hz must be non-negative')
        if dt_s < 0 or not math.isfinite(dt_s):
            raise ValueError('dt_s must be finite and non-negative')

        clamped = min(float(frequency_hz), self.max_frequency_hz)
        response = self.gain_ms_per_hz * clamped + self.offset_ms
        if dt_s > 0:
            response *= 1.0 / (1.0 + dt_s / max(self.time_constant_s, 1e-9))
        return max(0.0, min(response, self.max_airspeed_ms))


@dataclass
class FanDynamicIdentifier:
    """Estimate a first-order fan model from frequency/airspeed samples."""

    max_frequency_hz: float = 50.0
    max_airspeed_ms: float = 40.0
    min_samples: int = 2

    def _points(self, samples: Sequence[tuple[float, float]]) -> list[tuple[float, float]]:
        if not samples:
            raise ValueError('No dynamic samples provided')
        cleaned: list[tuple[float, float]] = []
        for sample in samples:
            if len(sample) != 2:
                raise ValueError('Each sample must contain (frequency_hz, airspeed_ms)')
            frequency_hz, airspeed_ms = sample
            if not math.isfinite(frequency_hz) or not math.isfinite(airspeed_ms):
                raise ValueError('Sample values must be finite')
            if frequency_hz < 0 or airspeed_ms < 0:
                raise ValueError('Sample values must be non-negative')
            cleaned.append((float(frequency_hz), float(airspeed_ms)))
        if len(cleaned) < self.min_samples:
            raise ValueError('Not enough samples to identify the fan dynamics')
        cleaned.sort(key=lambda item: item[0])
        return cleaned

    def fit(self, samples: Sequence[tuple[float, float]]) -> FanDynamicsModel:
        points = self._points(samples)
        f_start, v_start = points[0]
        f_end, v_end = points[-1]
        if f_end <= f_start:
            raise ValueError('Frequency samples must be strictly increasing for identification')
        gain = (v_end - v_start) / (f_end - f_start)
        if gain <= 0:
            raise ValueError('Estimated fan gain must be positive')
        time_constant = max((f_end - f_start) / max(self.max_frequency_hz, 1e-6), 0.2)
        return FanDynamicsModel(
            gain_ms_per_hz=gain,
            time_constant_s=time_constant,
            dead_time_s=0.0,
            valid=False,  # Static points cannot validate a dynamic time constant.
            offset_ms=max(0.0, v_start - gain * f_start),
            max_airspeed_ms=min(
                self.max_airspeed_ms,
                max(v for _, v in points) * 1.25 or self.max_airspeed_ms,
            ),
            max_frequency_hz=min(
                self.max_frequency_hz,
                max(f for f, _ in points) or self.max_frequency_hz,
            ),
        )

    def estimate(self, samples: Sequence[tuple[float, float]]) -> FanDynamicsModel:
        return self.fit(samples)


def estimate_frequency_response(
    samples: Sequence[tuple[float, float]],
    *,
    max_frequency_hz: float = 50.0,
    max_airspeed_ms: float = 40.0,
) -> FanDynamicsModel:
    return FanDynamicIdentifier(
        max_frequency_hz=max_frequency_hz,
        max_airspeed_ms=max_airspeed_ms,
    ).fit(samples)


def identify_fan_dynamics(
    samples: Sequence[tuple[float, float]],
    *,
    max_frequency_hz: float = 50.0,
    max_airspeed_ms: float = 40.0,
) -> FanDynamicsModel:
    return estimate_frequency_response(
        samples,
        max_frequency_hz=max_frequency_hz,
        max_airspeed_ms=max_airspeed_ms,
    )


FanDynamics = FanDynamicsModel
FanDynamicEstimator = FanDynamicIdentifier


def _float(row, key):
    try:
        value = float(row[key])
        return value if math.isfinite(value) else None
    except (KeyError, ValueError, TypeError):
        return None


def simc_parameters(gain, tau_s, delay_s, lambda_s):
    """Advisory ISA PI values. Does not send commands or mark a model validated."""
    if (
        not all(math.isfinite(v) for v in (gain, tau_s, delay_s, lambda_s))
        or min(gain, tau_s, lambda_s) <= 0
        or delay_s < 0
    ):
        raise ValueError("SIMC requires positive K/tau/lambda and nonnegative L")
    gains = _simc_gains(gain, tau_s, delay_s, lambda_s)
    return dict(
        kp=gains['kp_hz_per_mps'],
        ti_s=gains['ti_s'],
        td_s=0.0,
        tf_s=0.0,
        lambda_s=lambda_s,
        units="Kp: Hz/(m/s); Ti: s",
        advisory_only=True,
    )


def simulate_candidate(gain, tau_s, delay_s, parameters):
    """Unit airspeed step on the effective filtered-output model, offline only.

    Unity static feedforward; ISA/Tustin feedback; actuator limits 0..50 Hz,
    a conservative 2 Hz/s V20 ramp, and conditional integration. Actual V20
    ramps must be checked during commissioning; this is not a hardware proof.
    """
    dt = 0.01
    count = min(20000, max(1000, int(10 * (tau_s + delay_s) / dt)))
    y = integral = previous_error = actual_hz = 0.0
    history = [0.0] * (int(delay_s / dt) + 1)
    trace = []
    for n in range(count):
        error = 1 - y
        increment = parameters["kp"] * dt / (2 * parameters["ti_s"]) * (error + previous_error) if n else 0
        raw = 1 / gain + parameters["kp"] * error + integral + increment
        limited = max(0, min(50, raw))
        if (increment > 0 and (raw > 50 or limited > actual_hz + 0.2)) or (
            increment < 0 and (raw < 0 or limited < actual_hz - 0.2)
        ):
            increment = 0
            raw = 1 / gain + parameters["kp"] * error + integral
            limited = max(0, min(50, raw))
        integral += increment
        previous_error = error
        actual_hz += max(-2 * dt, min(2 * dt, limited - actual_hz))
        history.append(actual_hz)
        delayed_hz = history[n]
        y = gain * delayed_hz + (y - gain * delayed_hz) * math.exp(-dt / tau_s)
        if n % 10 == 0:
            trace.append(dict(time_s=round(n * dt, 2), airspeed_ms=y, actual_hz=actual_hz))
    return dict(reference_ms=1.0, ramp_hz_per_s=2.0, advisory_only=True, final_error_ms=1 - y, trace=trace)


# Identification settings. The confidence region is a profile-likelihood
# approximation: SSE <= SSE_min * (1 + CHI2_95_2DOF / n_eff) with n_eff reduced
# for lag-1 residual correlation (filtered Pitot samples are not independent).
CHI2_95_2DOF = 5.991
MAX_DELAY_SEARCH_S = 3.0
MAX_DELAY_GRID_POINTS = 31
MIN_TAU_SEARCH_S = 0.05
MAX_TAU_SEARCH_S = 60.0
TAU_COARSE_FACTOR = 1.25
GOLDEN_ITERATIONS = 18
MIN_FIT_R2 = 0.8  # Mirrors SCHEDULE_MIN_FIT_R2_PERMILLE.
MIN_EXCITATION_SNR = 10.0  # Airspeed step / static noise (std) of the two points.
MIN_SAMPLES_PER_TAU = 5.0  # Sampling: at least this many samples per time constant.
SETTLING_TIME_CONSTANTS = 4.0  # Record must cover L + 4 tau after the command.
MIN_STEP_HZ = 0.25


def _unwrap_ms(values):
    """ESP32 tick milliseconds (uint32) to monotonic seconds."""
    result, offset, previous = [], 0, None
    for value in values:
        if previous is not None and value < previous:
            offset += 1 << 32
        previous = value
        result.append((value + offset) / 1000.0)
    return result


def _row_time(row):
    try:
        return datetime.fromisoformat(str(row["timestamp"]).replace("Z", "+00:00")).timestamp()
    except (ValueError, KeyError, TypeError):
        return None


def _row_sample_ms(row):
    try:
        value = int(float(row.get("sample_ms", "")))
    except (TypeError, ValueError):
        return None
    return value if 0 <= value < (1 << 32) else None


class _TransitionFit:
    """Least-squares FOPDT fit driven by the measured V20 actual frequency."""

    def __init__(self, times, frequencies, airspeeds, frequency_start, airspeed_start, gain):
        self.times = times
        self.frequencies = frequencies
        self.airspeeds = airspeeds
        self.frequency_start = frequency_start
        self.airspeed_start = airspeed_start
        self.gain = gain
        self.evaluations = {}

    def inputs(self, delay_s):
        """Zero-order hold of the measured V20 trajectory, delayed by L.

        Each sample interval is split at delayed input changes, so a ramp is
        never replaced by an ideal target-frequency step.
        """
        times = self.times
        intervals = []
        for j in range(1, len(times)):
            left, right = times[j - 1], times[j]
            first = bisect_right(times, left - delay_s)
            last = bisect_right(times, right - delay_s)
            cuts = [left] + [t + delay_s for t in times[first:last] if left < t + delay_s < right] + [right]
            pieces = []
            for start, end in zip(cuts, cuts[1:], strict=False):
                index = bisect_right(times, start - delay_s + 1e-9) - 1
                frequency = self.frequencies[index] if index >= 0 else self.frequency_start
                pieces.append((end - start, self.airspeed_start + self.gain * (frequency - self.frequency_start)))
            intervals.append(pieces)
        return intervals

    def response(self, tau_s, inputs):
        predicted = self.airspeed_start
        values = [predicted]
        for pieces in inputs:
            for dt_s, equilibrium in pieces:
                predicted = equilibrium + (predicted - equilibrium) * math.exp(-dt_s / tau_s)
            values.append(predicted)
        return values

    def sse(self, tau_s, delay_index, inputs):
        key = (round(tau_s, 9), delay_index)
        if key not in self.evaluations:
            values = self.response(tau_s, inputs)
            self.evaluations[key] = sum((v - y) ** 2 for v, y in zip(values[1:], self.airspeeds[1:], strict=True))
        return self.evaluations[key]

    def best_tau(self, delay_index, inputs, tau_max):
        """Coarse logarithmic scan, then golden-section refinement in log(tau)."""
        grid = []
        tau = MIN_TAU_SEARCH_S
        while tau <= tau_max:
            grid.append(tau)
            tau *= TAU_COARSE_FACTOR
        costs = [self.sse(t, delay_index, inputs) for t in grid]
        k = min(range(len(grid)), key=costs.__getitem__)
        low = math.log(grid[max(0, k - 1)])
        high = math.log(grid[min(len(grid) - 1, k + 1)])
        ratio = (math.sqrt(5) - 1) / 2
        a, b = high - ratio * (high - low), low + ratio * (high - low)
        fa, fb = self.sse(math.exp(a), delay_index, inputs), self.sse(math.exp(b), delay_index, inputs)
        for _ in range(GOLDEN_ITERATIONS):
            if fa < fb:
                high, b, fb = b, a, fa
                a = high - ratio * (high - low)
                fa = self.sse(math.exp(a), delay_index, inputs)
            else:
                low, a, fa = a, b, fb
                b = low + ratio * (high - low)
                fb = self.sse(math.exp(b), delay_index, inputs)
        tau, cost = (math.exp(a), fa) if fa < fb else (math.exp(b), fb)
        if costs[k] < cost:
            tau, cost = grid[k], costs[k]
        return tau, cost, grid[0], grid[-1]

    def tau_bound(self, tau_s, delay_index, inputs, threshold, direction, limit):
        """Largest excursion from tau_s (factor search, then bisection) with SSE <= threshold."""
        inside = tau_s
        outside = None
        factor = 1.05
        while True:
            candidate = inside * factor if direction > 0 else inside / factor
            if (direction > 0 and candidate > limit) or (direction < 0 and candidate < limit):
                return None  # Region reaches the search boundary: not identifiable.
            if self.sse(candidate, delay_index, inputs) > threshold:
                outside = candidate
                break
            inside = candidate
            factor *= 1.5
        for _ in range(12):
            middle = math.sqrt(inside * outside)
            if self.sse(middle, delay_index, inputs) <= threshold:
                inside = middle
            else:
                outside = middle
        return inside


def identify(rows, points):
    """Return advisory FOPDT estimates per transition of a calibration run.

    The input is the measured V20 actual frequency (not the command) and the
    output is the recorded filtered Pitot airspeed, so the Pitot filter is
    part of the effective model. ESP32 sample timestamps (sample_ms) are used
    when every row of a transition has one; otherwise the HMI receive time.
    """
    data = []
    for row in rows:
        if str(row.get("valid", "")).lower() not in ("true", "1"):
            continue
        time_s = _row_time(row)
        if time_s is None:
            continue
        frequency_hz, airspeed_ms, target_hz = (_float(row, key) for key in ("actual_hz", "pv", "target_hz"))
        if None in (frequency_hz, airspeed_ms, target_hz):
            continue
        data.append((time_s, frequency_hz, airspeed_ms, target_hz, row.get("phase"), _row_sample_ms(row)))

    transitions = []
    for index, point in enumerate(points):
        target_hz = float(point["target_hz"])
        item = dict(
            target_hz=target_hz,
            segment=index - 1 if index else None,
            status="BASELINE_ONLY" if not index else "INSUFFICIENT_DATA",
            K_ms_per_hz=None,
            tau_s=None,
            rmse_ms=None,
            r2=None,
            L_s=None,
            model_valid=False,
            hardware_commissioned=False,
            warnings=[],
            data_completeness=0.0,
        )
        transitions.append(item)
        if not index:
            continue

        previous = points[index - 1]
        frequency_start = float(previous.get("mean_actual_hz", previous["target_hz"]))
        airspeed_start = float(previous["mean_pv"])
        frequency_end = float(point.get("mean_actual_hz", point["target_hz"]))
        airspeed_end = float(point["mean_pv"])
        item["operating_airspeed_ms"] = (airspeed_start + airspeed_end) / 2
        if abs(frequency_end - frequency_start) < MIN_STEP_HZ:
            item["status"] = "INSUFFICIENT_EXCITATION"
            continue

        gain = (airspeed_end - airspeed_start) / (frequency_end - frequency_start)
        item["K_ms_per_hz"] = gain
        selected = [
            sample
            for sample in data
            if abs(sample[3] - target_hz) < 0.001 and sample[4] in ("RAMPING", "STABILIZING", "MEASURING")
        ]
        if gain <= 0 or len(selected) < 12:
            item["status"] = "INSUFFICIENT_DATA"
            continue
        if all(sample[5] is not None for sample in selected):
            # Rows are in recording order; the ESP32 tick is free of network jitter.
            times = _unwrap_ms([sample[5] for sample in selected])
            item["time_base"] = "ESP32_SAMPLE_MS"
        else:
            selected.sort()
            times = [sample[0] for sample in selected]
            item["time_base"] = "HMI_RECEIVE_TIME"
        if times[-1] - times[0] < 0.5 or any(b <= a for a, b in zip(times, times[1:], strict=False)):
            item["status"] = "INVALID_TIMESTAMPS"
            continue

        # The fitted output is the recorded filtered Pitot signal. Its filter
        # dynamics remain in this effective model; do not filter it a second time.
        frequencies = [sample[1] for sample in selected]
        airspeeds = [sample[2] for sample in selected]
        duration = times[-1] - times[0]
        intervals = [b - a for a, b in zip(times, times[1:], strict=False)]
        typical_dt = sorted(intervals)[len(intervals) // 2]
        completeness = min(1.0, (len(times) - 1) * typical_dt / duration)
        max_delay = min(MAX_DELAY_SEARCH_S, duration / 4)
        steps = max(1, min(MAX_DELAY_GRID_POINTS - 1, math.ceil(max_delay / typical_dt)))
        delays = [max_delay * j / steps for j in range(steps + 1)]
        tau_max = min(MAX_TAU_SEARCH_S, 4 * duration)

        fit = _TransitionFit(times, frequencies, airspeeds, frequency_start, airspeed_start, gain)
        inputs = [fit.inputs(delay_s) for delay_s in delays]
        profile = [fit.best_tau(j, inputs[j], tau_max) for j in range(len(delays))]
        best_index = min(range(len(delays)), key=lambda j: profile[j][1])
        tau_s, sse, tau_low_limit, tau_high_limit = profile[best_index]
        delay_s = delays[best_index]
        predicted = fit.response(tau_s, inputs[best_index])
        n = len(airspeeds) - 1
        mse = sse / n
        mean_observed = fmean(airspeeds[1:])
        variance = fmean((value - mean_observed) ** 2 for value in airspeeds[1:])
        r_squared = 1 - mse / variance if variance > 1e-8 else None
        residuals = [y - v for y, v in zip(airspeeds[1:], predicted[1:], strict=True)]
        bias = fmean(residuals)
        denominator = sum(value * value for value in residuals)
        correlation = (
            sum(a * b for a, b in zip(residuals, residuals[1:], strict=False)) / denominator
            if denominator > 1e-10
            else 0.0
        )

        # Uncertainty: approximate 95 % joint region from the SSE profile.
        rho = min(0.95, max(0.0, correlation))
        n_effective = max(3.0, n * (1 - rho) / (1 + rho))
        threshold = sse * (1 + CHI2_95_2DOF / n_effective) + 1e-12
        region = [j for j in range(len(delays)) if profile[j][1] <= threshold]
        delay_grid_step = max_delay / steps
        delay_identifiable = len(delays) - 1 not in region
        delay_low = min(delays[j] for j in region)
        delay_high = max(delays[j] for j in region)
        delay_uncertainty = max(delay_s - delay_low, delay_high - delay_s, delay_grid_step / 2)
        tau_lows, tau_highs = [], []
        for j in region:
            low = fit.tau_bound(profile[j][0], j, inputs[j], threshold, -1, tau_low_limit)
            high = fit.tau_bound(profile[j][0], j, inputs[j], threshold, +1, tau_high_limit)
            tau_lows.append(low)
            tau_highs.append(high)
        tau_identifiable = None not in tau_lows and None not in tau_highs
        tau_relative = max(tau_s - min(tau_lows), max(tau_highs) - tau_s) / tau_s if tau_identifiable else math.inf
        std_start = float(previous.get("std_pv", 0) or 0)
        std_end = float(point.get("std_pv", 0) or 0)
        static_noise = math.hypot(std_start, std_end)
        delta_airspeed = airspeed_end - airspeed_start
        gain_relative = 2 * static_noise / abs(delta_airspeed)
        excitation_snr = abs(delta_airspeed) / static_noise if static_noise > 0 else None
        uncertainty = max(gain_relative, tau_relative)

        warnings = [
            "Effective model includes the existing Pitot filter; no independent filter removal.",
            "Candidate only: independent validation and hardware commissioning are required.",
        ]
        if item["time_base"] == "HMI_RECEIVE_TIME":
            warnings.append("No ESP32 sample time recorded; network jitter is included in the timing.")
        sampling_ok = typical_dt * MIN_SAMPLES_PER_TAU <= tau_s
        settled = duration >= delay_s + SETTLING_TIME_CONSTANTS * tau_s
        excited = excitation_snr is None or excitation_snr >= MIN_EXCITATION_SNR
        if completeness < 0.9 or max(intervals) > max(1.0, 5 * typical_dt):
            warnings.append("Incomplete or gapped time series.")
        if not delay_identifiable:
            warnings.append("Delay reached search boundary; L is not identifiable in this record.")
        if not tau_identifiable:
            warnings.append("Time constant confidence region reaches the search boundary.")
        if not settled:
            warnings.append("Record is too short to establish steady-state dynamics (needs L + 4 tau).")
        if not sampling_ok:
            warnings.append("Sampling is too coarse for this time constant.")
        if not excited:
            warnings.append("Airspeed step is too small relative to the measurement noise.")
        if static_noise == 0:
            warnings.append("No static noise recorded for the operating points; gain uncertainty unknown.")
        if abs(correlation) > 0.8:
            warnings.append("Strong residual correlation; inspect unmodeled dynamics.")
        fit_ok = (
            r_squared is not None
            and r_squared >= MIN_FIT_R2
            and completeness >= 0.9
            and settled
            and sampling_ok
            and excited
            and delay_identifiable
            and tau_identifiable
        )
        item.update(
            tau_s=round(tau_s, 4),
            L_s=round(delay_s, 4),
            delay_identifiable=delay_identifiable,
            rmse_ms=round(math.sqrt(mse), 4),
            r2=round(r_squared, 4) if r_squared is not None else None,
            residual_bias_ms=round(bias, 4),
            residual_lag1=round(correlation, 4),
            data_completeness=round(completeness, 4),
            sample_interval_s=round(typical_dt, 4),
            record_duration_s=round(duration, 3),
            excitation_snr=round(excitation_snr, 2) if excitation_snr is not None else None,
            K_relative_uncertainty=round(gain_relative, 4),
            tau_relative_uncertainty=round(tau_relative, 4) if tau_identifiable else None,
            L_uncertainty_s=round(delay_uncertainty, 4),
            relative_uncertainty=round(uncertainty, 4) if math.isfinite(uncertainty) else None,
            uncertainty_method="Approximate 95 % profile-likelihood region; K from static point noise (2 sigma).",
            fit_acceptable=fit_ok,
            warnings=warnings,
            status="CANDIDATE" if fit_ok else "REVIEW_REQUIRED",
            trace=[
                dict(time_s=round(t - times[0], 4), actual_hz=f, measured_ms=v, model_ms=y)
                for t, f, v, y in zip(times, frequencies, airspeeds, predicted, strict=True)
            ],
        )
        item["candidate_pi"] = simc_parameters(gain, tau_s, delay_s, FREQUENCY_MODEL_LAMBDA_MS / 1000)
        item["simulation"] = simulate_candidate(gain, tau_s, delay_s, item["candidate_pi"])

    return dict(
        schema_version=3,
        measurement="V20 actual Hz to filtered Pitot airspeed",
        advisory_only=True,
        message="Model is an uncommissioned candidate; no PI gains are activated.",
        transitions=transitions,
    )


def analyze_calibration_folder(folder):
    """Read calibration CSV exports and write advisory dynamics.json output."""
    folder = Path(folder)
    with (folder / "raw_samples.csv").open(newline="", encoding="utf-8") as file:
        rows = list(csv.DictReader(file))
    with (folder / "characteristic.csv").open(newline="", encoding="utf-8") as file:
        points = list(csv.DictReader(file))
    result = identify(rows, points)
    (folder / "dynamics.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    fields = (
        "target_hz",
        "status",
        "K_ms_per_hz",
        "tau_s",
        "L_s",
        "rmse_ms",
        "r2",
        "data_completeness",
        "model_valid",
        "hardware_commissioned",
        "warnings",
    )
    with (folder / "dynamic_transitions.csv").open("w", newline="", encoding="utf-8") as file:
        writer = csv.DictWriter(file, fieldnames=fields, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(result["transitions"])
    return result


# ESP32 gain-schedule limits. These MUST equal ESP32/include/AppConfig.h
# (SCHEDULE_*); test_gain_schedule_limits checks this. The ESP32 enforces
# them independently; the HMI only uses them to explain rejections early.
SCHEDULE_FORMAT_VERSION = 2
SCHEDULE_MAX_POINTS = 32
SCHEDULE_MIN_MODELS = 2
SCHEDULE_MIN_LAMBDA_MS = 100
SCHEDULE_MAX_LAMBDA_MS = 60000
SCHEDULE_MIN_GAIN_UMPS_PER_HZ = 50000
SCHEDULE_MAX_GAIN_UMPS_PER_HZ = 10000000
SCHEDULE_MIN_TAU_MS = 50
SCHEDULE_MAX_TAU_MS = 60000
SCHEDULE_MAX_DELAY_MS = 10000
SCHEDULE_MIN_FIT_R2_PERMILLE = 800
SCHEDULE_MAX_UNCERTAINTY_PERMILLE = 250
SCHEDULE_MAX_DELAY_UNCERTAINTY_PERMILLE = 250
# ESP32 SIMC tuning (AppConfig.h FREQUENCY_MODEL_*; a host test checks parity).
# lambda is fixed: the ESP32 refuses a stored schedule with any other lambda.
FREQUENCY_MODEL_LAMBDA_MS = 2000
FREQUENCY_MODEL_KP_SCALE = 1.0
FREQUENCY_MODEL_KI_SCALE = 1.5


def schedule_crc32(points, models, lambda_ms, range_min_mmps, range_max_mmps):
    """CRC-32 of a format-2 configuration, byte-identical to FanCalibration_Checksum()."""
    import struct
    import zlib

    payload = struct.pack('<HH', SCHEDULE_FORMAT_VERSION, len(points))
    payload += b''.join(struct.pack('<II', v, f) for v, f in points)
    payload += struct.pack('<HIII', len(models), lambda_ms, range_min_mmps, range_max_mmps)
    payload += b''.join(
        struct.pack(
            '<HIIIIII',
            m['segment'],
            m['gain_umps_per_hz'],
            m['tau_ms'],
            m['delay_ms'],
            m['fit_r2_permille'],
            m['uncertainty_permille'],
            m['delay_uncertainty_ms'],
        )
        for m in models
    )
    return zlib.crc32(payload) & 0xFFFFFFFF


def model_rejections(model, lambda_ms):
    """Reasons the ESP32 would reject one integer model (empty when acceptable)."""
    reasons = []
    if not SCHEDULE_MIN_GAIN_UMPS_PER_HZ <= model['gain_umps_per_hz'] <= SCHEDULE_MAX_GAIN_UMPS_PER_HZ:
        reasons.append('K outside the ESP32 plausibility limits')
    if not SCHEDULE_MIN_TAU_MS <= model['tau_ms'] <= SCHEDULE_MAX_TAU_MS:
        reasons.append('tau outside the ESP32 plausibility limits')
    if model['delay_ms'] > SCHEDULE_MAX_DELAY_MS:
        reasons.append('L outside the ESP32 plausibility limits')
    if not SCHEDULE_MIN_FIT_R2_PERMILLE <= model['fit_r2_permille'] <= 1000:
        reasons.append('Fit quality R² below the ESP32 minimum')
    if model['uncertainty_permille'] > SCHEDULE_MAX_UNCERTAINTY_PERMILLE:
        reasons.append('K/tau uncertainty above the ESP32 maximum')
    if 1000 * model['delay_uncertainty_ms'] > SCHEDULE_MAX_DELAY_UNCERTAINTY_PERMILLE * (lambda_ms + model['delay_ms']):
        reasons.append('L uncertainty too large relative to lambda + L')
    return reasons


def _simc_gains(gain, tau_s, delay_s, lambda_s):
    """Same arithmetic as FrequencyModel_Design(); for display and review only.

    SIMC base design, then the ESP32's central tuning scales, each exactly once:
    Kp = KP_SCALE * Kp_base, Ki = KI_SCALE * Kp_base / Ti_base, Ti = Kp / Ki.
    """
    horizon = lambda_s + delay_s
    kp_base = tau_s / (gain * horizon)
    ti_base = min(tau_s, 4 * horizon)
    kp = FREQUENCY_MODEL_KP_SCALE * kp_base
    ki = FREQUENCY_MODEL_KI_SCALE * kp_base / ti_base
    return dict(kp_hz_per_mps=kp, ti_s=kp / ki, ki_hz_per_m=ki)


def build_schedule(dynamics, points, lambda_s):
    """Build a candidate format-2 gain schedule from an identified run.

    Returns the exact integers the ESP32 stores (and its CRC), the static
    feedforward points, the SIMC gains the ESP32 will derive and the reasons
    for every segment that was left out. Only the longest contiguous run of
    acceptable segments is used: the ESP32 never interpolates across a gap
    and never extrapolates beyond the identified range. Nothing is sent.
    """
    from .fan_calibration import lookup_points

    if not isinstance(lambda_s, (int, float)) or not math.isfinite(lambda_s):
        raise ValueError('Lambda must be a finite number')
    lambda_ms = round(lambda_s * 1000)
    if not SCHEDULE_MIN_LAMBDA_MS <= lambda_ms <= SCHEDULE_MAX_LAMBDA_MS:
        raise ValueError(
            f'Lambda must lie within {SCHEDULE_MIN_LAMBDA_MS / 1000:g}–{SCHEDULE_MAX_LAMBDA_MS / 1000:g} s'
        )
    lut = lookup_points(points)
    transitions = {t.get('segment'): t for t in dynamics.get('transitions', []) if t.get('segment') is not None}
    segments = []
    for segment in range(len(lut) - 1):
        item = transitions.get(segment)
        reasons = []
        model = None
        if item is None:
            reasons.append('No identification for this segment')
        elif item.get('status') != 'CANDIDATE':
            reasons.append(f"Identification status {item.get('status')}")
        else:
            required = ('K_ms_per_hz', 'tau_s', 'L_s', 'r2', 'relative_uncertainty', 'L_uncertainty_s')
            if any(not isinstance(item.get(key), (int, float)) for key in required):
                reasons.append('Identification is missing K, tau, L, quality or uncertainty')
            else:
                # Round quality towards the conservative side, never upwards.
                model = dict(
                    segment=segment,
                    gain_umps_per_hz=round(item['K_ms_per_hz'] * 1e6),
                    tau_ms=round(item['tau_s'] * 1000),
                    delay_ms=round(item['L_s'] * 1000),
                    fit_r2_permille=max(0, math.floor(item['r2'] * 1000)),
                    uncertainty_permille=math.ceil(item['relative_uncertainty'] * 1000),
                    delay_uncertainty_ms=math.ceil(item['L_uncertainty_s'] * 1000),
                )
                reasons.extend(model_rejections(model, lambda_ms))
                if model['delay_ms'] > lambda_ms:
                    reasons.append('Lambda is below L (outside SIMC guidance)')
        segments.append(dict(segment=segment, model=model if not reasons else None, reasons=reasons))

    best, current = [], []
    for entry in segments:
        current = current + [entry] if entry['model'] else []
        if len(current) > len(best):
            best = current
    models = [entry['model'] for entry in best]
    for entry in segments:
        if entry['model'] and entry not in best:
            entry['reasons'].append('Not part of the longest contiguous validated range')

    def midpoint(segment):
        return (lut[segment][0] + lut[segment + 1][0]) // 2

    result = dict(
        format_version=SCHEDULE_FORMAT_VERSION,
        lambda_s=lambda_ms / 1000,
        lambda_ms=lambda_ms,
        points=[dict(velocity_mmps=v, frequency_mhz=f) for v, f in lut],
        models=models,
        segments=[dict(segment=e['segment'], included=e in best, reasons=e['reasons']) for e in segments],
        scheduling_variable='Shaped airspeed reference (ESP32)',
        advisory_only=True,
    )
    if len(models) < SCHEDULE_MIN_MODELS:
        result.update(
            status='NO_SCHEDULE',
            message=f'At least {SCHEDULE_MIN_MODELS} contiguous validated segments are required',
            range_min_mmps=None,
            range_max_mmps=None,
            crc32=None,
            gains=[],
        )
        return result
    range_min, range_max = midpoint(models[0]['segment']), midpoint(models[-1]['segment'])
    result.update(
        status='CANDIDATE',
        message='Candidate only: approve, transfer, then commission on hardware.',
        range_min_mmps=range_min,
        range_max_mmps=range_max,
        crc32=schedule_crc32(lut, models, lambda_ms, range_min, range_max),
        gains=[
            dict(
                segment=m['segment'],
                airspeed_ms=midpoint(m['segment']) / 1000,
                **_simc_gains(m['gain_umps_per_hz'] / 1e6, m['tau_ms'] / 1000, m['delay_ms'] / 1000, lambda_ms / 1000),
            )
            for m in models
        ],
    )
    return result
