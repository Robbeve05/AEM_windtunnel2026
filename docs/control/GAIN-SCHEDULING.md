# Gain-scheduled frequency PI airspeed control

Engineering report for the gain-scheduled `CONTROL_FREQUENCY_PI` controller.
It covers the decisions, assumptions, the identification procedure, the
safety review, the test results and the hardware commissioning that is still
required. All results in this document come from synthetic data. Nothing here
proves behaviour on the real tunnel.

Units throughout: frequency in Hz, airspeed in m/s, Kp in Hz/(m/s), Ki in
Hz/m, Ti, τ, L and λ in s, K in (m/s)/Hz.

## 1. Summary

- The V20 command is the calibrated feedforward plus a PI correction:
  `f_cmd = clamp(f_ff(r) + u_PI, 0, FREQUENCY_MAX_HZ)`.
- The PI gains come from local first-order-plus-dead-time (FOPDT) models, one
  per calibration segment, designed with SIMC on the ESP32 itself:
  `Kp = KP_SCALE·τ / (K (λ + L))`, `Ki = KI_SCALE·Kp_base / min(τ, 4 (λ + L))`,
  `Ti = Kp / Ki`, with λ = 2 s, KP_SCALE 1.0 and KI_SCALE 1.5 fixed in
  `AppConfig.h`.
- Kp and Ki are interpolated linearly between the validated operating points
  and clipped at the first and last point. Outside the identified range there
  is no PI feedback at all.
- Anti-windup is Simulink-style tracking (back-calculation with `Tt = 1 s` on
  `f_actual − f_ff` of the same sample, Tustin-discretised). Conditional integration was removed
  from the frequency path. See [SIMULINK-ALIGNMENT.md](SIMULINK-ALIGNMENT.md).
- The ESP32 owns the schedule. The Raspberry Pi identifies candidates offline,
  lets the operator approve one, transfers the identified model parameters
  once while the machine is stopped and displays what the ESP32 reports. The
  Pi never computes or streams controller gains and is not in the real-time
  loop.
- A stored schedule only allows AUTO frequency control after it has been
  commissioned on hardware. Every new transfer clears commissioning.

## 2. Control law (ESP32)

`FrequencyModel_Step()` runs once per 10 ms ControlTask cycle in AUTO RUNNING:

1. `f_ff = FrequencyModel_Feedforward(r)`: linear interpolation in the static
   characteristic, blended from 0 Hz below the first point and held above the
   last point (unchanged behaviour).
2. If `r` lies inside `[range_min, range_max]`, the gains are looked up at `r`
   and one parallel PI step with a Ki-aware trapezoidal tracking integrator
   runs on `e = r - y` (equations in
   [SIMULINK-ALIGNMENT.md](SIMULINK-ALIGNMENT.md) section 2).
3. The command is limited to the state band (RUNNING 10–50 Hz). The tracking
   term `Kt·(TR − f_PI)` pulls the integral back towards the frequency the V20
   actually runs (or the limited command when the V20 status is stale).
4. Outside the range see section 4.

The frequency controller keeps its own state (`FrequencyController`) and no
longer uses `PidController`; the torque path still does.

## 3. Scheduling variable: shaped reference, not measured airspeed

Decision: schedule on the shaped quintic reference `r`.

- `r` is smooth and noise-free, so the gains never chatter. The filtered Pitot
  signal still has noise and turbulence, and every gain change would pass that
  noise into the command.
- Scheduling on the output adds a hidden feedback path (y → gains → u → y)
  that the local linear designs do not account for. Scheduling on `r` keeps
  each local loop as designed.
- The tunnel tracks `r` closely (the reference is acceleration-limited to what
  the fan can follow), so `r` is a good proxy for the operating point.
- The feedforward already uses `r`; using the same variable keeps the
  feedforward and the gains consistent.

Limitation: during a large disturbance the true operating point can differ
from `r`. The local gains vary slowly with airspeed (synthetic plant: Kp
falls by about a third over 11 m/s, roughly 3 % per m/s), so a deviation of
1 m/s changes the gains only a few percent. This must still be checked during
commissioning (section 11, step 7).

## 4. Behaviour at and outside the range ends (owner decision)

The owner chose **"Feedforward only below range"**.

- Steady AUTO targets are 0 or lie inside `[range_min, range_max]`.
  `PiCommunicationTask` rejects a SETPOINT outside the range with
  `ERR SCHEDULE_RANGE`, and `ControlTask` limits the target again with
  `FrequencyModel_LimitTarget()`. Since the frequency-limits change a target
  of 0 (or a non-finite one) maps to `range_min`: the fan never runs
  continuously below the calibrated range or below 10 Hz. The HMI sees the
  result as `sp_effective` and `sp_limited`. See
  [FREQUENCY-LIMITS.md](FREQUENCY-LIMITS.md).
- While the reference is below `range_min` there is no PI feedback and no
  integration. The command is the feedforward plus the last PI correction,
  which fades monotonically with the reference (`correction × r / r_previous`,
  only while `r` decreases). In RUNNING the result is clamped to 10–50 Hz.
  RUNNING now starts at 10 Hz: the reference starts at the steady airspeed of
  10 Hz and the correction is initialised so the first command is 10 Hz
  (bumpless). Stopping is the V20 OFF1 ramp after STOP, not a controlled ramp
  to 0 m/s.
- When the reference enters the range, PI engages bumplessly: the integral is
  set so that `Kp e + I` equals the held correction.
- Above the range nothing extrapolates; targets are limited to `range_max`.
- There is no fixed-gain fallback anywhere (none was approved).

## 5. Bumpless gain changes

The integral is stored in output units (Hz), not as `∫e`. A gain change
therefore leaves the integral term unchanged, and only the proportional term
changes by `ΔKp · e`. Since Kp is continuous along the reference and the error
is small in steady operation, the command stays continuous. The integrator is
never reset by a gain change; it is reset only by the existing STOP, FAULT and
mode-change paths.

Synthetic test result: largest command change per 10 ms during engage and fade
0.044 Hz; across all scheduling breakpoints with a continuous integral, no
jumps beyond the test bound.

## 6. Stored configuration (NVS format 2)

`FanCalibrationData` format 2 extends the static characteristic (format 1):

| Field | Type | Meaning |
| --- | --- | --- |
| version, count, point[ ] | u16, u16, (u32 mm/s, u32 mHz) | Static characteristic, unchanged |
| model_count | u16 | Number of contiguous local models (≥ 2) |
| lambda_ms | u32 | SIMC λ, 100–60000 ms |
| range_min_mmps, range_max_mmps | u32 | Must equal the midpoints of the first and last modelled segment |
| model[j] | u16 segment + 6 × u32 | K [µm/s per Hz], τ [ms], L [ms], R² [‰], K/τ uncertainty [‰], L uncertainty [ms] |
| crc | u32 | CRC-32/ISO-HDLC over all fields above |

The format-1 CRC prefix is unchanged, so existing format-1 records and their
CRCs stay valid. A legacy format-1 blob is migrated in RAM on boot and stays
usable as a static characteristic; it has no models, so AUTO frequency control
reports `GAIN_SCHEDULE_MISSING`.

Validation on the ESP32 (`FanCalibration_Validate()`), independent of the HMI:
monotonic points, model count, contiguous segments, plausibility limits for K,
τ and L, R² ≥ 0.800, K/τ uncertainty ≤ 25 %, L uncertainty ≤ 25 % of λ + L,
λ limits, exact range midpoints and the CRC. The limits are in `AppConfig.h`
(`SCHEDULE_*`); the HMI mirrors them and a host test checks they are equal.

Atomic update: the new configuration is written to the inactive A/B slot,
committed, read back and compared. Then the commissioning record is erased and
committed, and only then the slot selector is switched. An interrupted
transfer at any point leaves either the old configuration (uncommissioned) or
the new configuration (uncommissioned); it never leaves a commissioned
configuration that was not the one commissioned.

Commissioning record: NVS key `commissioned` holds the CRC of the commissioned
configuration. It counts only while it equals the active CRC.
`CAL_COMMISSION <crc>` writes it (READY and stopped only); every `CAL_COMMIT`
and `CAL_RESET` clears it.

The ESP32 rebuilds its RAM schedule only when the stored configuration changes
and never while STARTING, RUNNING or STOP.

## 7. Protocol and telemetry

New or extended commands (all require READY and motor stopped):

```
CAL_BEGIN 2 <points> <models> <lambda_ms> <range_min_mmps> <range_max_mmps> <crc>
CAL_POINT <i> <velocity_mmps> <frequency_mhz>
CAL_MODEL <j> <segment> <gain_umps_per_hz> <tau_ms> <delay_ms> <r2_permille> <unc_permille> <delay_unc_ms>
CAL_COMMIT
CAL_COMMISSION <crc>
```

`CAL_BEGIN 1 <points> <crc>` still works for a static characteristic only.

New STATUS keys (the HMI shows these and never its own assumptions):
`cal_models`, `cal_lambda_ms`, `cal_range_min_mps`, `cal_range_max_mps`,
`cal_commissioned`, `cal_schedule_valid`, `sched_active`, `sched_in_range`,
`sched_airspeed_mps`, `ff_hz`, `pi_hz`, `kp_hz_per_mps`, `ki_hz_per_m`,
`ti_s`, `cmd_saturated` and `sample_ms` (ESP32 Pitot sample time). The
Simulink alignment replaced `aw_held` with the tracking diagnostics listed in
[SIMULINK-ALIGNMENT.md](SIMULINK-ALIGNMENT.md) section 6.
`cal_version` now reports 0 when no calibration is stored.

FIRST_FAULT records replace `model_gain`, `model_tau_s` and `model_delay_s`
with `schedule_models`, `schedule_min_mps` and `schedule_max_mps`
(`model_lambda_s` stays). The HMI still reads older records.

New configuration failure reasons: `FAN_CALIBRATION_MISSING`,
`GAIN_SCHEDULE_MISSING`, `GAIN_SCHEDULE_INVALID`,
`FREQUENCY_CONTROLLER_INVALID`, `GAIN_SCHEDULE_NOT_COMMISSIONED`, and
`GAIN_SCHEDULE_TUNING_MISMATCH` (stored λ differs from
`FREQUENCY_MODEL_LAMBDA_MS`).

## 8. Identification (HMI, offline)

`backend/fan_dynamics.py identify()` fits one FOPDT model per calibration
transition (segment between two static points):

- Input: the **measured V20 actual frequency**, not the command, held with a
  zero-order hold and delayed by L, so the V20 ramp is part of the input and
  not of the model.
- Output: the recorded filtered Pitot airspeed. The Pitot filter is part of
  the effective model (it is in the real loop too).
- Time base: the ESP32 sample time `sample_ms` when every row of the
  transition has one; otherwise the HMI receive time (warning).
- K: secant gain between the two static points, from the mean actual
  frequencies. The operating point is the mean of the two airspeeds.
- τ and L: least squares. L on a grid with the sample interval as step (at
  most 31 points, up to 3 s or a quarter of the record); τ by a logarithmic scan
  and golden-section refinement for each L.
- Uncertainty: approximate 95 % profile-likelihood region,
  `SSE ≤ SSE_min (1 + 5.991 / n_eff)`, with `n_eff` reduced for lag-1 residual
  correlation. L uncertainty is the half-width of the region (at least half a
  grid step); τ uncertainty is the relative half-width. K uncertainty is
  2 × the combined static standard deviation of the two points divided by the
  airspeed step. The stored "K/τ uncertainty" is the larger of the two.

A transition is a CANDIDATE only if all checks pass: R² ≥ 0.8, data
completeness ≥ 90 %, the record covers L + 4τ, at least 5 samples per τ, an
airspeed step of at least 10 × the static noise, and neither the L nor the τ
confidence region touches the search boundary. Otherwise it is
REVIEW_REQUIRED with the reasons listed. No parameter is ever filled in or
estimated without data.

### Procedure improvement: minimum dwell

The static stability gate can finish a point after about 8 s, which is shorter
than L + 4τ at low airspeed. `CalibrationConfig.min_dwell_s` (default 20 s)
keeps each frequency for at least that long after its FREQ command. During the
dwell only the latest averaging window is kept, so the static mean is the most
settled one. A typical 9-point run now takes about 3–4 minutes.

Remaining assumptions: the V20 actual frequency in STATUS can lag the Pitot
sample by up to one Modbus poll, which ends up in L; residuals of filtered
data are correlated, which the n_eff correction only approximates; a local
FOPDT model for a 5 Hz step on a nonlinear fan is an approximation (the
synthetic test shows the fitted τ follows the operating point within 30 %).

## 9. Schedule building, approval, transfer, commissioning

1. **Candidate** (`build_schedule()`, GET `.../schedule?lambda_s=`): converts
   the CANDIDATE transitions to the exact integers the ESP32 stores (quality
   rounded conservatively), applies the ESP32 limits, rejects λ < L (outside
   SIMC guidance), keeps the longest contiguous run of acceptable segments and
   computes the range, the CRC and the gains the ESP32 will derive. Nothing is
   sent.
2. **Approved** (POST `.../schedule/approve`, with confirmation): stores
   `schedule.json` in the run folder. HMI only.
3. **Transferred** (Save & Activate): uploads format 2 and verifies through
   telemetry that the CRC, format, model count and schedule validity match and
   that commissioning is 0. Without an approved schedule, format 1 is sent as
   before.
4. **Commissioned** (POST `.../schedule/commission` with the CRC as
   confirmation, after the hardware tests below): only when the approved
   schedule is the active ESP32 configuration. Verified through telemetry.

Settings → Calibration shows the candidate, the approved schedule and the
active ESP32 configuration side by side, plus a live card with the ESP32's
scheduling point, Kp, Ki, Ti, feedforward, PI correction, applied and actual
frequency, range state, anti-windup and saturation.

## 10. Safety review

| Item | Finding and handling |
| --- | --- |
| V20 minimum frequency (P1080) | Not verified on this drive. Firmware RUNNING band is 10–50 Hz (`FREQUENCY_MIN_RUNNING_HZ`); P1080 must be ≤ 10 Hz. If P1080 > command, the V20 runs faster than commanded: tracking on the actual frequency keeps the integral consistent. The calibration start frequency must be ≥ P1080. **Verify P1080 before commissioning.** |
| 10 Hz minimum, 50 Hz maximum | State-dependent band from `StateMachine_FrequencyLimits()`; the final command is clamped once; tracking anti-windup bounds the integral (`trk_src`, `trk_err_hz`). |
| Range ends | Targets limited to the identified range; feedforward only below it with a fading correction; no extrapolation of gains. |
| Invalid or corrupt data | ESP32 validates every field and the CRC; invalid data gives `GAIN_SCHEDULE_INVALID` and AUTO frequency cannot start. Interrupted updates recover to an uncommissioned configuration. |
| Uncommissioned data | AUTO frequency blocked with `GAIN_SCHEDULE_NOT_COMMISSIONED`, except in an explicit `FREQUENCY_SCHEDULE_COMMISSIONING_BUILD=1` firmware or `SIMULATION_MODE`. |
| Pitot failure | Unchanged: invalid Pitot data in RUNNING faults the machine (`FAULT_SENSOR`); the controller also refuses non-finite or negative airspeed. |
| Pi communication failure | Unchanged: heartbeat loss faults the machine. The Pi is not in the loop, so its loss never changes gains. |
| Changes while running | Uploads and commissioning need READY and stopped; the schedule is never rebuilt in STARTING, RUNNING or STOP. |
| Fixed-gain fallback | None. Not approved. |

## 11. Hardware commissioning (required before use)

Run with a firmware built with `FREQUENCY_SCHEDULE_COMMISSIONING_BUILD=1`,
with the safety chain commissioned and a person at the physical STOP.

1. Read and record V20 P1080, P1082, P1120 and P1121. Confirm P1082 ≤ 50 Hz
   and the calibration start frequency ≥ P1080.
2. Run a calibration with the default 20 s dwell. Check that every transition
   used `ESP32_SAMPLE_MS` timing and review all warnings.
3. Approve with λ = 2 s (the central value; check λ ≥ 2 × the largest L)
   and transfer. Confirm `cal_schedule_valid=1` and `cal_commissioned=0`.
4. Small setpoint steps (for example ±1 m/s) at the lower end, middle and
   upper end of the range. Check overshoot, settling and that `trk_err_hz` is
   only large during V20 ramps and saturation.
5. A ramp through the whole range. Check the command has no visible jumps at
   the operating points (gain changes).
6. Start-up from 0 and stop to 0. Check STARTING ramps to 10 Hz, RUNNING
   starts without a command jump, the feedforward-only phase below the range
   and a smooth engagement.
7. A disturbance (for example a test-section change) at mid range. Check that
   scheduling on the reference stays acceptable.
8. Saturation: a target that needs about 50 Hz. Check the clamp and quick
   recovery.
9. Pitot disconnect and Pi disconnect while running: check the existing
   faults.
10. Only after all of these pass: flash the normal firmware
    (`FREQUENCY_SCHEDULE_COMMISSIONING_BUILD=0`) and mark the schedule
    commissioned in the HMI.

Any new calibration, λ or transfer invalidates commissioning and needs these
steps again.

## 12. Verification (software only)

| Suite | Result |
| --- | --- |
| ESP32 host tests (gcc on Linux, all cases in `run_host_tests.ps1`) | 36 of 43 pass; the other 7 use `windows.h` and need the Windows runner |
| `gain_schedule` (new) | SIMC values, interpolation, continuity, no extrapolation, units, bumpless updates, engage/fade (max 0.044 Hz per 10 ms), saturation, anti-windup, tracking, invalid input, closed loop |
| `fan_calibration` | Format-1 compatibility (CRC 364007285), legacy migration, format 2 (CRC 4061865016), invalid models, commissioning binding, interrupted activation |
| `control`, `control_frequency` | Failure reasons, commissioning gate, no rebuild while running, AUTO frequency run |
| HMI unit tests | 143 pass, including identification, uncertainty, schedule CRC equal to the firmware vector, AppConfig limit parity, approve/transfer/commission workflow and the native panel |

Synthetic closed loop (plant v = 0.9 f − 0.004 f², τ = 30/(v + 5) s,
L = 0.25 s, λ = 1 s, V20 ramp 10 Hz/s, 100 ms command and status latency,
measurement noise): steady error 0.003 m/s, overshoot 0.53 m/s on a 20 → 33
m/s change, largest command step 0.093 Hz per cycle.

The frequency-limits change (see [FREQUENCY-LIMITS.md](FREQUENCY-LIMITS.md))
added back-calculation tracking; the same closed loop now gives steady error
0.003 m/s, overshoot 0.51 m/s, largest command step 0.093 Hz. The engage/fade
figure is unchanged (0.044 Hz).

The Simulink alignment (tracking anti-windup, KI_SCALE 1.5, λ = 2 s) changes
these figures to overshoot 1.15 m/s and largest command step 0.075 Hz; see
[SIMULINK-ALIGNMENT.md](SIMULINK-ALIGNMENT.md) sections 8 and 9.

Not run here: the PlatformIO ESP32 build and the Windows host runner. Neither
replaces the hardware commissioning above.
