///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * PidController.h
 *
 * Generic ISA controller. No plant units, hardware or I/O.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// Include guard

#pragma once

///////////////////////////////////////////////////////////////////////////////
// System includes

#include <stdbool.h>

///////////////////////////////////////////////////////////////////////////////
// Public enumerations

typedef enum
{
    PID_CONTROLLER_NONE,
    PID_CONTROLLER_P,
    PID_CONTROLLER_PI,
    PID_CONTROLLER_PID
} PidControllerMode;

///////////////////////////////////////////////////////////////////////////////
// Public data structures

typedef struct
{
    float kp, ti_s, td_s, tf_s, sample_s;
    PidControllerMode mode;
} PidControllerParameters;
typedef struct
{
    PidControllerParameters parameters;
    float integral, integral_before_step, previous_error, previous_measurement, derivative;
    bool previous_valid, valid, integration_pending;
} PidController;
typedef struct
{
    float proportional, integral, derivative, value, error, integral_increment;
} PidControllerOutput;

///////////////////////////////////////////////////////////////////////////////
// Function declarations

bool PidController_Init(PidController *, const PidControllerParameters *);
/* Replaces the parameters AND resets all controller state (legacy behaviour). */
bool PidController_SetParameters(PidController *, const PidControllerParameters *);
/* Replaces kp/ti/td/tf without touching integral, error or derivative history.
 * The integral state is stored in output units, so a gain change does not
 * change the stored integral contribution (bumpless for the I term); the next
 * Tustin increment uses the new kp/ti. sample_s and mode must be unchanged.
 * Intended for gain scheduling; any task that owns the controller. */
bool PidController_UpdateParameters(PidController *, const PidControllerParameters *);
/* Bumpless transfer: sets the integral contribution (output units) and starts
 * a new error history, so the next step adds no Tustin increment. */
bool PidController_SetIntegral(PidController *, float integral);
/* Back-calculation tracking: integral += sample_s * gain_per_s * tracking_error,
 * after the step (forward Euler). Keeps the error history; rejects non-finite
 * input and modes without integral action. Output units of tracking_error. */
bool PidController_TrackIntegral(PidController *, float tracking_error, float gain_per_s);
void PidController_Reset(PidController *);
bool PidController_Step(PidController *, float reference, float measurement, PidControllerOutput *);
/* Reject once, retaining error/measurement/derivative history. Re-run the model. */
bool PidController_RejectLatestIntegration(PidController *, PidControllerOutput *);
/* Compatibility boundary only: legacy wire fields remain Kp/Ki/Kd. */
bool PidController_FromLegacy(float kp, float ki, float kd, float tf_s, float sample_s,
                              PidControllerMode mode, PidControllerParameters *);
