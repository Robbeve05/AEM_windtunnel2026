///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * FrequencyModel.c
 *
 * Gain-scheduled frequency PI: calibrated feedforward, SIMC design per local
 * FOPDT model, interpolation, bumpless scheduling and actuator decisions.
 * Pure computation: no RTOS, NVS or I/O; host-testable.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// System includes

#include <math.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "AppConfig.h"
#include "FrequencyModel.h"

///////////////////////////////////////////////////////////////////////////////
// File-local definitions

#define MM_PER_M 1000.0f
#define MHZ_PER_HZ 1000.0f
#define MS_PER_S 1000.0f
#define MICRO_PER_UNIT 1000000.0f
/* SIMC integral-time ceiling factor: Ti = min(tau, 4 (lambda + L)). */
#define SIMC_TI_HORIZON_FACTOR 4.0f

///////////////////////////////////////////////////////////////////////////////
// Module-specific functionality

///////////////////////////////////////////////////////////////////////////////
// FrequencyModel_Design()

bool FrequencyModel_Design(const FrequencyModel *m, float sample_s, PidControllerParameters *out)
{
    if (!m || !out || !isfinite(m->gain_mps_per_hz) || m->gain_mps_per_hz <= 0 ||
        !isfinite(m->tau_s) || m->tau_s <= 0 || !isfinite(m->delay_s) || m->delay_s < 0 ||
        !isfinite(m->lambda_s) || m->lambda_s <= 0 || !isfinite(sample_s) || sample_s <= 0)
    {
        return false;
    }
    /* SIMC base design, then the central tuning scales, each exactly once:
     * Kp = KP_SCALE Kp_base, Ki = KI_SCALE Kp_base / Ti_base, Ti = Kp / Ki. */
    const float horizon_s = m->lambda_s + m->delay_s;
    const float kp_base = m->tau_s / (m->gain_mps_per_hz * horizon_s);
    const float ti_base_s = fminf(m->tau_s, SIMC_TI_HORIZON_FACTOR * horizon_s);
    const float kp = FREQUENCY_MODEL_KP_SCALE * kp_base;
    const float ki = FREQUENCY_MODEL_KI_SCALE * kp_base / ti_base_s;
    const PidControllerParameters p = {
        .kp = kp, .ti_s = kp / ki, .sample_s = sample_s, .mode = PID_CONTROLLER_PI};
    if (!isfinite(horizon_s) || !isfinite(kp_base) || !isfinite(ti_base_s) || ti_base_s <= 0 ||
        !isfinite(p.kp) || p.kp <= 0 || !isfinite(ki) || ki <= 0 || !isfinite(p.ti_s) ||
        p.ti_s <= 0)
    {
        return false;
    }
    *out = p;
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// FrequencyModel_BuildSchedule()

FrequencyScheduleResult FrequencyModel_BuildSchedule(const FanCalibrationData *data, float max_hz,
                                                     float sample_s, FrequencySchedule *out)
{
    if (!out)
    {
        return FREQUENCY_SCHEDULE_INVALID;
    }
    memset(out, 0, sizeof(*out));
    if (!data || data->count < 2)
    {
        return FREQUENCY_SCHEDULE_NO_CALIBRATION;
    }
    if (!FanCalibration_Validate(data) || !isfinite(max_hz) || max_hz <= 0 ||
        !isfinite(sample_s) || sample_s <= 0)
    {
        return FREQUENCY_SCHEDULE_INVALID;
    }
    if (data->version != FAN_CAL_SCHEDULE_VERSION || data->model_count < SCHEDULE_MIN_MODELS)
    {
        return FREQUENCY_SCHEDULE_NO_MODELS;
    }
    /* lambda is a central design parameter; the stored (CRC- and
     * commissioning-bound) value must be exactly that value. */
    if (data->lambda_ms != FREQUENCY_MODEL_LAMBDA_MS)
    {
        return FREQUENCY_SCHEDULE_TUNING_MISMATCH;
    }
    /* Filled in place: the schedule is about 1.3 kB, too large for a task
     * stack copy. out stays invalid (zeroed) on every failure path. */
    FrequencySchedule *s = out;
    *s = (FrequencySchedule){.crc = data->crc,
                             .point_count = data->count,
                             .model_count = data->model_count,
                             .lambda_s = (float)data->lambda_ms / MS_PER_S,
                             .min_airspeed_mps = (float)data->range_min_mmps / MM_PER_M,
                             .max_airspeed_mps = (float)data->range_max_mmps / MM_PER_M,
                             .max_hz = max_hz,
                             .sample_s = sample_s};
    for (unsigned i = 0; i < data->count; i++)
    {
        s->point_airspeed_mps[i] = (float)data->point[i].velocity_mmps / MM_PER_M;
        s->point_frequency_hz[i] = (float)data->point[i].frequency_mhz / MHZ_PER_HZ;
        if (s->point_frequency_hz[i] > max_hz)
        {
            memset(out, 0, sizeof(*out));
            return FREQUENCY_SCHEDULE_INVALID;
        }
    }
    for (unsigned j = 0; j < data->model_count; j++)
    {
        const FanCalibrationModel *stored = &data->model[j];
        FrequencyOperatingPoint *p = &s->model[j];
        const unsigned segment = stored->segment;
        p->airspeed_mps = (float)((data->point[segment].velocity_mmps +
                                   data->point[segment + 1u].velocity_mmps) /
                                  2u) /
                          MM_PER_M;
        p->model = (FrequencyModel){.gain_mps_per_hz =
                                        (float)stored->gain_umps_per_hz / MICRO_PER_UNIT,
                                    .tau_s = (float)stored->tau_ms / MS_PER_S,
                                    .delay_s = (float)stored->delay_ms / MS_PER_S,
                                    .lambda_s = s->lambda_s};
        PidControllerParameters design;
        if (!FrequencyModel_Design(&p->model, sample_s, &design) ||
            (j && p->airspeed_mps <= s->model[j - 1].airspeed_mps))
        {
            memset(out, 0, sizeof(*out));
            return FREQUENCY_SCHEDULE_INVALID;
        }
        p->kp_hz_per_mps = design.kp;
        p->ti_s = design.ti_s;
        p->ki_hz_per_m = design.kp / design.ti_s;
        if (!isfinite(p->ki_hz_per_m) || p->ki_hz_per_m <= 0)
        {
            memset(out, 0, sizeof(*out));
            return FREQUENCY_SCHEDULE_INVALID;
        }
    }
    s->valid = true;
    return FREQUENCY_SCHEDULE_OK;
}

///////////////////////////////////////////////////////////////////////////////
// FrequencyModel_Feedforward()

bool FrequencyModel_Feedforward(const FrequencySchedule *s, float v, float *hz)
{
    if (!s || !hz || !s->valid || s->point_count < 2 || !isfinite(v) || v < 0)
    {
        return false;
    }
    const float *x = s->point_airspeed_mps;
    const float *y = s->point_frequency_hz;
    if (v < x[0])
    {
        /* Zero is not a measured point: blend linearly from 0 Hz. */
        *hz = y[0] * v / x[0];
        return true;
    }
    for (unsigned i = 1; i < s->point_count; i++)
    {
        if (v < x[i])
        {
            *hz = y[i - 1] + (v - x[i - 1]) * (y[i] - y[i - 1]) / (x[i] - x[i - 1]);
            return true;
        }
    }
    *hz = y[s->point_count - 1];
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// FrequencyModel_AirspeedAt()

bool FrequencyModel_AirspeedAt(const FrequencySchedule *s, float hz, float *v)
{
    if (!s || !v || !s->valid || s->point_count < 2 || !isfinite(hz) || hz < 0)
    {
        return false;
    }
    /* Both point arrays are strictly increasing (validated at build time). */
    const float *x = s->point_airspeed_mps;
    const float *y = s->point_frequency_hz;
    if (hz < y[0])
    {
        *v = x[0] * hz / y[0];
        return true;
    }
    for (unsigned i = 1; i < s->point_count; i++)
    {
        if (hz < y[i])
        {
            *v = x[i - 1] + (hz - y[i - 1]) * (x[i] - x[i - 1]) / (y[i] - y[i - 1]);
            return true;
        }
    }
    *v = x[s->point_count - 1];
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// FrequencyModel_Gains()

bool FrequencyModel_Gains(const FrequencySchedule *s, float v, FrequencyGains *out)
{
    if (!s || !out || !s->valid || s->model_count < SCHEDULE_MIN_MODELS || !isfinite(v) || v < 0)
    {
        return false;
    }
    /* Clipped extrapolation, as the Simulink 1-D lookup tables. */
    v = fmaxf(s->model[0].airspeed_mps, fminf(s->model[s->model_count - 1u].airspeed_mps, v));
    for (unsigned i = 0; i + 1u < s->model_count; i++)
    {
        const FrequencyOperatingPoint *a = &s->model[i];
        const FrequencyOperatingPoint *b = &s->model[i + 1u];
        if (v > b->airspeed_mps)
        {
            continue;
        }
        float kp, ki;
        if (v == a->airspeed_mps)
        {
            kp = a->kp_hz_per_mps;
            ki = a->ki_hz_per_m;
        }
        else if (v == b->airspeed_mps)
        {
            kp = b->kp_hz_per_mps;
            ki = b->ki_hz_per_m;
        }
        else
        {
            const float w = (v - a->airspeed_mps) / (b->airspeed_mps - a->airspeed_mps);
            kp = a->kp_hz_per_mps + w * (b->kp_hz_per_mps - a->kp_hz_per_mps);
            ki = a->ki_hz_per_m + w * (b->ki_hz_per_m - a->ki_hz_per_m);
        }
        if (!isfinite(kp) || kp <= 0 || !isfinite(ki) || ki <= 0)
        {
            return false;
        }
        *out = (FrequencyGains){.kp_hz_per_mps = kp, .ki_hz_per_m = ki, .ti_s = kp / ki};
        return isfinite(out->ti_s) && out->ti_s > 0;
    }
    return false;
}

///////////////////////////////////////////////////////////////////////////////
// FrequencyModel_LimitTarget()

float FrequencyModel_LimitTarget(const FrequencySchedule *s, float target)
{
    if (!s || !s->valid)
    {
        return 0;
    }
    /* RUNNING never holds a command below FREQUENCY_MIN_RUNNING_HZ, so a
     * steady AUTO target below the identified range (including 0, "no
     * request") is raised to its lower end; stopping is a physical STOP. */
    if (!isfinite(target) || target < s->min_airspeed_mps)
    {
        return s->min_airspeed_mps;
    }
    return fminf(s->max_airspeed_mps, target);
}

///////////////////////////////////////////////////////////////////////////////
// FrequencyModel_Command()

bool FrequencyModel_Command(float min_hz, float max_hz, float base, float correction,
                            FrequencyModelOutput *out)
{
    if (!out || !isfinite(base) || base < 0 || !isfinite(min_hz) || min_hz < 0 ||
        !isfinite(max_hz) || max_hz <= 0 || min_hz > max_hz || base > max_hz ||
        !isfinite(correction))
    {
        return false;
    }
    const float raw = base + correction;
    if (!isfinite(raw))
    {
        return false;
    }
    const float limited = fminf(max_hz, fmaxf(min_hz, raw));
    *out = (FrequencyModelOutput){.feedforward_hz = base,
                                  .requested_frequency_hz = raw,
                                  .frequency_hz = limited,
                                  .min_hz = min_hz,
                                  .max_hz = max_hz,
                                  .saturated = raw != limited};
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// FrequencyModel_ResetController()

void FrequencyModel_ResetController(FrequencyController *c)
{
    if (c)
    {
        *c = (FrequencyController){0};
    }
}

///////////////////////////////////////////////////////////////////////////////
// FrequencyModel_InitializeCorrection()

bool FrequencyModel_InitializeCorrection(FrequencyController *c, const FrequencySchedule *s,
                                         float reference_mps, float command_hz)
{
    float feedforward_hz;
    if (!c || !isfinite(command_hz) || command_hz < 0 ||
        !FrequencyModel_Feedforward(s, reference_mps, &feedforward_hz))
    {
        return false;
    }
    /* The correction makes feedforward + correction equal the frequency the
     * start phase commanded, so the first controlled command continues it. */
    *c = (FrequencyController){.engaged = false,
                               .reference_valid = true,
                               .correction_hz = command_hz - feedforward_hz,
                               .previous_reference_mps = reference_mps};
    return isfinite(c->correction_hz);
}

///////////////////////////////////////////////////////////////////////////////
// FrequencyModel_Step()

bool FrequencyModel_Step(FrequencyController *c, const FrequencySchedule *s, float min_hz,
                         float max_hz, float r, float y, bool fresh, float actual_hz,
                         FrequencyStepOutput *out)
{
    if (!c || !s || !out || !s->valid || !isfinite(r) || r < 0 || !isfinite(y) || y < 0 ||
        !isfinite(c->correction_hz) || !isfinite(max_hz) || max_hz > s->max_hz)
    {
        return false;
    }
    FrequencyStepOutput result = {.scheduling_airspeed_mps = r};
    float feedforward_hz;
    if (!FrequencyModel_Feedforward(s, r, &feedforward_hz))
    {
        return false;
    }
    result.in_range = r >= s->min_airspeed_mps && r <= s->max_airspeed_mps;
    if (result.in_range)
    {
        if (!FrequencyModel_Gains(s, r, &result.gains))
        {
            return false;
        }
        const float kp = result.gains.kp_hz_per_mps;
        const float ki = result.gains.ki_hz_per_m;
        const float e = r - y;
        const float half_sample_s = 0.5f * s->sample_s;
        if (!c->engaged)
        {
            /* Bumpless engagement: Kp e + I equals the held correction, and
             * the trapezoid starts without a previous integrator input. */
            c->integral_hz = c->correction_hz - kp * e;
            c->integrator_state_hz = c->integral_hz;
        }
        /* Tustin (bilinear) discretisation of the continuous Simulink PI
         *   dI/dt = Ki e + Kt (TR - f_PI),  f_PI = Kp e + I,  Kt = 1/Tt,
         * with the tracking signal TR of this sample (no unit delay):
         *   I[k] = S[k-1] + Ts/2 x[k],  S[k] = I[k] + Ts/2 x[k],
         *   x[k] = Ki[k] e[k] + Kt (TR[k] - Kp[k] e[k] - I[k]).
         * The implicit I[k] (direct feedthrough of the trapezoid) is solved
         * exactly. Ki[k-1] e[k-1] enters through S[k-1], so a gain change
         * never resets or re-weights the integral. */
        const float kt = 1.0f / AUTO_TRACKING_TIME_S;
        const bool use_actual = fresh && isfinite(actual_hz) && actual_hz >= 0;
        float tracking_hz;
        float integral;
        if (use_actual)
        {
            /* TR = f_actual - f_ff: measured, so not part of the loop. */
            tracking_hz = actual_hz - feedforward_hz;
            integral = (c->integrator_state_hz +
                        half_sample_s * (ki * e + kt * (tracking_hz - kp * e))) /
                       (1.0f + half_sample_s * kt);
        }
        else
        {
            /* Fallback TR = f_cmd - f_ff = sat(f_ff + f_PI) - f_ff depends on
             * I[k]. Unsaturated, TR = f_PI and the tracking term is zero.
             * Saturated, TR is the constant limit - f_ff; the tracking term
             * then moves f_PI towards it, so the solution stays saturated at
             * the same limit (consistent piecewise-linear solution). */
            integral = c->integrator_state_hz + half_sample_s * ki * e;
            const float raw = feedforward_hz + kp * e + integral;
            const float limited = fminf(max_hz, fmaxf(min_hz, raw));
            tracking_hz = limited - feedforward_hz;
            if (raw != limited)
            {
                integral = (c->integrator_state_hz +
                            half_sample_s * (ki * e + kt * (tracking_hz - kp * e))) /
                           (1.0f + half_sample_s * kt);
            }
            else
            {
                tracking_hz = kp * e + integral;
            }
        }
        const float pi = kp * e + integral;
        const float rate = kt * (tracking_hz - pi);
        const float input = ki * e + rate;
        const float state = integral + half_sample_s * input;
        if (!isfinite(tracking_hz) || !isfinite(integral) || !isfinite(pi) || !isfinite(state) ||
            !FrequencyModel_Command(min_hz, max_hz, feedforward_hz, pi, &result.command))
        {
            return false;
        }
        c->integral_hz = integral;
        c->integrator_state_hz = state;
        c->engaged = true;
        c->correction_hz = pi;
        result.error_mps = e;
        result.proportional_hz = kp * e;
        result.integral_hz = integral;
        result.tracking_source =
            use_actual ? FREQUENCY_TRACKING_ACTUAL : FREQUENCY_TRACKING_COMMAND;
        result.tracking_signal_hz = tracking_hz;
        result.tracking_error_hz = tracking_hz - pi;
        result.tracking_rate_hz_per_s = rate;
    }
    else
    {
        /* Outside the validated range there is no feedback and no
         * integration. Below it the held correction fades monotonically with
         * the reference: zero at 0 m/s, never growing again. */
        c->engaged = false;
        if (r <= 0)
        {
            c->correction_hz = 0;
        }
        else if (r < s->min_airspeed_mps && c->reference_valid && r < c->previous_reference_mps &&
                 c->previous_reference_mps > 0)
        {
            c->correction_hz *= r / c->previous_reference_mps;
        }
        if (!FrequencyModel_Command(min_hz, max_hz, feedforward_hz, c->correction_hz,
                                    &result.command))
        {
            return false;
        }
    }
    c->previous_reference_mps = r;
    c->reference_valid = true;
    result.correction_hz = c->correction_hz;
    *out = result;
    return true;
}
