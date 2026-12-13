///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * PidController.c
 *
 * Ideal ISA PID, Tustin integral and filtered derivative on measurement.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// System includes

#include <math.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "PidController.h"

///////////////////////////////////////////////////////////////////////////////
// Function prototypes

static bool parameters_valid(const PidControllerParameters *p);

///////////////////////////////////////////////////////////////////////////////
// Initialization

///////////////////////////////////////////////////////////////////////////////
// PidController_Init()

bool PidController_Init(PidController *c, const PidControllerParameters *p)
{
    if (!c || !parameters_valid(p))
        return false;
    c->parameters = *p;
    PidController_Reset(c);
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// Module-specific functionality

///////////////////////////////////////////////////////////////////////////////
// parameters_valid()

static bool parameters_valid(const PidControllerParameters *p)
{
    return p && isfinite(p->kp) && p->kp >= 0 && isfinite(p->ti_s) && p->ti_s >= 0 &&
           isfinite(p->td_s) && p->td_s >= 0 && isfinite(p->tf_s) && p->tf_s >= 0 &&
           isfinite(p->sample_s) && p->sample_s > 0 && p->mode >= PID_CONTROLLER_NONE &&
           p->mode <= PID_CONTROLLER_PID && (p->mode < PID_CONTROLLER_PI || p->ti_s > 0) &&
           (p->mode != PID_CONTROLLER_PID || p->td_s == 0 || p->tf_s > 0);
}

///////////////////////////////////////////////////////////////////////////////
// PidController_Reset()

void PidController_Reset(PidController *c)
{
    if (!c)
        return;
    const PidControllerParameters p = c->parameters;
    memset(c, 0, sizeof(*c));
    c->parameters = p;
    c->valid = parameters_valid(&p);
}

///////////////////////////////////////////////////////////////////////////////
// PidController_SetParameters()

bool PidController_SetParameters(PidController *c, const PidControllerParameters *p)
{
    return PidController_Init(c, p);
}

///////////////////////////////////////////////////////////////////////////////
// PidController_UpdateParameters()

bool PidController_UpdateParameters(PidController *c, const PidControllerParameters *p)
{
    if (!c || !c->valid || !parameters_valid(p) || p->mode != c->parameters.mode ||
        p->sample_s != c->parameters.sample_s)
    {
        return false;
    }
    c->parameters = *p;
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// PidController_SetIntegral()

bool PidController_SetIntegral(PidController *c, float integral)
{
    if (!c || !c->valid || !isfinite(integral))
    {
        return false;
    }
    c->integral = integral;
    c->integral_before_step = integral;
    c->integration_pending = false;
    c->previous_valid = false;
    c->derivative = 0;
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// PidController_FromLegacy()

bool PidController_FromLegacy(float kp, float ki, float kd, float tf, float dt,
                              PidControllerMode mode, PidControllerParameters *out)
{
    if (!out || !isfinite(kp) || kp < 0 || !isfinite(ki) || ki < 0 || !isfinite(kd) || kd < 0)
        return false;
    /* Independent integral/derivative with Kp=0 has no finite ISA equivalent. */
    if (kp == 0 && (ki > 0 || kd > 0))
        return false;
    if (mode >= PID_CONTROLLER_PI && ki == 0)
    {
        if (mode == PID_CONTROLLER_PID && kd > 0)
            return false;
        mode = PID_CONTROLLER_P;
    }
    const PidControllerParameters p = {.kp = kp,
                                       .ti_s = ki > 0 ? kp / ki : 0,
                                       .td_s = kp > 0 ? kd / kp : 0,
                                       .tf_s = tf,
                                       .sample_s = dt,
                                       .mode = mode};
    if (!parameters_valid(&p))
        return false;
    *out = p;
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// PidController_Step()

bool PidController_Step(PidController *c, float reference, float measurement,
                        PidControllerOutput *out)
{
    if (!c || !out || !c->valid || !parameters_valid(&c->parameters) || !isfinite(reference) ||
        !isfinite(measurement))
        return false;
    const PidControllerParameters *p = &c->parameters;
    const float e = reference - measurement;
    const float proportional = p->mode == PID_CONTROLLER_NONE ? 0 : p->kp * e;
    float integral = 0, derivative = 0;
    if (p->mode >= PID_CONTROLLER_PI)
        integral =
            c->integral +
            (c->previous_valid ? p->kp * p->sample_s / (2 * p->ti_s) * (e + c->previous_error) : 0);
    if (p->mode == PID_CONTROLLER_PID && p->td_s > 0 && c->previous_valid)
        derivative = ((2 * p->tf_s - p->sample_s) * c->derivative -
                      2 * p->kp * p->td_s * (measurement - c->previous_measurement)) /
                     (2 * p->tf_s + p->sample_s);
    const float value = proportional + integral + derivative;
    if (!isfinite(e) || !isfinite(integral) || !isfinite(derivative) || !isfinite(value))
        return false;
    *out = (PidControllerOutput){.proportional = proportional,
                                 .integral = integral,
                                 .derivative = derivative,
                                 .value = value,
                                 .error = e,
                                 .integral_increment = integral - c->integral};
    c->integral_before_step = c->integral;
    c->integral = integral;
    c->derivative = derivative;
    c->previous_error = e;
    c->previous_measurement = measurement;
    c->previous_valid = true;
    c->integration_pending = p->mode >= PID_CONTROLLER_PI;
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// PidController_RejectLatestIntegration()

bool PidController_RejectLatestIntegration(PidController *c, PidControllerOutput *out)
{
    if (!c || !out || !c->valid || !c->integration_pending)
        return false;
    const float value = out->proportional + c->integral_before_step + out->derivative;
    if (!isfinite(value))
        return false;
    c->integral = c->integral_before_step;
    c->integration_pending = false;
    out->integral = c->integral;
    out->integral_increment = 0;
    out->value = value;
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// PidController_TrackIntegral()

bool PidController_TrackIntegral(PidController *c, float tracking_error, float gain_per_s)
{
    if (!c || !c->valid || c->parameters.mode < PID_CONTROLLER_PI || !isfinite(tracking_error) ||
        !isfinite(gain_per_s) || gain_per_s < 0)
        return false;
    const float integral = c->integral + c->parameters.sample_s * gain_per_s * tracking_error;
    if (!isfinite(integral))
        return false;
    c->integral = integral;
    c->integral_before_step = integral;
    c->integration_pending = false;
    return true;
}
