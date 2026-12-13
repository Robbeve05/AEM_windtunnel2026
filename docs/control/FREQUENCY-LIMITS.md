# State-dependent frequency limits and startup behaviour

Status: implemented in firmware and HMI, verified on the host only.
**Not validated on the tunnel.** Section 9 lists what must be checked on
hardware before use.

## 1. Requirement

| Constant (`AppConfig.h` section 05) | Value | Meaning |
| --- | --- | --- |
| `FREQUENCY_STOP_HZ` | 0 Hz | Command in every state that does not run the fan |
| `FREQUENCY_MIN_RUNNING_HZ` | 10 Hz | Lowest continuous running frequency |
| `FREQUENCY_MAX_RUNNING_HZ` | 50 Hz | Highest command, ever (`MANUAL_MAX_HZ` is now this constant) |
| `FREQUENCY_STARTUP_HZ` | `FREQUENCY_MIN_RUNNING_HZ` | Command during the start ramp |
| `STARTUP_FREQUENCY_TOLERANCE_HZ` | 0.2 Hz | RUNNING is entered at `actual ≥ 10 − 0.2 Hz` |
| `STARTUP_FREQUENCY_TIMEOUT_MS` | 20 000 ms | Whole STARTING phase, RUN acknowledgement included |
| `AUTO_TRACKING_TIME_FACTOR` | 1.0 | Back-calculation time `Tt = factor × Ti` |

0–10 Hz is only passed through while the drive starts or stops. Continuous
operation is only allowed inside 10–50 Hz, in MANUAL and AUTO alike.

## 2. Existing implementation and its shortcomings

- STARTING commanded 0 Hz and went to RUNNING as soon as the V20 acknowledged
  RUN (`start_confirmed`). RUNNING therefore began at 0 Hz.
- RUNNING limited the command to 0–50 Hz only. MANUAL accepted any FREQ from 0
  to 50 Hz and AUTO could run below 10 Hz in the feedforward-only region.
- Anti-windup was conditional integration only. It held the integral but never
  brought it back when the V20 ran away from the command (ramp, P1080).
- The HMI saw requested and actual frequency, but not the unrestricted
  command, the band in force or the start/stop phase.
- The calibration ramp-down commanded 0 Hz while running.

## 3. State transitions

Only the STARTING guard changed. No state, fault code, interlock or safety
input was added, removed or reordered.

| State | Frequency limits | PI |
| --- | --- | --- |
| INIT, WAIT, STOPPED_PREPARE | [0, 0] (no RUN) | reset |
| READY | [0, 0] | reset |
| STARTING, before RUN acknowledgement | [0, 0] (zero-reference RUN handshake, unchanged) | reset |
| STARTING, RUN acknowledged | [10, 10]: the V20 accelerates on its own ramp (P1120) | reset |
| RUNNING | [10, 50] | enabled inside the calibrated range |
| STOP | run = false, V20 OFF1 ramp (P1121), unchanged | reset |
| FAULT | unchanged (disarm, output 0) | reset |

STARTING:

```text
STOP request or STOP circuit open            -> STOP        (unchanged)
start_confirmed && running_frequency_reached -> RUNNING     (new guard)
!start_confirmed && t >= V20_START_TIMEOUT_MS (5 s)
  or t >= STARTUP_FREQUENCY_TIMEOUT_MS (20 s) -> FAULT_START_TIMEOUT (existing fault)
```

`running_frequency_reached` needs fresh, valid V20 status (`motor.ok`,
`status_valid`, finite, within 0–50 Hz, younger than `MOTOR_STATUS_TIMEOUT_MS`)
and an actual frequency of at least 9.8 Hz. Stale or invalid feedback can only
keep the machine in STARTING until the timeout, never move it to RUNNING.

E-stop, the safety relay, the hardware enable and every interlock are checked
by the existing generic code before the per-state switch. They act in STARTING
exactly as before (tests: E-stop in both STARTING phases and in RUNNING).

The machine never restarts on its own: a timeout ends in FAULT, and FAULT needs
a physical RESET followed by a physical START.

## 4. Frequency limiting

One function decides the band: `StateMachine_FrequencyLimits(state,
start_confirmed)`. ControlTask calls it once per 10 ms cycle and passes the
band to whichever path runs:

```text
f_unlimited = f_ff + Δf_PI                       (AUTO, frequency PI)
f_unlimited = manual_hz                          (MANUAL)
f_cmd       = clamp(f_unlimited, min_hz, max_hz) (RUNNING: 10..50 Hz)
```

- `FrequencyModel_Command` and `TorqueModel_Command` clamp to the band they are
  given; nothing else limits again. `Control_PublishStatus` keeps its existing
  last-line 0..max clamp on the output percentage.
- MANUAL: the quintic setpoint curve runs towards
  `StateMachine_LimitFrequency(manual_hz)`. FREQ 0 means "lowest running
  frequency"; stopping is the STOP button.
- AUTO: gains are never extrapolated. Below the calibrated range the command is
  feedforward (plus the fading held correction) and is clamped to 10 Hz.
- Torque PI (`CONTROL_TYPE 0`): `TorqueModel.min_command_hz` is set to the band
  minimum each cycle, so it obeys the same limits.

### Requests outside the limits

| Request | ESP32 | HMI |
| --- | --- | --- |
| `FREQ 0` | accepted: runs at 10 Hz | accepted |
| `FREQ` in (0, 10) Hz, for example 5 | rejected, `ERR` | rejected before sending |
| `FREQ 10` … `FREQ 50` | accepted | accepted (and inside the configured manual range) |
| `FREQ` > 50 Hz | rejected (unchanged) | rejected (unchanged) |
| `SETPOINT 0` | accepted: effective setpoint = calibrated minimum, `sp_limited=1` | shown as "effective … (LIMITED to calibrated range)" |
| `SETPOINT` in (0, range_min) or above range_max | `ERR SCHEDULE_RANGE` (unchanged) | error shown |
| `CAL_POINT` below 10 000 mHz | rejected (new uploads only; stored tables stay valid) | `lookup_points` refuses it |

## 5. Anti-windup

The existing conditional integration stays. A back-calculation term is added,
applied after the conditional check in the same cycle:

```text
tracking_error = f_track − f_unlimited
f_track        = actual V20 frequency if fresh and valid, otherwise f_cmd (the limited command)
dI/dt          = Ki·e + Kt·tracking_error,      Kt = 1 / (AUTO_TRACKING_TIME_FACTOR · Ti)
```

- Only the part of the tracking error beyond `AUTO_TRACKING_TOLERANCE_HZ`
  (0.2 Hz, the existing tolerance) is used, so normal operation inside the
  tolerance is unchanged.
- Stale or invalid Modbus feedback falls back to the limited command: then the
  term acts only on saturation and never on a V20 frequency that is not known.
- Outside RUNNING the PI and the frequency controller are reset every cycle, so
  nothing accumulates while starting, stopping, stopped or in FAULT.
- Diagnostics: `aw_held` (conditional integration rejected the increment),
  `aw_tracking` (back-calculation active this cycle).

## 6. Bumpless transfer

- **STARTING → RUNNING (AUTO, frequency PI):** the airspeed reference starts at
  the steady airspeed of 10 Hz on the static characteristic
  (`FrequencyModel_AirspeedAt`, the exact inverse of the feedforward), and the
  correction is initialised so that the first command is exactly 10 Hz. With a
  consistent calibration that correction is 0, so the PI does not have to
  unwind an offset caused by an airspeed that still lags the fan.
- **STARTING → RUNNING (MANUAL):** the frequency curve starts at the measured V20
  frequency (≥ 9.8 Hz), as before.
- **PI activation inside RUNNING:** unchanged bumpless engagement at the range
  boundary (integral set so `Kp·e + I` equals the held correction).
- **Deactivation:** leaving RUNNING resets the PI; the V20 OFF1 ramp takes the
  fan to 0 Hz. There is no second ramp in the firmware.

## 7. V20 configuration requirements

These are **not verified** on this drive. No V20 parameter was changed.

| Parameter | Requirement |
| --- | --- |
| P1080 (minimum frequency) | Must be ≤ 10 Hz. If it is higher, the V20 runs above the command; RUNNING is still entered, and the tracking term keeps the integral consistent. Calibration start frequency must be ≥ P1080. |
| P1082 (maximum frequency) | ≤ 50 Hz. |
| P1120 (ramp-up time, 0 → P1082) | The start ramp to 10 Hz takes `P1120 × 10 / P1082`. With the 20 s timeout this allows P1120 up to about 100 s at P1082 = 50 Hz, minus the RUN acknowledgement time. |
| P1121 (ramp-down time) | Unchanged requirement: the stop from 50 Hz must fit `NORMAL_STOP_TIMEOUT_MS` (30 s). |

`STARTUP_FREQUENCY_TIMEOUT_MS` (20 s) is a new value chosen without knowing
P1120. Confirm it against the real P1120 during commissioning.

## 8. Telemetry (STATUS keys added)

| Key | Meaning |
| --- | --- |
| `sp_effective` | AUTO setpoint after range limiting, m/s |
| `sp_limited` | 1 when the requested setpoint was limited |
| `unlimited_hz` | Unrestricted command `f_ff + Δf_PI`, or `manual_hz` |
| `freq_min_hz`, `freq_max_hz` | Band of the current state |
| `pi_active` | Scheduled PI feedback active this cycle |
| `aw_tracking` | Back-calculation anti-windup active |
| `run_phase` | `STOPPED`, `STARTING_RUN_ACK`, `STARTING_RAMP`, `RUNNING`, `STOPPING` |

Existing keys still give the requested setpoint (`sp`), measured airspeed
(`pv`), feedforward (`ff_hz`), PI correction (`pi_hz`), limited command
(`applied_hz`), actual frequency (`actual_hz`), saturation (`cmd_saturated`)
and `aw_held`. The calibration panel shows all of them in words; the main
window names the start and stop phase in words.

## 9. Hardware validation still required

1. Read P1080, P1082, P1120, P1121. Confirm P1080 ≤ 10 Hz and that the start
   ramp to 10 Hz fits well inside 20 s.
2. MANUAL start: the V20 accelerates to 10 Hz, `run_phase` goes
   `STARTING_RUN_ACK` → `STARTING_RAMP` → `RUNNING`, no fault.
3. AUTO start: no jump in the command at RUNNING entry, smooth engagement.
4. STOP from RUNNING: V20 ramps through 0–10 Hz to 0 without a fault.
5. E-stop during STARTING and during RUNNING: existing behaviour.
6. Startup timeout: temporarily confirm with a V20 that cannot reach 10 Hz
   (for example P1120 long) that `FAULT_START_TIMEOUT` follows and nothing
   restarts.
7. Calibration run: points only 10–50 Hz, ramp-down ends at 10 Hz, then
   physical STOP.

## 10. Software verification

See the commit report. Host tests cover: start from 0, 5 Hz rejected, 10 and
30 Hz accepted, 55 Hz rejected or limited to 50 Hz, stop through the 0–10 Hz
band, startup timeout fault, E-stop during STARTING and RUNNING, bumpless
handover, upper and lower saturation, acceleration-ramp anti-windup, stale and
invalid V20 feedback, invalid Pitot values, MANUAL limits and calibration
points.
