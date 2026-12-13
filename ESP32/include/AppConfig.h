///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * AppConfig.h
 *
 * Operating limits, control-model parameters and commissioning configuration.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// Include guard

#pragma once

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "BoardConfig.h"

// Configuration defaults; classifications identify settings requiring
// validation.
#ifdef __has_include
#if __has_include("OtaLocalConfig.h")
#include "OtaLocalConfig.h"
#endif
#endif

///////////////////////////////////////////////////////////////////////////////
// Public definitions

// System-wide operating mode. Physical GPIO and DO assignments belong in
// MachinePins.h (included through BoardConfig.h), not in this file.

#ifndef SIMULATION_MODE
// [Fixed build flag] 0 uses hardware; 1 selects simulated operation for
// testing.

///////////////////////////////////////////////////////////////////////////////
// 01. GENERAL SYSTEM CONFIGURATION

#define SIMULATION_MODE 0
#endif

// Control clock and sensor phase timing; keep the period and frequency
// consistent. Task priorities and task allocation are defined elsewhere and are
// unchanged.

// [Hz, adjustable safety-critical] Control-loop rate; changing it changes
// sampling and requires controller and hardware timing validation.

///////////////////////////////////////////////////////////////////////////////
// 02. FREERTOS & CONTROL TASK TIMING

#define CONTROL_FREQUENCY_HZ 100

// [Hz, fixed derived] Control clock follows CONTROL_FREQUENCY_HZ; keep them
// synchronized.
#define CONTROL_CLOCK_HZ CONTROL_FREQUENCY_HZ

// [s, fixed derived] Controller sample interval; a higher clock rate reduces
// this interval.
#define CONTROL_CLOCK_PERIOD_S (1.0f / CONTROL_CLOCK_HZ)

// [us, fixed] Control deadline period; must agree with CONTROL_FREQUENCY_HZ.
#define CONTROL_PERIOD_US 10000u

// [us, fixed derived] Half-period clock phase; sensor and control are notified
// alternately.
#define SENSOR_PHASE_US 5000u

// [ms, safety-critical] Maximum wait for the control clock; increasing delays
// clock-failure detection.
#define CONTROL_CLOCK_TIMEOUT_MS 50

// [ticks, adjustable safety-critical] Consecutive missed 100 Hz clock ticks
// tolerated before latching CONTROL_OVERRUN. 0 is strict; 1 tolerates one
// isolated missed tick.
#ifndef CONTROL_CLOCK_MISSED_TICKS_ALLOWED
#define CONTROL_CLOCK_MISSED_TICKS_ALLOWED 1u
#endif

// [us, fixed] UART-owner execution budget. At or above this value latches
// the existing timing fault; the independent control deadline remains 10 ms.
#define V20_SERVICE_BUDGET_US 5000u

// [ms] Independent UART service cadence; the control algorithm remains 100 Hz.
#define MODBUS_TASK_PERIOD_MS 1u

// [ms, fixed] Existing latest-demand freshness bound, shared by owner and driver.
#define V20_MAX_REQUEST_AGE_MS 50u

// RTU framing, service cadence and drive verification. Match settings to the
// V20. Retained legacy timing constants are documented even where no source
// uses them.

// [Fixed] RTU slave ID; changing it targets a different drive address.

///////////////////////////////////////////////////////////////////////////////
// 03. SIEMENS V20 MODBUS COMMUNICATION

#define MODBUS_SLAVE_ADDRESS 1

// [bit/s, fixed] UART baud rate; a mismatch prevents communication with the
// V20.
#define MODBUS_BAUD 38400

// [Fixed] UART parity; must match the drive or frames will be rejected.
#define MODBUS_PARITY UART_PARITY_EVEN

// [Fixed] UART stop-bit format; must match the drive framing.
#define MODBUS_STOP_BITS UART_STOP_BITS_1

// [ms, safety-critical] Maximum status age; increasing permits older drive
// feedback.
#define MOTOR_STATUS_TIMEOUT_MS 600

// [us, fixed] RTU inter-frame silence; reducing risks frame-boundary
// violations.
#define MODBUS_SILENCE_US 1750u

#ifndef V20_STATUS_PERIOD_MS
// [ms, adjustable] Status polling interval; reducing increases bus traffic and
// feedback freshness.
#define V20_STATUS_PERIOD_MS 100
#endif

#ifndef V20_COMMAND_PERIOD_MS
// [ms, adjustable] Running command interval; reducing increases command
// traffic.
#define V20_COMMAND_PERIOD_MS 100
#endif

#ifndef V20_WRITE_MISS_TOLERANCE_US
// [us, diagnostic only] Lateness of a running process-data write, beyond
// V20_COMMAND_PERIOD_MS, before it counts in write_deadline_misses. Covers the
// 1 ms ModbusTask tick quantisation plus waiting for one in-flight frame; far
// below the V20 P2014 telegram watchdog (500 ms). Affects no decision: only
// the diagnostic counter. write_late_us/write_late_max_us still show every
// microsecond of lateness.
#define V20_WRITE_MISS_TOLERANCE_US 2000u
#endif

#ifndef V20_STOP_HEARTBEAT_MS
// [ms, safety-critical] Stopped command heartbeat interval; increasing reduces
// watchdog margin.
#define V20_STOP_HEARTBEAT_MS 150
#endif

#ifndef V20_EXPECTED_WATCHDOG_PARAMETER_MS
// [ms, safety-critical] Expected P2014[0] parameter value; this is not assumed
// to be holding register 40001.
#define V20_EXPECTED_WATCHDOG_PARAMETER_MS 500u
#endif

#ifndef V20_WATCHDOG_REGISTER_MAPPING_CONFIRMED
// [boolean, safety-critical] Set only after verifying holding register 40001
// maps to P2014[0].
#define V20_WATCHDOG_REGISTER_MAPPING_CONFIRMED 0
#endif

#if V20_WATCHDOG_REGISTER_MAPPING_CONFIRMED && !defined(V20_EXPECTED_WATCHDOG_REGISTER_VALUE)
#error "Define V20_EXPECTED_WATCHDOG_REGISTER_VALUE only after confirming register 40001 mapping"
#endif

#ifndef V20_EXPECTED_REFERENCE_CENTIHZ
// [0.01 Hz, fixed] Expected drive reference register value; mismatch fails
// verification (50 Hz required).
#define V20_EXPECTED_REFERENCE_CENTIHZ 5000
#endif

#ifndef V20_COMM_LOSS_TIMEOUT_MS
// [ms, safety-relevant, owner decision 2026-12-09] Time without any valid V20
// reply before a transport error (timeout, CRC, parity/framing, invalid frame)
// latches the run lock and 0202. Inside the window the error is tolerated:
// communication_ok stays 1, reads are retried and the next cyclic write
// re-sends the current absolute STW/HSW. Never applied to OFF1/fault-ACK
// writes or once a stop is requested; Modbus exceptions and register
// mismatches stay immediate. Must not exceed P2014
// (V20_EXPECTED_WATCHDOG_PARAMETER_MS). At equal values the V20 may raise its
// own F72 at about the same moment as the ESP32 latches (fan coasts down,
// F72 must then be cleared on the V20); the owner accepted this.
#define V20_COMM_LOSS_TIMEOUT_MS 500u
#endif

#ifndef V20_RESPONSE_TIMEOUT_MS
// [ms] Response deadline below the expected P2014=500 ms watchdog.
#define V20_RESPONSE_TIMEOUT_MS 80u
#endif

// Installed fan: Ruck EL 710 D4 02, article 146531.
// Earlier softstarter testing measured approximately 40 m/s at 50 Hz; this is
// not a guaranteed operating point. See section 07 for the preliminary model.
// No additional nameplate values are assumed here.

// [Hz, fixed] Reference for Modbus frequency scaling; must match the V20
// reference or demands scale incorrectly.

///////////////////////////////////////////////////////////////////////////////
// 04. MOTOR & FAN SPECIFICATIONS

#define V20_REFERENCE_HZ 50.0f

// MANUAL commands motor frequency directly through the V20. Its fifth-order
// SetpointCurve limits frequency derivatives independently of the automatic
// airspeed curve; it does not regulate measured airspeed.

// [Hz, safety-critical] Maximum manual frequency; raising it requires validated
// motor and fan operating limits.

///////////////////////////////////////////////////////////////////////////////
// 05. MANUAL FREQUENCY CONTROL

// State-dependent V20 frequency limits, used by MANUAL, AUTO and calibration
// alike (StateMachine_FrequencyLimits() is the single source). 0 Hz is the
// stopped command. Actual V20 frequencies between 0 Hz and
// FREQUENCY_MIN_RUNNING_HZ are passed only during the V20's own start and stop
// ramps (P1120/P1121); a RUNNING command is always within
// [FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ].
// [Hz, fixed] Stopped command.
#define FREQUENCY_STOP_HZ 0.0f
// [Hz, safety-critical] Lowest continuous running command. Owner requirement
// (2026-12-13); independent of, and not a replacement for, V20 P1080.
#define FREQUENCY_MIN_RUNNING_HZ 10.0f
// [Hz, safety-critical] Highest command; raising it requires validated motor
// and fan operating limits.
#define FREQUENCY_MAX_RUNNING_HZ 50.0f
// [Hz, adjustable] Command during STARTING once the V20 acknowledged RUN; the
// V20 ramps to it with its internal ramp (no software start ramp).
#define FREQUENCY_STARTUP_HZ FREQUENCY_MIN_RUNNING_HZ
// [Hz, adjustable] RUNNING is entered once the fresh actual V20 frequency is
// at least FREQUENCY_MIN_RUNNING_HZ minus this tolerance (V20 resolution and
// rounding).
#define STARTUP_FREQUENCY_TOLERANCE_HZ 0.2f
// [ms, safety-critical] Longest STARTING phase (RUN acknowledgement plus the
// V20 ramp to FREQUENCY_STARTUP_HZ); exceeding it raises FAULT_START_TIMEOUT.
// 20 s covers P1120 up to 100 s at P1082 = 50 Hz. Confirm against the real
// P1120 during commissioning.
#define STARTUP_FREQUENCY_TIMEOUT_MS 20000u

_Static_assert(FREQUENCY_STOP_HZ == 0.0f && FREQUENCY_MIN_RUNNING_HZ > FREQUENCY_STOP_HZ &&
                   FREQUENCY_MIN_RUNNING_HZ < FREQUENCY_MAX_RUNNING_HZ &&
                   FREQUENCY_STARTUP_HZ >= FREQUENCY_MIN_RUNNING_HZ &&
                   FREQUENCY_STARTUP_HZ <= FREQUENCY_MAX_RUNNING_HZ,
               "Inconsistent frequency limits");

// [Hz, safety-critical] Largest MANUAL request and validity bound of reported
// frequencies; the same value as FREQUENCY_MAX_RUNNING_HZ.
#define MANUAL_MAX_HZ FREQUENCY_MAX_RUNNING_HZ

// [s] Minimum duration of each manual quintic segment; derivative limits may
// extend it. Independent of AUTO and of the drive's P1120/P1121 ramps.
#define MANUAL_TRANSITION_TIME_S 5.0f

// [Hz/s, adjustable] Maximum first derivative of frequency; lowering slows
// manual transitions.
#define MANUAL_MAX_SLEW_HZ_PER_S 20.0f

// [Hz/s^2, adjustable] Maximum second derivative of frequency; lowering smooths
// changes in frequency slope.
#define MANUAL_MAX_ACCEL_HZ_PER_S2 12.0f

// [Hz/s^3, adjustable] Maximum third derivative of frequency; lowering further
// lengthens/smooths manual transitions.
#define MANUAL_MAX_JERK_HZ_PER_S3 25.0f

// Compile-time selection between the validated torque PI path and the frequency
// PI path. The user only changes CONTROL_TYPE between the two values below;
// runtime mode selection remains separate and is not affected by this choice.

///////////////////////////////////////////////////////////////////////////////
// 06. AUTOMATIC CONTROLLER SELECTION

#define CONTROL_TORQUE_PI 0
#define CONTROL_FREQUENCY_PI 1

#ifndef CONTROL_TYPE
#define CONTROL_TYPE CONTROL_FREQUENCY_PI
#endif

#if CONTROL_TYPE != CONTROL_TORQUE_PI && CONTROL_TYPE != CONTROL_FREQUENCY_PI
#error "Invalid automatic controller type"
#endif

// AUTO shapes an airspeed setpoint in m/s with a fifth-order SetpointCurve,
// then uses the torque PID and inverse motor model to determine V20 Hz. These
// derivative limits apply to airspeed, not to the manual frequency trajectory.

// [Compile-time] Select the feedback action used by AUTO torque control.
// NONE keeps model-based acceleration and fan-load feedforward, but disables
// proportional/integral/derivative feedback. MANUAL Hz mode is unaffected.
// This selection NEVER overrides motor-model or safety commissioning gates.

///////////////////////////////////////////////////////////////////////////////
// 07. AUTOMATIC AIRSPEED TORQUE PID

#define CONTROLLER_NONE 0
#define CONTROLLER_P 1
#define CONTROLLER_PI 2
#define CONTROLLER_PID 3
#ifndef CONTROLLER_SETTING
#define CONTROLLER_SETTING CONTROLLER_PI
#endif
#if CONTROLLER_SETTING != CONTROLLER_NONE && CONTROLLER_SETTING != CONTROLLER_P &&                 \
    CONTROLLER_SETTING != CONTROLLER_PI && CONTROLLER_SETTING != CONTROLLER_PID
#error                                                                                             \
    "Invalid CONTROLLER_SETTING: use CONTROLLER_NONE, CONTROLLER_P, CONTROLLER_PI or CONTROLLER_PID"
#endif

// Gain-scheduled frequency PI (CONTROL_FREQUENCY_PI). The local FOPDT models
// (K, tau, L) and the SIMC design parameter lambda are NOT build constants:
// they are identified offline from a fan calibration, approved on the HMI,
// uploaded with CAL_* commands and stored in NVS by FanCalibration.c. The
// ESP32 validates them against the limits below and calculates the PI gains
// itself (FrequencyModel.c). The former single-model build flags
// FREQUENCY_MODEL_GAIN_MPS_PER_HZ/TAU_S/DELAY_S/LAMBDA_S/VALIDATED/COMMISSIONED
// were removed: a fixed-gain fallback is not validated (GAIN-SCHEDULING.md).

// [boolean, safety-critical] 0 (default): AUTO frequency control runs only a
// stored configuration that is marked COMMISSIONED (CAL_COMMISSION). 1: a
// validated but not yet commissioned stored configuration may also run, for
// the supervised commissioning tests only. Never enables an unvalidated
// configuration, never bypasses physical START or any safety interlock.
#ifndef FREQUENCY_SCHEDULE_COMMISSIONING_BUILD
#define FREQUENCY_SCHEDULE_COMMISSIONING_BUILD 0
#endif
#if FREQUENCY_SCHEDULE_COMMISSIONING_BUILD != 0 && FREQUENCY_SCHEDULE_COMMISSIONING_BUILD != 1
#error FREQUENCY_SCHEDULE_COMMISSIONING_BUILD must be zero or one
#endif

// Plausibility and identification-quality limits applied by the ESP32 to every
// uploaded local model. A model outside these limits rejects the WHOLE upload
// (the active configuration is kept). [adjustable; changing them changes which
// identified models are accepted, re-validate the HMI limits in
// HMI/backend/fan_dynamics.py, which must stay equal; a host test checks this]

// [count, adjustable] Minimum number of contiguous identified operating points.
#define SCHEDULE_MIN_MODELS 2u
// [ms, adjustable] Range of the SIMC closed-loop time constant lambda.
#define SCHEDULE_MIN_LAMBDA_MS 100u
#define SCHEDULE_MAX_LAMBDA_MS 60000u
// [1e-6 (m/s)/Hz, adjustable] Range of the local static gain K.
#define SCHEDULE_MIN_GAIN_UMPS_PER_HZ 50000u
#define SCHEDULE_MAX_GAIN_UMPS_PER_HZ 10000000u
// [ms, adjustable] Range of the local time constant tau and dead time L.
#define SCHEDULE_MIN_TAU_MS 50u
#define SCHEDULE_MAX_TAU_MS 60000u
#define SCHEDULE_MAX_DELAY_MS 10000u
// [permille, adjustable] Minimum coefficient of determination R^2 of the fit.
#define SCHEDULE_MIN_FIT_R2_PERMILLE 800u
// [permille, adjustable] Largest relative uncertainty of K and tau.
#define SCHEDULE_MAX_UNCERTAINTY_PERMILLE 250u
// [permille of (lambda + L), adjustable] Largest dead-time uncertainty.
#define SCHEDULE_MAX_DELAY_UNCERTAINTY_PERMILLE 250u

// SIMC tuning of every scheduled operating point (FrequencyModel_Design):
// Kp_base = tau / (K (lambda + L)), Ti_base = min(tau, 4 (lambda + L)),
// Kp = KP_SCALE Kp_base, Ki = KI_SCALE Kp_base / Ti_base. Values of the
// tested Simulink configuration (Windtunnel_parameters.m); PROVISIONAL until
// validated on the tunnel. Changing any of them changes the gains of a
// stored schedule: re-run the commissioning tests (GAIN-SCHEDULING.md 11).
// [s, adjustable] SIMC closed-loop time constant lambda. A stored schedule
// must carry exactly this value (FREQUENCY_SCHEDULE_TUNING_MISMATCH otherwise),
// so lambda stays bound to the schedule CRC and its commissioning.
#define FREQUENCY_MODEL_LAMBDA_S 2.0f
#define FREQUENCY_MODEL_LAMBDA_MS 2000u
// [-, adjustable] Proportional and integral gain scaling, applied once.
#define FREQUENCY_MODEL_KP_SCALE 1.0f
#define FREQUENCY_MODEL_KI_SCALE 1.5f
_Static_assert(FREQUENCY_MODEL_LAMBDA_MS == (unsigned)(FREQUENCY_MODEL_LAMBDA_S * 1000.0f),
               "lambda in s and ms must agree");
_Static_assert(FREQUENCY_MODEL_LAMBDA_MS >= SCHEDULE_MIN_LAMBDA_MS &&
                   FREQUENCY_MODEL_LAMBDA_MS <= SCHEDULE_MAX_LAMBDA_MS,
               "lambda outside the schedule plausibility limits");
_Static_assert(FREQUENCY_MODEL_KP_SCALE > 0.0f && FREQUENCY_MODEL_KI_SCALE > 0.0f,
               "gain scales must be positive");

// [s, adjustable] Tracking time constant Tt_aw of the tracking anti-windup
// (Simulink Tt_aw); Kt = 1/Tt. The integrator input is
// Ki e + Kt ((f_actual - f_ff) - f_PI), discretised with Tustin
// (FrequencyModel_Step).
#define AUTO_TRACKING_TIME_S 1.0f

// [ms, adjustable] Oldest actual V20 frequency used as tracking signal. The
// V20 status is polled every 100 ms; older or invalid feedback switches the
// tracking signal to the limited command (saturation-only anti-windup). The
// existing MOTOR_STATUS_TIMEOUT_MS communication fault is unaffected.
#define AUTO_TRACKING_FEEDBACK_MAX_AGE_MS 250u
_Static_assert(AUTO_TRACKING_FEEDBACK_MAX_AGE_MS <= MOTOR_STATUS_TIMEOUT_MS,
               "tracking feedback must be at least as fresh as the communication timeout");

// [m/s, safety-critical] Maximum requested airspeed; raising it requires
// validated tunnel operating limits.
#define MAX_SETPOINT 40.0f

// [s, adjustable] Requested minimum airspeed transition duration; derivative
// limits may extend it.
#define SETPOINT_TRANSITION_TIME_S 5.0f

// [m/s^2, adjustable] Maximum airspeed slope (dv/dt); lowering slows automatic
// setpoint changes.
#define SETPOINT_MAX_ACCELERATION_MPS2 2.0f

// [m/s^3, adjustable] Maximum airspeed second derivative; lowering smooths
// changes in airspeed slope.
#define SETPOINT_MAX_JERK_MPS3 2.0f

// One-mass torque PID. Physical inverse-model actuation must remain disabled
// until inertia, motor rating, slip model and V20 response are verified.

// [m/s, measured reference] Approximately 40 m/s in earlier softstarter
// testing; not guaranteed at 50 Hz. Sets model gain.

///////////////////////////////////////////////////////////////////////////////
// 07. TORQUE PID & FAN/MOTOR MODEL

#define NOMINAL_AIRSPEED_MPS (40.0f)

// 07A. THEORETICAL ONE-MASS CONTROLLER DESIGN (NOT V20 GAINS)
// Verified rotating inertias for RUCK EL 710 D4 02, article 146531.
// Manufacturer: RUCK technical support (Thomas Haag), e-mail
// "Technical Inquiry - Moment of Inertia" supplied on 2026-11-01.
// Motor rotating inertia = 0.0182 kg*m^2; fan impeller = 0.3530 kg*m^2.
// Directly coupled: J_total = 0.3712 kg*m^2.
// MOTOR_VARIANT_CONFIRMED refers ONLY to these manufacturer-supplied
// inertias. The nominal motor electrical/mechanical rating, fan load,
// V20 response and slip model remain UNVERIFIED.
#define MOTOR_VARIANT_CONFIRMED (1)
#define J_MOTOR_KGM2 (0.0182f)
#define J_FAN_KGM2 (0.3530f)
#define J_TOTAL_KGM2 (J_MOTOR_KGM2 + J_FAN_KGM2)
// Additive airspeed output disturbance specification.
#define DISTURBANCE_FREQUENCY_HZ (0.02f)
#define DISTURBANCE_AMPLITUDE_MPS (5.0f)
#define ALLOWABLE_ERROR_MPS (0.5f)
// Nominal speed for local angular-to-airspeed conversion.
#define DESIGN_NOMINAL_RPM (1450.0f)
// Local induction-motor torque/slip approximation, SIMULATION ONLY.
// Nameplate: four poles, 50 Hz, 1450 rpm, 4000 W shaft output.
// Slip slope is a SECANT estimate, not the identified local motor slope.
// Do not treat nameplate-derived values as validated V20 characteristics.
#define MOTOR_MODEL_POLE_PAIRS (2.0f)
#define MOTOR_MODEL_RATED_FREQUENCY_HZ (50.0f)
#define MOTOR_MODEL_RATED_POWER_W (4000.0f)
#define MOTOR_MODEL_RATED_RPM (1450.0f)
// [Nm/(rad/s)] Calculated from the rated slip and rated shaft torque.
#define MOTOR_MODEL_SLIP_GAIN_NM_PER_RAD_S                                                         \
    ((MOTOR_MODEL_RATED_POWER_W / (2.0f * 3.14159265359f * MOTOR_MODEL_RATED_RPM / 60.0f)) /       \
     ((2.0f * 3.14159265359f * MOTOR_MODEL_RATED_FREQUENCY_HZ / MOTOR_MODEL_POLE_PAIRS) -          \
      (2.0f * 3.14159265359f * MOTOR_MODEL_RATED_RPM / 60.0f)))
// [Nm] Simplified fan load T_load = Kload*omega*abs(omega).
// Derived only from rated motor torque and speed; operating-point assumption.
#define MOTOR_MODEL_FAN_LOAD_NM_PER_RAD_S2                                                         \
    ((MOTOR_MODEL_RATED_POWER_W / (2.0f * 3.14159265359f * MOTOR_MODEL_RATED_RPM / 60.0f)) /       \
     ((2.0f * 3.14159265359f * MOTOR_MODEL_RATED_RPM / 60.0f) *                                    \
      (2.0f * 3.14159265359f * MOTOR_MODEL_RATED_RPM / 60.0f)))
// Physical AUTO gate. Keep 0 until motor/V20 are experimentally validated.
#ifndef MOTOR_MODEL_TORQUE_TO_V20_ENABLED
#define MOTOR_MODEL_TORQUE_TO_V20_ENABLED (0)
#endif

#define DESIGN_MIN_PHASE_MARGIN_DEG (45.0f)

// Pressure conversion, averaging and zero calibration for the upstream pitot.
// Pressure range must match the installed sensor; filtering adds measurement
// lag.

// [Hz, fixed legacy] Nominal sensor reporting rate used to derive
// SENSOR_PERIOD_MS; acquisition uses the control clock.

///////////////////////////////////////////////////////////////////////////////
// 08. PITOT SENSOR

#define SENSOR_FREQUENCY_HZ 20

// [ms, fixed derived legacy] Nominal reporting period; currently unused by
// production sources.
#define SENSOR_PERIOD_MS (1000 / SENSOR_FREQUENCY_HZ)

// [samples, adjustable] Raw samples per averaging window; increasing reduces
// noise and slows measurement updates.
#define PITOT_AVERAGE_SAMPLES 5

// [ms, safety-critical] Maximum pitot sample age; increasing allows older
// airspeed feedback.
#define SENSOR_TIMEOUT_MS 150

// [7-bit I2C address, fixed] Upstream pitot device address; changing selects a
// different device.
#define PITOT_ADDRESS 0x28

// [kg/m^3, preliminary engineering assumption] Density for pressure-to-speed
// conversion; higher density gives lower calculated speed.
#define AIR_DENSITY 1.225f

// [Pa, fixed] Sensor lower pressure endpoint; changing alters calibrated
// pressure conversion.
#define PITOT_MIN_PA (-6894.757f)

// [Pa, fixed] Sensor upper pressure endpoint; changing alters calibrated
// pressure conversion.
#define PITOT_MAX_PA 6894.757f

// [samples, adjustable] Samples accumulated for zero calibration; increasing
// extends calibration averaging time.
#define PITOT_ZERO_SAMPLES 200

// [Hz, adjustable] Default first-order low-pass cutoff on the differential
// pressure; increasing responds faster but passes more noise. 1.59 Hz is a
// 0.1 s time constant, the windspeed filter of the tested Simulink model
// (tau_wind_filter); small-signal, a first-order filter on pressure gives the
// same time constant on airspeed. Discretised with Tustin on the real sample
// interval (PressureSensors.c). Must equal the HMI filter_cutoff_hz.
#define PITOT_FILTER_HZ 1.59f

// [Pa, adjustable] Near-zero pressure deadband; increasing suppresses more
// small pressure readings.
#define PITOT_DEADBAND_PA 5.0f

// Optional ABP2 sensors behind TCA9548A multiplexers. Enabling requires the
// ordered sensor range/output calibration and a non-conflicting I2C address.

#ifndef PRESSURE_TAPS_ENABLED
// [Fixed feature flag] 0 disables tap acquisition; 1 enables it after
// address/calibration validation.

///////////////////////////////////////////////////////////////////////////////
// 09. PRESSURE TAP SENSORS

#define PRESSURE_TAPS_ENABLED 0
#endif

// [ms, adjustable] Maximum pressure-tap data age; increasing tolerates older
// tap readings.
#define TAP_TIMEOUT_MS 2000

// [7-bit I2C address, fixed] First multiplexer address; must match wiring and
// differ from MUX_1_ADDRESS.
#define MUX_0_ADDRESS 0x70

// [7-bit I2C address, fixed] Second multiplexer address; must match wiring and
// differ from MUX_0_ADDRESS.
#define MUX_1_ADDRESS 0x71

#ifndef ABP2_ADDRESS
// [7-bit I2C address, fixed] Tap sensor address; enabling taps requires an
// address distinct from the upstream pitot.
#define ABP2_ADDRESS 0x28
#endif

// Shared bus speed, transaction timeout and onboard device addresses.
// Physical SDA/SCL pin assignments remain in MachinePins.h.

// [Hz, adjustable] Shared bus uses Standard-mode by default; Fast-mode requires
// validating rise times with the installed devices and wiring.

///////////////////////////////////////////////////////////////////////////////
// 10. I2C COMMUNICATION

#ifndef SENSOR_I2C_HZ
#define SENSOR_I2C_HZ 100000
#endif
#if SENSOR_I2C_HZ != 100000 && SENSOR_I2C_HZ != 400000
#error SENSOR_I2C_HZ must be 100000 or 400000
#endif

// Sensors never wait for ownership and hold the bus for at most this budget
// (plus one FreeRTOS tick of IDF timeout granularity). DO retains 10 ms.
#define I2C_SENSOR_TIMEOUT_MS 2

// [ms, adjustable] Bus transaction timeout; increasing can block longer on an
// unresponsive device.
#define I2C_TIMEOUT_MS 10

// [ms, safety-critical] An output ACK older than this is unhealthy.
#define OUTPUT_ACK_TIMEOUT_MS 100u

// [0/1, safety-critical] Output acknowledgement interlock (fault 0303,
// DIGITAL_OUTPUT_UNHEALTHY). DISABLED by owner decision 2026-12-09: shared-I2C
// interference (NACK/bus busy while RUNNING) caused nuisance trips.
// With 0, a failed or unacknowledged DO write no longer marks the safety
// snapshot unhealthy, so it does not trip FAULT, block READY/START or stop
// the V20. RISK: software no longer detects a failed DO expander; it may
// believe DO1 is off while relay 11K3 still enables the V20, and only the
// hardware E-stop chain protects then. Unchanged with 0: every DO write and
// the immediate DO1 de-energise, the first-initialization requirement, and
// all output diagnostics (write errors, ACK fields, OUTPUT_ACK_MISSING).
// Set to 1 to restore the interlock.
#ifndef OUTPUT_ACK_INTERLOCK_ENABLED
#define OUTPUT_ACK_INTERLOCK_ENABLED 0
#endif

// [ms, safety-critical] Re-acknowledge unchanged output images before the
// 100 ms unhealthy threshold to leave room for task and I2C response latency.
#define OUTPUT_ACK_HEARTBEAT_MS 60u

// [ms, safety-critical] Longest wait for the output writer mutex. One holder
// needs at most one bus acquisition plus one transaction (2 x I2C_TIMEOUT_MS).
// On timeout the write reports failure (outputs_ok false, existing output
// failure path); a DO1 de-energise image is still written on the I2C bus.
#define OUTPUT_WRITER_LOCK_TIMEOUT_MS (2u * I2C_TIMEOUT_MS)

// [7-bit I2C address, fixed] Output expander address; changing selects a
// different bus device.
#define BOARD_DO_I2C_ADDRESS 0x20

// [7-bit I2C address, fixed] RTC device address; changing must match the
// installed hardware.
#define BOARD_RTC_I2C_ADDRESS 0x51

// Safety-critical commissioning values: -1 means unknown/unverified, 0 means
// active low, and 1 means active high. Physically measure each input before
// setting its level. Commissioning flags are grouped in section 13.

#ifndef SAFETY_RELAY_OK_ACTIVE_LEVEL
// [Logic level, safety-critical] Provisional observed active-low healthy safety
// feedback.

///////////////////////////////////////////////////////////////////////////////
// 11. PHYSICAL INPUT POLARITIES

#define SAFETY_RELAY_OK_ACTIVE_LEVEL 0
#endif

#ifndef ESTOP_PRESSED_ACTIVE_LEVEL
// [Logic level, safety-critical] NC E-stop signal loss indicates pressed (GPIO
// high).
#define ESTOP_PRESSED_ACTIVE_LEVEL 1
#endif

#ifndef STOP_BUTTON_OK_ACTIVE_LEVEL
// [Logic level, safety-critical] Provisional observed active-low healthy stop
// circuit.
#define STOP_BUTTON_OK_ACTIVE_LEVEL 0
#endif

#ifndef START_BUTTON_ACTIVE_LEVEL
// [Logic level, safety-critical] Provisional observed active-low physical
// START.
#define START_BUTTON_ACTIVE_LEVEL 0
#endif

#ifndef RESET_BUTTON_ACTIVE_LEVEL
// [Logic level, safety-critical] Provisional observed active-low physical
// RESET.
#define RESET_BUTTON_ACTIVE_LEVEL 0
#endif

#ifndef VFD_FAULT_DI_ACTIVE_LEVEL
// [Logic level, safety-critical] Level indicating optional drive fault; verify
// before enabling the fitted flag.
#define VFD_FAULT_DI_ACTIVE_LEVEL (-1)
#endif

#ifndef CONTACTOR_OK_ACTIVE_LEVEL
// [Logic level, safety-critical] Level indicating optional contactor feedback
// is healthy; verify before enabling its fitted flag.
#define CONTACTOR_OK_ACTIVE_LEVEL (-1)
#endif

// Operational VFD-enable relay output polarity; physical DO bit is in
// MachinePins.h. Software GPIO control is not a certified emergency-stop
// function.

#ifndef BOARD_DO_ACTIVE_LEVEL
// [Logic level, hardware-specific] The board's DO indicators and stack lights
// were observed on with an expander image of 0x00; keep its outputs inactive at
// logic high.

///////////////////////////////////////////////////////////////////////////////
// 12. OUTPUT CONFIGURATION

#define BOARD_DO_ACTIVE_LEVEL 0
#endif

#ifndef VFD_ENABLE_ACTIVE_LEVEL
// [Logic level, safety-critical] Expander level that activates the DO1/11K3
// relay. Defaults to the board output polarity; inhibited until commissioning.
#define VFD_ENABLE_ACTIVE_LEVEL BOARD_DO_ACTIVE_LEVEL
#endif

// A commissioning flag of 0 means NOT commissioned. Never enable these flags
// automatically. Verify real relay/input polarity, OFF2 hardware path and V20
// settings with the motor unable to start unexpectedly. Physical active levels
// must be measured (section 11); software does not replace a certified E-stop.

#ifndef SAFETY_IO_COMMISSIONED
// Bench release requested by operator, motor disconnected (2026-11-08).
// Physical installation validation remains outstanding.
// [Safety-critical flag] 0 inhibits uncommissioned I/O and blocks READY; 1
// permits operation only after physical safety I/O verification.

///////////////////////////////////////////////////////////////////////////////
// 13. SAFETY & COMMISSIONING

#define SAFETY_IO_COMMISSIONED 1
#endif

#ifndef V20_RUN_COMMISSIONED
// [Safety-critical flag] 0 suppresses V20 control writes and blocks READY; 1
// permits the non-running OFF1 heartbeat, while RUN still requires
// commissioning and physical START.
#define V20_RUN_COMMISSIONED 1
#endif

/* Additional permission only: never enables RUN or changes drive parameters.
 * Enable solely after verifying STW7 fault acknowledgment on the installed V20. */
#ifndef V20_FAULT_ACK_VERIFIED
#define V20_FAULT_ACK_VERIFIED 1
#endif
#if V20_FAULT_ACK_VERIFIED != 0 && V20_FAULT_ACK_VERIFIED != 1
#error V20_FAULT_ACK_VERIFIED must be zero or one
#endif
#define V20_START_TIMEOUT_MS 5000u
#define V20_PREPARE_TIMEOUT_MS 5000u
#define V20_STOP_MAX_ATTEMPTS 3u
/* RTU has no transaction ID. Commission the maximum slave/bridge latency
 * against this quarantine; responses outside that bound cannot be correlated. */
#define V20_LATE_REPLY_QUARANTINE_MS (2u * V20_RESPONSE_TIMEOUT_MS)

#ifndef VFD_FAULT_DI_FITTED
// [Safety-critical feature flag] 0 omits optional fault input; 1 uses it and
// requires a verified polarity.
#define VFD_FAULT_DI_FITTED 0
#endif

#ifndef CONTACTOR_FEEDBACK_FITTED
// [Safety-critical feature flag] 0 omits optional feedback; 1 uses independent
// contactor feedback with verified polarity.
#define CONTACTOR_FEEDBACK_FITTED 0
#endif

// [ms, safety-critical] Maximum input snapshot age; increasing delays
// stale-input fault detection.
#define INPUT_TIMEOUT_MS 100u

// [ms, adjustable] Required stable button time; increasing rejects longer
// glitches but delays button response.
#define BUTTON_DEBOUNCE_MS 30u

// [ms, safety-critical] Allowed feedback recovery window after reset;
// increasing waits longer before failure.
#define RESET_FEEDBACK_WINDOW_MS 5000u

// [ms, safety-critical] Initialization timeout; increasing allows a longer
// startup before faulting.
#define INIT_TIMEOUT_MS 15000u

// [ms, safety-critical] Maximum normal-stop wait; increasing delays
// stop-timeout faulting.
#define NORMAL_STOP_TIMEOUT_MS 30000u

// [Hz, safety-critical] Frequency threshold for confirmed stop; increasing
// accepts more residual rotation.
#define STOP_CONFIRM_HZ 0.1f

// [Hz, adjustable] Largest |actual frequency| at which fan calibration treats
// the drive as stopped; independent of STOP_CONFIRM_HZ.
#define CALIBRATION_STOPPED_HZ 0.2f

#ifndef TASK_CPU_DIAGNOSTICS_ENABLED
// [bool, adjustable] Print one TASK_CPU line per task with the 5 s LIVE
// report (CPU share per core, priority, stack). Diagnostic only; set 0 to
// silence once the core-1 scheduling investigation is closed.
#define TASK_CPU_DIAGNOSTICS_ENABLED 1
#endif

// HMI transport, telemetry and heartbeat policy. Remote START is prohibited;
// starting requires the physical button. The prohibition check is in
// section 18.

// [TCP port, fixed] HMI listening port; changing requires matching Raspberry Pi
// configuration.

///////////////////////////////////////////////////////////////////////////////
// 14. RASPBERRY PI COMMUNICATION

#define PI_TCP_PORT 5000

// [ms, safety-critical] Pi heartbeat freshness limit; increasing delays
// communication-loss detection.
#define COMMAND_TIMEOUT_MS 2000

// [ms, adjustable] Telemetry transmission interval; lowering sends updates more
// frequently.
#define TELEMETRY_PERIOD_MS 20

#ifndef PI_HEARTBEAT_REQUIRED
// [Safety-critical flag] 1 requires a fresh Pi heartbeat; 0 removes that
// communication permissive.
#define PI_HEARTBEAT_REQUIRED 1
#endif

#ifndef ALLOW_REMOTE_START
// [Safety-critical fixed flag] Must remain 0; any nonzero override is rejected
// at compile time.
#define ALLOW_REMOTE_START 0
#endif

// Addressing for the wired HMI link; match static settings to the local
// network.

#ifndef ETH_STATIC_IP_ENABLED
// [Network configuration] The isolated Raspberry Pi Ethernet link uses static
// addressing.

///////////////////////////////////////////////////////////////////////////////
// 15. ETHERNET CONFIGURATION

#define ETH_STATIC_IP_ENABLED 1
#endif

#ifndef ETH_STATIC_IP
// [IPv4 address] ESP32 address on the isolated Raspberry Pi Ethernet link.
#define ETH_STATIC_IP "192.168.50.2"
#endif

#ifndef ETH_STATIC_MASK
// [IPv4 mask] Subnet for the isolated Raspberry Pi Ethernet link.
#define ETH_STATIC_MASK "255.255.255.0"
#endif

#ifndef ETH_STATIC_GATEWAY
// [IPv4 address] No gateway is needed on the isolated Raspberry Pi Ethernet
// link.
#define ETH_STATIC_GATEWAY "0.0.0.0"
#endif

// External lamps use proposed wiring and remain disabled until verified.
// External indicator assignments are descriptive only; status remains on
// onboard RGB.

#ifndef EXTERNAL_STATUS_LEDS_ENABLED
// [Commissioning feature flag] 0 disables external lamps; set 1 only after
// physically verifying proposed wiring.

///////////////////////////////////////////////////////////////////////////////
// 16. STATUS LED CONFIGURATION

#define EXTERNAL_STATUS_LEDS_ENABLED 0
#endif

#ifndef STATUS_LED_ACTIVE_LEVEL
// [Logic level, fixed after verification] 1 energizes lamps with high outputs;
// 0 inverts lamp polarity.
#define STATUS_LED_ACTIVE_LEVEL 1
#endif

// [ms, adjustable] Full status blink cycle; increasing slows blinking.
#define STATUS_LED_BLINK_PERIOD_MS 1000u

// [ms, adjustable] Indicator refresh interval; increasing delays visible status
// changes.
#define STATUS_LED_UPDATE_PERIOD_MS 100u

// [ms, adjustable] Onboard RGB transmission wait; increasing allows longer
// blocking on transmission.
#define STATUS_RGB_TX_TIMEOUT_MS 25u

/* Bench diagnostics only: 0 normal, 1 task delay only, 2 telemetry without RMT.
 * These switches never grant output or motor permissions. */
#ifndef HEARTBEAT_DIAGNOSTIC_MODE
#define HEARTBEAT_DIAGNOSTIC_MODE 0
#endif
#if HEARTBEAT_DIAGNOSTIC_MODE < 0 || HEARTBEAT_DIAGNOSTIC_MODE > 2
#error "Invalid Heartbeat diagnostic mode"
#endif
#ifndef HEARTBEAT_DIAGNOSTICS
#define HEARTBEAT_DIAGNOSTICS 0
#endif
#ifndef HEARTBEAT_STACK_BYTES
#define HEARTBEAT_STACK_BYTES 3072u
#endif

// OtaLocalConfig.h is optionally included BEFORE all defaults to preserve
// existing override ordering; keep secrets outside Git. OTA requires two
// verified physical maintenance/isolation inputs plus independent commissioned
// feedback. The GPIO defaults below are retained unassigned sentinels, not pin
// assignments. Keep physical assignments in MachinePins.h; never derive these
// inputs in software.

#ifndef OTA_MAINTENANCE_ENABLED
// [Safety-critical commissioning flag] 0 disables OTA; 1 permits maintenance
// OTA only after all physical prerequisites are verified.

///////////////////////////////////////////////////////////////////////////////
// 17. OTA FIRMWARE UPDATES

#define OTA_MAINTENANCE_ENABLED 0
#endif

#ifndef OTA_MAINTENANCE_GPIO
// [GPIO sentinel, safety-critical] -1 means unassigned; a verified physical
// input is required to enable OTA.
#define OTA_MAINTENANCE_GPIO (-1)
#endif

#ifndef OTA_MAINTENANCE_ACTIVE_LEVEL
// [Logic level, safety-critical] -1 is unverified; measured 0/1 selects the
// maintenance input's active polarity.
#define OTA_MAINTENANCE_ACTIVE_LEVEL (-1)
#endif

#ifndef OTA_MOTOR_ISOLATED_GPIO
// [GPIO sentinel, safety-critical] -1 means unassigned; OTA requires a distinct
// verified motor-isolation input.
#define OTA_MOTOR_ISOLATED_GPIO (-1)
#endif

#ifndef OTA_MOTOR_ISOLATED_ACTIVE_LEVEL
// [Logic level, safety-critical] -1 is unverified; measured 0/1 selects the
// isolation input's active polarity.
#define OTA_MOTOR_ISOLATED_ACTIVE_LEVEL (-1)
#endif

#ifndef OTA_SHARED_SECRET
// [Secret bytes, safety-critical] Empty disables usable authentication;
// provision at least 32 bytes outside Git to authorize OTA.
#define OTA_SHARED_SECRET ""
#endif

///////////////////////////////////////////////////////////////////////////////
// 18. PARAMETER VALIDATION

// Existing address, commissioning, remote-start and OTA checks are preserved.
// All defaults precede validation; invalid enabled configurations fail to
// build.

#if MUX_0_ADDRESS == MUX_1_ADDRESS || MUX_0_ADDRESS < 0x70 || MUX_0_ADDRESS > 0x77 ||              \
    MUX_1_ADDRESS < 0x70 || MUX_1_ADDRESS > 0x77
#error Invalid or duplicate TCA9548A addresses
#endif

#if PRESSURE_TAPS_ENABLED
#if ABP2_ADDRESS == PITOT_ADDRESS
#error ABP2 address conflicts with upstream pitot; order a distinct I2C address or revise PCB topology
#endif
#ifndef ABP2_MIN_PA
#error Specify ABP2_MIN_PA, ABP2_MAX_PA, ABP2_OUTPUT_MIN and ABP2_OUTPUT_MAX from ordered part
#endif
#endif

#if defined(ALLOW_REMOTE_START) && ALLOW_REMOTE_START
#error Remote START is prohibited; use the physical button
#endif

#if SAFETY_IO_COMMISSIONED &&                                                                      \
    (SAFETY_RELAY_OK_ACTIVE_LEVEL < 0 || ESTOP_PRESSED_ACTIVE_LEVEL < 0 ||                         \
     STOP_BUTTON_OK_ACTIVE_LEVEL < 0 || START_BUTTON_ACTIVE_LEVEL < 0 ||                           \
     RESET_BUTTON_ACTIVE_LEVEL < 0 || VFD_ENABLE_DO_BIT < 0 || VFD_ENABLE_DO_BIT > 7 ||            \
     VFD_ENABLE_ACTIVE_LEVEL < 0)
#error Commission all input levels and the non-safety VFD-enable relay before enabling hardware
#endif

#if SAFETY_IO_COMMISSIONED &&                                                                      \
    (SAFETY_RELAY_OK_ACTIVE_LEVEL > 1 || ESTOP_PRESSED_ACTIVE_LEVEL > 1 ||                         \
     STOP_BUTTON_OK_ACTIVE_LEVEL > 1 || START_BUTTON_ACTIVE_LEVEL > 1 ||                           \
     RESET_BUTTON_ACTIVE_LEVEL > 1 || VFD_ENABLE_ACTIVE_LEVEL > 1)
#error Active levels must be zero or one
#endif

#if VFD_FAULT_DI_FITTED && (VFD_FAULT_DI_ACTIVE_LEVEL < 0 || VFD_FAULT_DI_ACTIVE_LEVEL > 1)
#error Commission the optional VFD fault polarity before fitting it
#endif

#if CONTACTOR_FEEDBACK_FITTED && (CONTACTOR_OK_ACTIVE_LEVEL < 0 || CONTACTOR_OK_ACTIVE_LEVEL > 1)
#error Commission the optional contactor feedback polarity before fitting it
#endif

#if OTA_MAINTENANCE_ENABLED &&                                                                     \
    (OTA_MAINTENANCE_GPIO < 0 || OTA_MOTOR_ISOLATED_GPIO < 0 ||                                    \
     OTA_MAINTENANCE_ACTIVE_LEVEL < 0 || OTA_MOTOR_ISOLATED_ACTIVE_LEVEL < 0)
#error OTA requires two wired physical inputs
#endif

#if OTA_MAINTENANCE_ENABLED
_Static_assert(sizeof(OTA_SHARED_SECRET) >= 33, "OTA secret must contain at least 32 bytes");
#endif

#if OTA_MAINTENANCE_ENABLED
#if !CONTACTOR_FEEDBACK_FITTED || !SAFETY_IO_COMMISSIONED
#error OTA requires commissioned independent contactor and safety feedback
#endif
#if OTA_MAINTENANCE_GPIO == OTA_MOTOR_ISOLATED_GPIO || OTA_MAINTENANCE_ACTIVE_LEVEL > 1 ||         \
    OTA_MOTOR_ISOLATED_ACTIVE_LEVEL > 1
#error OTA requires distinct physical inputs and binary polarities
#endif
#endif
