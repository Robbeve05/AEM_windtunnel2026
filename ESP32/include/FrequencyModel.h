///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * FrequencyModel.h
 *
 * Wind-tunnel specific frequency control: calibrated feedforward, gain
 * schedule (local FOPDT models with SIMC PI design), bumpless scheduling of
 * the generic PidController and actuator decisions. All frequencies in Hz,
 * airspeeds in m/s, Kp in Hz/(m/s), Ki in Hz/m, Ti in s.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// Include guard

#pragma once

///////////////////////////////////////////////////////////////////////////////
// System includes

#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "FanCalibration.h"
#include "PidController.h"

///////////////////////////////////////////////////////////////////////////////
// Public enumerations

typedef enum
{
    FREQUENCY_SCHEDULE_OK = 0,
    FREQUENCY_SCHEDULE_NO_CALIBRATION, /* No validated static characteristic. */
    FREQUENCY_SCHEDULE_NO_MODELS,      /* Static characteristic only (format 1). */
    FREQUENCY_SCHEDULE_INVALID,        /* Stored data failed ESP32 validation or design. */
    FREQUENCY_SCHEDULE_TUNING_MISMATCH, /* Stored lambda differs from FREQUENCY_MODEL_LAMBDA_S. */
} FrequencyScheduleResult;

///////////////////////////////////////////////////////////////////////////////
// Public data structures

/* Local first-order-plus-dead-time model and the SIMC design parameter. */
typedef struct
{
    float gain_mps_per_hz; /* K, (m/s)/Hz */
    float tau_s;           /* tau */
    float delay_s;         /* L */
    float lambda_s;        /* SIMC closed-loop time constant (design choice) */
} FrequencyModel;

/* One validated operating point of the schedule. */
typedef struct
{
    float airspeed_mps;
    FrequencyModel model;
    float kp_hz_per_mps;
    float ti_s;
    float ki_hz_per_m;
} FrequencyOperatingPoint;

typedef struct
{
    float kp_hz_per_mps;
    float ki_hz_per_m;
    float ti_s;
} FrequencyGains;

/* Complete RAM schedule derived from the stored configuration. Built outside
 * the control loop whenever the stored configuration changes. */
typedef struct
{
    bool valid;
    uint32_t crc;
    unsigned point_count;
    float point_airspeed_mps[FAN_CAL_MAX_POINTS];
    float point_frequency_hz[FAN_CAL_MAX_POINTS];
    unsigned model_count;
    FrequencyOperatingPoint model[FAN_CAL_MAX_MODELS];
    float lambda_s;
    float min_airspeed_mps; /* Validated (identified) range, inclusive. */
    float max_airspeed_mps;
    float max_hz;
    float sample_s;
} FrequencySchedule;

typedef struct
{
    float feedforward_hz;
    float requested_frequency_hz; /* Unlimited: feedforward + correction. */
    float frequency_hz;           /* Limited to [min_hz, max_hz]. */
    float min_hz, max_hz;         /* Band applied (state-dependent). */
    bool saturated;
} FrequencyModelOutput;

/* Source of the anti-windup tracking signal used in a cycle. */
typedef enum
{
    FREQUENCY_TRACKING_NONE,    /* No previous cycle (engagement, reset). */
    FREQUENCY_TRACKING_ACTUAL,  /* Fresh, valid actual V20 frequency. */
    FREQUENCY_TRACKING_COMMAND  /* Fallback: limited command (saturation only). */
} FrequencyTrackingSource;

/* Scheduling and PI state owned by ControlTask. The PI is the parallel form
 * of the Simulink reference: f_PI = Kp(v_ref) e + I, I = integral of
 * (Ki(v_ref) e + Kt (tracking - f_PI)), all in Hz. */
typedef struct
{
    bool engaged;              /* Previous step used scheduled PI feedback. */
    bool reference_valid;      /* previous_reference_mps holds a value. */
    float correction_hz;       /* Last PI correction, or the faded held value. */
    float previous_reference_mps;
    float integral_hz;         /* I[k], trapezoidal integrator output. */
    float integrator_state_hz; /* S[k] = I[k] + Ts/2 x[k] (trapezoidal state). */
    float tracking_hz;         /* Unit-delayed tracking signal f_track - f_ff. */
    FrequencyTrackingSource tracking_source;
} FrequencyController;

typedef struct
{
    FrequencyModelOutput command;
    float scheduling_airspeed_mps;
    float correction_hz;      /* f_PI = proportional + integral, or the held value. */
    float error_mps;          /* v_ref - v_measured (0 when out of range). */
    float proportional_hz;    /* Kp e */
    float integral_hz;        /* I */
    FrequencyGains gains;     /* Zero when out of range. */
    bool in_range;
    FrequencyTrackingSource tracking_source;
    float tracking_signal_hz; /* Unit-delayed f_track - f_ff used this cycle. */
    float tracking_error_hz;  /* tracking signal - f_PI. */
    float tracking_rate_hz_per_s; /* Kt (tracking signal - f_PI), integrator input. */
} FrequencyStepOutput;

///////////////////////////////////////////////////////////////////////////////
// Function declarations

/* SIMC base design Kp_base = tau / (K (lambda + L)), Ti_base = min(tau,
 * 4 (lambda + L)), then Kp = FREQUENCY_MODEL_KP_SCALE Kp_base and
 * Ki = FREQUENCY_MODEL_KI_SCALE Kp_base / Ti_base (each scale exactly once);
 * returned as kp and ti_s = Kp / Ki. */
bool FrequencyModel_Design(const FrequencyModel *, float sample_s, PidControllerParameters *);
/* Validates the stored data again (independently of the uploader) and
 * calculates every local PI design. Never called from the 100 Hz loop. */
FrequencyScheduleResult FrequencyModel_BuildSchedule(const FanCalibrationData *, float max_hz,
                                                     float sample_s, FrequencySchedule *out);
/* Static inverse characteristic. Below the first point blends from 0 Hz,
 * above the last point holds the last point. */
bool FrequencyModel_Feedforward(const FrequencySchedule *, float airspeed_mps, float *hz);
/* Exact inverse of FrequencyModel_Feedforward on [0, last point]: the steady
 * airspeed the static characteristic assigns to a frequency. Above the last
 * point it returns the last point's airspeed. */
bool FrequencyModel_AirspeedAt(const FrequencySchedule *, float hz, float *airspeed_mps);
/* Linear interpolation of Kp and Ki between operating points, clipped to the
 * first and last operating point (no extrapolation). Whether the PI acts at
 * all is decided by FrequencyModel_Step from the validated range. */
bool FrequencyModel_Gains(const FrequencySchedule *, float airspeed_mps, FrequencyGains *out);
/* Limits a steady AUTO target to the validated range; a target below it
 * (including 0) gives the lower end, so RUNNING never idles below the
 * minimum running frequency. */
float FrequencyModel_LimitTarget(const FrequencySchedule *, float target_mps);
/* f_unlimited = base + correction, limited to [min_hz, max_hz]. */
bool FrequencyModel_Command(float min_hz, float max_hz, float base_hz, float correction_hz,
                            FrequencyModelOutput *);
void FrequencyModel_ResetController(FrequencyController *);
/* Bumpless hand-over from the start phase: the held correction makes the
 * first command equal command_hz at reference_mps. */
bool FrequencyModel_InitializeCorrection(FrequencyController *, const FrequencySchedule *,
                                         float reference_mps, float command_hz);
/* One control cycle, the Simulink reference (GAIN-SCHEDULING.md section 2):
 *   e = v_ref - v_measured, f_PI = Kp(v_ref) e + I, f_raw = f_ff + f_PI,
 *   f_cmd = clamp(f_raw, min_hz, max_hz),
 *   dI/dt = Ki(v_ref) e + Kt (z^-1{f_track - f_ff} - f_PI), Kt = 1/AUTO_TRACKING_TIME_S,
 * trapezoidal integration at the schedule sample time. f_track is actual_hz
 * when feedback_fresh, otherwise f_cmd (saturation-only fallback). PI only
 * inside the validated range; below it feedforward with a monotonically
 * fading held correction and bumpless engagement. reference_mps is the shaped
 * reference (scheduling variable), measurement_mps the filtered airspeed. */
bool FrequencyModel_Step(FrequencyController *, const FrequencySchedule *, float min_hz,
                         float max_hz, float reference_mps, float measurement_mps,
                         bool feedback_fresh, float actual_hz, FrequencyStepOutput *out);
