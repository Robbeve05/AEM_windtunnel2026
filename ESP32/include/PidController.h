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
bool PidController_SetParameters(PidController *, const PidControllerParameters *);
void PidController_Reset(PidController *);
bool PidController_Step(PidController *, float reference, float measurement, PidControllerOutput *);
/* Reject once, retaining error/measurement/derivative history. Re-run the model. */
bool PidController_RejectLatestIntegration(PidController *, PidControllerOutput *);
/* Compatibility boundary only: legacy wire fields remain Kp/Ki/Kd. */
bool PidController_FromLegacy(float kp, float ki, float kd, float tf_s, float sample_s,
                              PidControllerMode mode, PidControllerParameters *);
