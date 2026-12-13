# AUTO frequency controller: alignment with the Simulink model

Engineering report for aligning `CONTROL_FREQUENCY_PI` (AUTO) on the ESP32
with the Simulink model (`simulink_model.pdf`, `Windtunnel_parameters.m`).
All results come from host tests with synthetic data. **Nothing here is
validated on the tunnel.** Section 10 lists the hardware steps.

Units: frequency Hz, airspeed m/s, Kp Hz/(m/s), Ki Hz/m, Ti/τ/L/λ/Tt s,
K (m/s)/Hz.

## 1. Architecture (Simulink → firmware)

| Simulink block | Firmware |
| --- | --- |
| Requested windspeed → `SetpointCurve` (quintic) | `SetpointCurve.c`, unchanged: 5 s minimum, 2 m/s², 2 m/s³, equal to `SetpointCurve.m` |
| Feedforward LUT (v_ref → f_ff), linear, clipped | `FrequencyModel_Feedforward()` on the **NVS calibration** (never the synthetic `f_cal`/`v_cal`) |
| Kp LUT, Ki LUT (v_ref → gain), linear, clipped | `FrequencyModel_Gains()`, gains designed on the ESP32 from the identified K/τ/L; now clips at the first and last operating point |
| `Kp_scale`, `Ki_scale` gains after the LUTs | `FREQUENCY_MODEL_KP_SCALE` 1.0, `FREQUENCY_MODEL_KI_SCALE` 1.5, applied once in `FrequencyModel_Design()` |
| Continuous (analog) PI, parallel, external gains, tracking port | `FrequencyModel_Step()`, discretised with Tustin (section 2) |
| Tracking = f_actual − f_ff | Same 10 ms sample, no unit delay (Tustin of the analog loop) |
| Saturation 0–50 Hz | State band from `StateMachine_FrequencyLimits()` (RUNNING 10–50 Hz) |
| Windspeed filter `1/(0.1 s + 1)` | `PITOT_FILTER_HZ` 1.59 Hz (τ = 0.100 s, was 1.0 Hz), discretised with Tustin on the real sample interval (was a matched-pole `1 − e^(−ωT)` filter) |
| `1/z` on the measured windspeed | Not added (section 7) |

## 2. Control law and discretisation

The Simulink controller is continuous. The ESP32 discretises it with Tustin
(bilinear, `s → (2/Ts)(z − 1)/(z + 1)`), which for an integrator is the
trapezoidal rule. Every 10 ms in AUTO RUNNING, with `h = Ts/2`, `Kt = 1/Tt_aw`, `Tt_aw = 1 s`
(`AUTO_TRACKING_TIME_S`):

```text
e      = v_ref − v_meas
P      = Kp·e
f_PI   = P + I
f_raw  = f_ff + f_PI
f_cmd  = clamp(f_raw, f_min(state), f_max(state))
dI/dt  = Ki·e + Kt·(TR − f_PI)          TR = tracking signal of the same sample
```

Tustin makes I[k] depend on itself through the tracking term (direct
feedthrough). The firmware solves this exactly instead of adding a delay:

```text
forcing = Ki[k]·e[k] + Kt·(TR[k] − Kp[k]·e[k])
I[k]    = (S + h·forcing) / (1 + h·Kt)
S_next  = I[k] + h·(Ki[k]·e[k] + Kt·(TR[k] − f_PI[k]))
```

`S` carries `I[k−1] + h·(Ki[k−1]e[k−1] + …)`, so the update is
`I[k] = I[k−1] + Ts/2·(Ki[k]e[k] + Ki[k−1]e[k−1]) + tracking terms`: aware of
gain changes. The integral is stored in Hz and is never reset by a gain
change, only by leaving RUNNING, FAULT or a mode change.

Tracking signal of the same sample:

| Source (`trk_src`) | Condition | TR |
| --- | --- | --- |
| `ACTUAL` | V20 status fresh (`Control_MotorFeedbackFresh`) **and** age ≤ `AUTO_TRACKING_FEEDBACK_MAX_AGE_MS` (250 ms) | `f_actual − f_ff` |
| `COMMAND` | feedback stale, missing or invalid | `f_cmd − f_ff` (saturation-based anti-windup) |
| `NONE` | outside the identified range (no PI) | no tracking term |

In the `COMMAND` case TR depends on I[k] through the saturation. Unsaturated
TR = f_PI and the tracking term is zero; saturated TR = limit − f_ff is
constant and the exact solution stays at that limit. The firmware computes
the unsaturated solution first and, if it saturates, solves again with the
constant TR.

**This replaces conditional integration** in the frequency path (owner spec).
`FrequencyModel_RejectIntegration()`, `TrackingError()`,
`PidController_TrackIntegral()`, `AUTO_TRACKING_TOLERANCE_HZ` and
`AUTO_TRACKING_TIME_FACTOR` are removed. `Kt = 1/Tt` with a fixed 1 s replaces
the earlier `Kt = 1/(factor·Ti)`. The torque path (CONTROL_TYPE 0) still uses
`PidController` with conditional integration and is unchanged.

Saturated equilibrium: with the command held at 50 Hz and tracking active the
integral settles where `Ki·e + Kt·(TR − f_PI) = 0`, so
`f_raw = 50 + Ki·e/Kt`. The integral is bounded and the recovery after the
target drops is fast (test: 373 cycles = 3.7 s).

## 3. Gain design (SIMC, owner values)

```text
Kp_base = τ / (K·(λ + L))      Ti_base = min(τ, 4·(λ + L))
Kp      = KP_SCALE · Kp_base   Ki      = KI_SCALE · Kp_base / Ti_base
Ti      = Kp / Ki  (ISA, reported as ti_s)
```

λ = `FREQUENCY_MODEL_LAMBDA_S` 2.0 s, KP_SCALE 1.0, KI_SCALE 1.5, all in
`AppConfig.h` section with the `SCHEDULE_*` limits, each applied once.
`HMI/backend/fan_dynamics.py` mirrors the same values; a host test checks
both against the MATLAB values at four points (Kp 2.884615 / 1.979167 /
1.505882 / 1.244444, Ki 0.961538 / 0.781250 / 0.705882 / 0.666667).

λ is now fixed centrally. The stored schedule still carries `lambda_ms`
(bound to the CRC and to commissioning); a schedule with a different λ is
refused (`FREQUENCY_SCHEDULE_TUNING_MISMATCH`, failure reason
`GAIN_SCHEDULE_TUNING_MISMATCH`), and the HMI only approves λ = 2 s. The scale
factors are not part of the CRC: changing either needs a firmware change and
recommissioning (stated in `AppConfig.h`).

Dynamic identification of K, τ and L per segment already exists in the
automatic calibration (`fan_dynamics.identify()`, see
[GAIN-SCHEDULING.md](GAIN-SCHEDULING.md) section 8). No new procedure was
needed.

## 4. Validity layers (spec §13)

The old zero-gain `FREQUENCY_MODEL_*` flags were already removed in the
gain-scheduling commit. The four layers are now separate:

| Layer | Where | Meaning |
| --- | --- | --- |
| Simulation | `SIMULATION_MODE`, synthetic tables only in host tests | Never stored, never sent to hardware |
| Software | `cal_schedule_valid`, CRC, `FanCalibration_Validate()` | Data is complete, plausible and consistent |
| Identification | R², uncertainties, coverage (`SCHEDULE_*`, HMI CANDIDATE status) | Fit is good enough to design gains |
| Commissioning | `CAL_COMMISSION <crc>` record, or a `FREQUENCY_SCHEDULE_COMMISSIONING_BUILD=1` firmware | Tested on the tunnel |

AUTO frequency control needs software validity and commissioning; a new
transfer always clears commissioning.

## 5. Feedforward and gain tables

- The feedforward is the real NVS static calibration. A static-only (format 1)
  upload keeps the feedforward but leaves no gain schedule, so AUTO is
  blocked (`GAIN_SCHEDULE_MISSING`). Gains are never overwritten by a static
  calibration.
- **Deviation:** the gain breakpoints are still the midpoints of the static
  calibration segments (NVS format 2 couples them). The tables are therefore
  not fully independent: gains always come from the dynamic identification of
  the same calibration run. Decoupling needs a new storage format and was not
  done here.

## 6. Diagnostics (STATUS keys)

Existing: `sp`, `sp_effective`, `pv`, `ff_hz`, `pi_hz`, `unlimited_hz`,
`applied_hz`, `actual_hz`, `kp_hz_per_mps`, `ki_hz_per_m`, `ti_s`,
`sched_airspeed_mps`, `sched_in_range`, `pi_active`, `cmd_saturated`,
`aw_tracking` (now: tracking source is not NONE), `run_phase`.

New: `err_mps` (e), `p_hz`, `i_hz`, `trk_src` (`NONE`/`ACTUAL`/`COMMAND`),
`trk_sig_hz` (TR), `trk_err_hz` (TR − f_PI), `trk_rate_hz_s`
(Kt·(TR − f_PI)), `v20_age_ms` (age of the V20 status).

Removed: `aw_held` (no conditional integration any more). The HMI
calibration panel shows the new values in words.

## 7. Remaining differences to Simulink

| Difference | Reason |
| --- | --- |
| PI only inside the identified range; feedforward plus a fading correction below it | Owner decision "Feedforward only below range" (gain scheduling) |
| Command band 10–50 Hz in RUNNING, 0 Hz elsewhere | Frequency-limits change |
| Targets limited to the identified range (40 m/s → 37.9 m/s in the test) | No gains outside the identified range |
| No extra `1/z` on the measured windspeed | The real loop already has acquisition delay and a 5-sample moving average before the 0.1 s filter; an extra delay would only add phase lag |
| Moving average + low-pass instead of the single low-pass | Existing Pitot acquisition, not changed |
| Low-pass on differential pressure, not on windspeed | Existing acquisition. Small-signal the time constant on airspeed is the same 0.1 s; large steps differ slightly through the square root |
| HMI offline simulation (`simulate_candidate`) still uses conditional integration | Advisory only; not used by the firmware |

## 8. Firmware vs Simulink comparison (host test `simulink_parity`)

Two independent double-precision references of the Simulink controller
(SetpointCurve.m, clipped LUTs, continuous PI with tracking) run beside the
firmware: one discretised with Tustin, and one analog (the continuous PI
integrated with 100 RK4 sub-steps per sample on linearly interpolated
inputs). They run on the same synthetic plant (FOPDT
with the MATLAB K/τ/L, V20 at 10 Hz/s, 100 ms write/status delay, 0.1 s
filter). Identified range 8.45–37.9 m/s.

**Scenario A**, requests inside the range (20 → 30 → 20 → 35 → 10 → 25 m/s,
up and down). Largest difference over the whole run:

| Signal | Max |Simulink (Tustin) − firmware| |
| --- | --- |
| v_ref | 2.2·10⁻⁶ m/s |
| f_ff | 4.5·10⁻⁶ Hz |
| Kp, Ki | 4.5·10⁻⁷, 1.2·10⁻⁷ |
| P, I, f_PI | 7.0·10⁻⁶, 1.1·10⁻⁵, 1.5·10⁻⁵ Hz |
| tracking | 1.6·10⁻⁵ Hz |
| f_cmd | 1.6·10⁻⁵ Hz |

The firmware equals the Tustin-discretised controller to float precision.
Against the analog PI the largest difference is 1.8·10⁻⁵ Hz in I and
2.2·10⁻⁵ Hz in the command, so at 10 ms the Tustin discretisation error is
negligible. Overshoot on rising requests 0.57 m/s.

**Scenario B**, 10 → 20 → 30 → 40 → 30 → 20 → 10 m/s from start-up. The
firmware settles at every target (largest settled error 0.0001 m/s; 40 m/s is
limited to 37.9 m/s). Differences to Simulink up to 3 m/s in v_ref and 8 Hz in
the command. They come only from the deliberate deviations in section 7:
the start at 10 Hz with feedforward below the range, the 40 → 37.9 m/s limit
and the integral built up while Simulink integrates from 0. Before the first
limited request v_ref is identical (1.2·10⁻⁶ m/s).

## 9. Closed-loop regression (synthetic nonlinear plant)

`gain_schedule` closed loop (λ = 2 s, KI_SCALE 1.5): steady error 0.003 m/s,
overshoot **1.15 m/s** on 20 → 33 m/s (was 0.53 m/s with λ = 1 s and
conditional integration), largest command step 0.075 Hz per cycle. Start
handover overshoot 1.00 m/s (was 0.21 m/s). Checks on the same plant: KI_SCALE
1.0 gives 0.90 m/s; command-only tracking gives 1.31 m/s. The larger overshoot
comes from the owner's tuning (KI_SCALE 1.5), not from the tracking
anti-windup. It is a synthetic plant; the real overshoot must be measured on
the tunnel.

## 10. Hardware commissioning still required

In addition to [GAIN-SCHEDULING.md](GAIN-SCHEDULING.md) section 11:

1. Recalibrate with the 1.59 Hz Pitot filter (the HMI refuses a calibration
   whose filter differs from the ESP32's) and transfer the schedule with
   λ = 2 s.
2. Confirm `trk_src=ACTUAL` during normal running and `v20_age_ms` well below
   250 ms; force a Modbus delay and confirm `COMMAND`.
3. Small steps at low, mid and high range: measure overshoot with KI_SCALE
   1.5; reduce it only by changing the central scales and recommissioning.
4. Saturation (target needing about 50 Hz) and a V20 ramp: check the integral
   stays bounded (`i_hz`, `trk_err_hz`) and recovers quickly.
5. Verify V20 P1080 ≤ 10 Hz and P1120 as before.
