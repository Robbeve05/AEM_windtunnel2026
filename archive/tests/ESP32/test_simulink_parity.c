/*
 * test_simulink_parity.c
 *
 * Deterministic comparison of the ESP32 AUTO frequency controller
 * (SetpointCurve + FrequencyModel_Step) with an independent double-precision
 * implementation of the tested Simulink model (Windtunnel_parameters.m and the
 * controller diagram): quintic SetpointCurve, three 1-D lookup tables with
 * linear interpolation and clipping, external-gain parallel PI with signal
 * tracking (f_actual - f_ff), saturation.
 *
 * The Simulink PI is continuous (analog). The firmware discretises it with
 * Tustin. Two references run beside the firmware:
 *  - "Tustin": the continuous PI discretised independently with Tustin in
 *    double precision. Exact parity is expected (float rounding only).
 *  - "analog": the continuous PI integrated with 100 RK4 sub-steps per 10 ms
 *    sample on linearly interpolated inputs. The difference is the Tustin
 *    discretisation error; it is reported and bounded.
 *
 * Both controllers receive identical inputs every 10 ms (requested windspeed,
 * measured windspeed, actual V20 frequency). The plant is driven by the
 * firmware command. The plant parameters and the static characteristic are
 * the SYNTHETIC Simulink values: they are not tunnel data and authorise
 * nothing.
 *
 * Scenario A: in-range operation (exact parity expected, float rounding only).
 * Scenario B: the full 10/20/30/40 m/s sequence from start-up, which also
 *             shows the deliberate firmware deviations (start at 10 Hz,
 *             feedforward only below the identified range, targets limited to
 *             the identified range, 10 Hz running minimum).
 */

#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../../../ESP32/src/FanCalibration.c"
#include "FrequencyModel.h"
#include "SetpointCurve.h"
#include "AppConfig.h"

/* FanCalibration.c NVS/RTOS dependencies are unused here (pure functions). */
int nvs_flash_init(void)
{
    return 1;
}
int nvs_open(const char *n, int m, nvs_handle_t *h)
{
    (void)n, (void)m, (void)h;
    return 1;
}
void nvs_close(nvs_handle_t h)
{
    (void)h;
}
int nvs_get_blob(nvs_handle_t h, const char *k, void *p, size_t *n)
{
    (void)h, (void)k, (void)p, (void)n;
    return 1;
}
int nvs_set_blob(nvs_handle_t h, const char *k, const void *p, size_t n)
{
    (void)h, (void)k, (void)p, (void)n;
    return 1;
}
int nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v)
{
    (void)h, (void)k, (void)v;
    return 1;
}
int nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v)
{
    (void)h, (void)k, (void)v;
    return 1;
}
int nvs_get_u32(nvs_handle_t h, const char *k, uint32_t *v)
{
    (void)h, (void)k, (void)v;
    return 1;
}
int nvs_set_u32(nvs_handle_t h, const char *k, uint32_t v)
{
    (void)h, (void)k, (void)v;
    return 1;
}
int nvs_erase_key(nvs_handle_t h, const char *k)
{
    (void)h, (void)k;
    return 1;
}
int nvs_commit(nvs_handle_t h)
{
    (void)h;
    return 1;
}
int nvs_erase_all(nvs_handle_t h)
{
    (void)h;
    return 1;
}
void vTaskDelay(TickType_t t)
{
    (void)t;
}

#define TS 0.01
#define POINTS 9
#define SCHED 4

/* Windtunnel_parameters.m section 17 (synthetic), zero point excluded from
 * storage: the firmware blends linearly from 0 Hz below the first point,
 * which is exactly the Simulink table point (0, 0). */
static const double V_CAL[POINTS] = {6.8, 10.1, 14.2, 18.5, 23.0, 27.1, 31.2, 35.8, 40.0};
static const double F_CAL[POINTS] = {10, 15, 20, 25, 30, 35, 40, 45, 50};
/* Section 18 (synthetic local models). */
static const double V_SCHED[SCHED] = {10, 20, 30, 40};
static const double K_SCHED[SCHED] = {0.65, 0.80, 0.85, 0.90};
static const double TAU_SCHED[SCHED] = {4.5, 3.8, 3.2, 2.8};
static const double L_SCHED[SCHED] = {0.4, 0.4, 0.5, 0.5};

/* Simulink 1-D lookup table: linear interpolation, clipped extrapolation. */
static double lut(const double *x, const double *y, unsigned n, double u)
{
    if (u <= x[0])
        return y[0];
    for (unsigned i = 1; i < n; i++)
        if (u <= x[i])
            return y[i - 1] + (u - x[i - 1]) * (y[i] - y[i - 1]) / (x[i] - x[i - 1]);
    return y[n - 1];
}

/* ------------------------------------------------------------------------ */
/* Firmware configuration: the same static characteristic, one local model  */
/* per segment with K/tau/L from the MATLAB tables at the segment midpoint.  */

static FanCalibrationData configuration(void)
{
    FanCalibrationData d = {.version = FAN_CAL_SCHEDULE_VERSION,
                            .count = POINTS,
                            .model_count = POINTS - 1,
                            .lambda_ms = FREQUENCY_MODEL_LAMBDA_MS};
    for (unsigned i = 0; i < POINTS; i++)
        d.point[i] = (FanCalibrationPoint){(uint32_t)lround(V_CAL[i] * 1000),
                                           (uint32_t)lround(F_CAL[i] * 1000)};
    for (unsigned j = 0; j + 1 < POINTS; j++)
    {
        const double v = (d.point[j].velocity_mmps + d.point[j + 1].velocity_mmps) / 2 / 1000.0;
        d.model[j] = (FanCalibrationModel){
            .segment = (uint16_t)j,
            .gain_umps_per_hz = (uint32_t)lround(lut(V_SCHED, K_SCHED, SCHED, v) * 1e6),
            .tau_ms = (uint32_t)lround(lut(V_SCHED, TAU_SCHED, SCHED, v) * 1000),
            .delay_ms = (uint32_t)lround(lut(V_SCHED, L_SCHED, SCHED, v) * 1000),
            .fit_r2_permille = 990,
            .uncertainty_permille = 50,
            .delay_uncertainty_ms = 50};
    }
    d.range_min_mmps = (d.point[0].velocity_mmps + d.point[1].velocity_mmps) / 2;
    d.range_max_mmps = (d.point[POINTS - 2].velocity_mmps + d.point[POINTS - 1].velocity_mmps) / 2;
    d.crc = FanCalibration_Checksum(&d);
    return d;
}

/* ------------------------------------------------------------------------ */
/* Independent reference: the Simulink controller in double precision.      */

typedef struct
{
    /* SetpointCurve.m persistent state */
    double v_start, v_target, v_current, elapsed, duration;
    /* Gain tables at the firmware breakpoints (MATLAB formula) */
    double v_bp[FAN_CAL_MAX_MODELS], kp_bp[FAN_CAL_MAX_MODELS], ki_bp[FAN_CAL_MAX_MODELS];
    unsigned n_bp;
    double ff_x[POINTS + 1], ff_y[POINTS + 1];
    /* Tustin PI: integrator output and previous integrator input */
    double integral, previous_input;
    /* Analog PI: integrator state and previous sample inputs */
    double analog_integral, prev_e, prev_kp, prev_ki, prev_tr;
    int samples;
    double u_min, u_max;
} Reference;

typedef struct
{
    double v_ref, ff, kp, ki, p, i, pi, raw, cmd, tracking_error;
} Signals;

static void reference_init(Reference *r, const FanCalibrationData *d, double v0, double u_min)
{
    memset(r, 0, sizeof(*r));
    r->v_start = r->v_target = r->v_current = v0;
    r->ff_x[0] = r->ff_y[0] = 0;
    for (unsigned i = 0; i < d->count; i++)
    {
        r->ff_x[i + 1] = d->point[i].velocity_mmps / 1000.0;
        r->ff_y[i + 1] = d->point[i].frequency_mhz / 1000.0;
    }
    r->n_bp = d->model_count;
    for (unsigned j = 0; j < d->model_count; j++)
    {
        const FanCalibrationModel *m = &d->model[j];
        const double k = m->gain_umps_per_hz / 1e6, tau = m->tau_ms / 1000.0,
                     l = m->delay_ms / 1000.0, lambda = d->lambda_ms / 1000.0;
        /* Windtunnel_parameters.m: Kp_cal = tau./(K.*(lambda+L));
         * Ti_cal = min(tau, 4.*(lambda+L)); Ki_cal = Kp_cal./Ti_cal; then
         * Kp_cal = Kp_scale.*Kp_cal; Ki_cal = Ki_scale.*Ki_cal. */
        const double kp = tau / (k * (lambda + l));
        const double ki = kp / fmin(tau, 4 * (lambda + l));
        r->v_bp[j] = (d->point[m->segment].velocity_mmps +
                      d->point[m->segment + 1].velocity_mmps) / 2 / 1000.0;
        r->kp_bp[j] = (double)FREQUENCY_MODEL_KP_SCALE * kp;
        r->ki_bp[j] = (double)FREQUENCY_MODEL_KI_SCALE * ki;
    }
    r->u_min = u_min;
    r->u_max = FREQUENCY_MAX_RUNNING_HZ;
}

/* SetpointCurve.m (PDF pages 3-4), parameters from AppConfig.h. */
static double reference_curve(Reference *r, double v_requested)
{
    v_requested = fmin(fmax(v_requested, 0.0), (double)MAX_SETPOINT);
    if (r->elapsed >= r->duration && r->v_target != v_requested)
    {
        r->v_start = r->v_current;
        r->v_target = v_requested;
        const double dv = fabs(r->v_target - r->v_start);
        const double t_acc = 1.875 * dv / SETPOINT_MAX_ACCELERATION_MPS2;
        const double t_jerk = sqrt((10.0 / sqrt(3.0)) * dv / SETPOINT_MAX_JERK_MPS3);
        r->duration = fmax(SETPOINT_TRANSITION_TIME_S, fmax(t_acc, t_jerk));
        r->elapsed = 0;
    }
    if (r->elapsed < r->duration)
    {
        r->elapsed = fmin(r->duration, r->elapsed + TS);
        if (r->duration - r->elapsed <= (double)FLT_EPSILON * r->duration)
            r->elapsed = r->duration;
        const double q = r->elapsed / r->duration;
        const double factor = q * q * q * (10.0 + q * (-15.0 + 6.0 * q));
        r->v_current = r->v_start + (r->v_target - r->v_start) * factor;
        if (r->elapsed >= r->duration)
            r->v_current = r->v_target;
    }
    return r->v_current;
}

/* dI/dt of the analog PI at fraction q of the sample interval, inputs
 * linearly interpolated between the previous and the current sample. */
static double analog_rate(const Reference *r, double q, double integral, double e, double kp,
                          double ki, double tr, double kt)
{
    const double ei = r->prev_e + q * (e - r->prev_e);
    const double kpi = r->prev_kp + q * (kp - r->prev_kp);
    const double kii = r->prev_ki + q * (ki - r->prev_ki);
    const double tri = r->prev_tr + q * (tr - r->prev_tr);
    return kii * ei + kt * (tri - kpi * ei - integral);
}

static double analog_integrate(Reference *r, double e, double kp, double ki, double tr,
                               double kt)
{
    if (!r->samples)
        return r->analog_integral; /* first sample: no previous interval */
    enum
    {
        SUBSTEPS = 100
    };
    const double dt = TS / SUBSTEPS;
    double x = r->analog_integral;
    for (int n = 0; n < SUBSTEPS; n++)
    {
        const double q0 = (double)n / SUBSTEPS, q1 = (n + 1.0) / SUBSTEPS, qm = (q0 + q1) / 2;
        const double k1 = analog_rate(r, q0, x, e, kp, ki, tr, kt);
        const double k2 = analog_rate(r, qm, x + dt / 2 * k1, e, kp, ki, tr, kt);
        const double k3 = analog_rate(r, qm, x + dt / 2 * k2, e, kp, ki, tr, kt);
        const double k4 = analog_rate(r, q1, x + dt * k3, e, kp, ki, tr, kt);
        x += dt / 6 * (k1 + 2 * k2 + 2 * k3 + k4);
    }
    return x;
}

/* One sample of the Simulink controller. Continuous PI, parallel form,
 * external gains, tracking mode with gain Kt:
 *   dI/dt = Ki e + Kt (TR - u),  u = Kp e + I,  TR = f_actual - f_ff,
 * discretised with Tustin:
 *   x[k] = Ki e[k] + Kt (TR[k] - u[k]),  I[k] = I[k-1] + Ts/2 (x[k] + x[k-1]),
 * solved for x[k] (direct feedthrough of the trapezoid). The analog
 * integral is returned in *analog_i. */
static Signals reference_step(Reference *r, double v_requested, double y, double f_actual,
                              bool track, double *analog_i)
{
    Signals s = {.v_ref = reference_curve(r, v_requested)};
    s.ff = lut(r->ff_x, r->ff_y, POINTS + 1, s.v_ref);
    s.kp = lut(r->v_bp, r->kp_bp, r->n_bp, s.v_ref);
    s.ki = lut(r->v_bp, r->ki_bp, r->n_bp, s.v_ref);
    const double e = s.v_ref - y;
    const double kt = track ? 1.0 / AUTO_TRACKING_TIME_S : 0.0;
    const double h = TS / 2;
    const double tr = f_actual - s.ff;
    const double previous = r->samples ? r->previous_input : 0.0;
    *analog_i = r->analog_integral = analog_integrate(r, e, s.kp, s.ki, tr, kt);
    r->prev_e = e, r->prev_kp = s.kp, r->prev_ki = s.ki, r->prev_tr = tr;
    const double x =
        (s.ki * e + kt * (tr - s.kp * e - r->integral - h * previous)) / (1 + kt * h);
    r->integral += h * (x + previous);
    r->previous_input = x;
    r->samples++;
    s.p = s.kp * e;
    s.i = r->integral;
    s.pi = s.p + s.i;
    s.raw = s.ff + s.pi;
    s.cmd = fmin(r->u_max, fmax(r->u_min, s.raw));
    s.tracking_error = track ? tr - s.pi : 0.0;
    return s;
}

/* ------------------------------------------------------------------------ */
/* Plant: synthetic FOPDT airspeed with the MATLAB K/tau/L, V20 ramp 10 Hz/s  */
/* (0-50 Hz in 5 s), first-order V20 response 0.05 s, 100 ms status sampling, */
/* 1/(0.1 s + 1) windspeed filter.                                            */

typedef struct
{
    double v20_hz, v20_target_hz, actual_reported_hz, airspeed, filtered;
    double history[64];
    unsigned index;
    int k;
} Plant;

static double plant_static_mps(double f)
{
    double x[POINTS + 1] = {0}, y[POINTS + 1] = {0};
    for (unsigned i = 0; i < POINTS; i++)
    {
        x[i + 1] = F_CAL[i];
        y[i + 1] = V_CAL[i];
    }
    return lut(x, y, POINTS + 1, f);
}

static void plant_step(Plant *p, double command_hz)
{
    if (p->k % 10 == 0)
        p->v20_target_hz = command_hz; /* Modbus write every 100 ms */
    const double ramp = 10.0 * TS;
    const double target = p->v20_hz + fmax(-ramp, fmin(ramp, p->v20_target_hz - p->v20_hz));
    p->v20_hz += (target - p->v20_hz) * (1 - exp(-TS / 0.05));
    if (p->k % 10 == 5)
        p->actual_reported_hz = p->v20_hz; /* status every 100 ms */
    const double delay_s = lut(V_SCHED, L_SCHED, SCHED, p->airspeed);
    const unsigned delay = (unsigned)lround(delay_s / TS);
    p->history[p->index % 64] = p->v20_hz;
    const double delayed = p->history[(p->index + 64 - delay) % 64];
    p->index++;
    const double tau = lut(V_SCHED, TAU_SCHED, SCHED, p->airspeed);
    p->airspeed += (plant_static_mps(delayed) - p->airspeed) * (1 - exp(-TS / tau));
    p->filtered += (p->airspeed - p->filtered) * (1 - exp(-TS / 0.1));
    p->k++;
}

/* ------------------------------------------------------------------------ */

typedef struct
{
    double v_ref, ff, kp, ki, p, i, pi, cmd, tracking;
} MaxDiff;

static void diff(MaxDiff *m, const Signals *s, float v_ref, const FrequencyStepOutput *o)
{
    m->v_ref = fmax(m->v_ref, fabs(s->v_ref - v_ref));
    m->ff = fmax(m->ff, fabs(s->ff - o->command.feedforward_hz));
    m->kp = fmax(m->kp, fabs(s->kp - o->gains.kp_hz_per_mps));
    m->ki = fmax(m->ki, fabs(s->ki - o->gains.ki_hz_per_m));
    m->p = fmax(m->p, fabs(s->p - o->proportional_hz));
    m->i = fmax(m->i, fabs(s->i - o->integral_hz));
    m->pi = fmax(m->pi, fabs(s->pi - o->correction_hz));
    m->cmd = fmax(m->cmd, fabs(s->cmd - o->command.frequency_hz));
    m->tracking = fmax(m->tracking, fabs(s->tracking_error - o->tracking_error_hz));
}

static void print_diff(const char *name, const MaxDiff *m)
{
    printf("%s max |Simulink - firmware|: v_ref %.2e m/s, f_ff %.2e Hz, Kp %.2e, Ki %.2e, "
           "P %.2e Hz, I %.2e Hz, f_PI %.2e Hz, tracking %.2e Hz, f_cmd %.2e Hz\n",
           name, m->v_ref, m->ff, m->kp, m->ki, m->p, m->i, m->pi, m->tracking, m->cmd);
}

/* Scenario A: start in range at steady state, identical initial state, then
 * increasing and decreasing requests inside the identified range. */
static void test_in_range_parity(const FanCalibrationData *d, const FrequencySchedule *s)
{
    const double v0 = 20.0;
    Reference ref;
    reference_init(&ref, d, v0, FREQUENCY_MIN_RUNNING_HZ);
    SetpointCurve curve;
    assert(SetpointCurve_Init(&curve, (float)v0, SETPOINT_TRANSITION_TIME_S,
                              SETPOINT_MAX_ACCELERATION_MPS2, SETPOINT_MAX_JERK_MPS3));
    FrequencyController c;
    FrequencyModel_ResetController(&c);
    float ff0;
    assert(FrequencyModel_Feedforward(s, (float)v0, &ff0));
    /* Steady state at v0: plant at the feedforward frequency, no correction.
     * The firmware engages with I = 0; the reference starts with I = 0. */
    Plant p = {.v20_hz = ff0, .v20_target_hz = ff0, .actual_reported_hz = ff0};
    p.airspeed = p.filtered = plant_static_mps(ff0);
    for (unsigned i = 0; i < 64; i++)
        p.history[i] = ff0;
    const double requests[] = {20, 30, 20, 35, 10, 25};
    MaxDiff m = {0};
    double overshoot = 0, analog_di = 0, analog_dcmd = 0;
    for (unsigned t = 0; t < sizeof(requests) / sizeof(requests[0]); t++)
    {
        for (int n = 0; n < 5000; n++)
        {
            const double y = p.filtered, actual = p.actual_reported_hz;
            float v_ref;
            const float target = FrequencyModel_LimitTarget(s, (float)requests[t]);
            assert(target == (float)requests[t]); /* all inside the range */
            assert(SetpointCurve_Step(&curve, target, (float)TS, &v_ref));
            FrequencyStepOutput o;
            assert(FrequencyModel_Step(&c, s, FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ,
                                       v_ref, (float)y, true, (float)actual, &o));
            assert(o.in_range);
            double analog_i;
            const Signals r = reference_step(&ref, requests[t], y, actual, true, &analog_i);
            diff(&m, &r, v_ref, &o);
            analog_di = fmax(analog_di, fabs(analog_i - o.integral_hz));
            const double analog_cmd =
                fmin(ref.u_max, fmax(ref.u_min, r.ff + r.p + analog_i));
            analog_dcmd = fmax(analog_dcmd, fabs(analog_cmd - o.command.frequency_hz));
            plant_step(&p, o.command.frequency_hz);
            if (t && requests[t] > requests[t - 1])
                overshoot = fmax(overshoot, p.airspeed - requests[t]);
        }
        printf("  request %4.1f m/s: airspeed %.3f m/s, f_cmd %.3f Hz\n", requests[t], p.airspeed,
               p.v20_target_hz);
        assert(fabs(p.airspeed - requests[t]) < 0.1);
    }
    print_diff("A (in range)", &m);
    printf("A overshoot on rising requests: %.3f m/s\n", overshoot);
    /* Tustin vs the analog Simulink PI on the same sampled signals. */
    printf("A max |analog - firmware (Tustin)|: I %.2e Hz, f_cmd %.2e Hz\n", analog_di,
           analog_dcmd);
    assert(analog_di < 0.01 && analog_dcmd < 0.01);
    /* Exact parity up to float rounding and the float SetpointCurve. */
    assert(m.v_ref < 1e-4 && m.ff < 1e-3 && m.kp < 1e-4 && m.ki < 1e-4);
    assert(m.p < 2e-3 && m.i < 2e-3 && m.pi < 2e-3 && m.tracking < 2e-3 && m.cmd < 2e-3);
    puts("PASS firmware equals the Tustin-discretised Simulink controller in range (reference, "
         "feedforward, Kp, Ki, P, I, tracking, command) and stays within 0.01 Hz of the analog PI");
}

/* Scenario B: 10/20/30/40 m/s from start-up and back. The firmware starts
 * RUNNING at 10 Hz, runs feedforward only below the identified range and
 * limits targets to it; the reference is the plain Simulink model started
 * from the same reference with saturation 0..50 Hz. Differences are reported,
 * not hidden; bounds only check they stay explained. */
static void test_full_sequence(const FanCalibrationData *d, const FrequencySchedule *s)
{
    float start_mps;
    assert(FrequencyModel_AirspeedAt(s, FREQUENCY_STARTUP_HZ, &start_mps));
    Reference ref;
    reference_init(&ref, d, start_mps, FREQUENCY_STOP_HZ);
    SetpointCurve curve;
    assert(SetpointCurve_Init(&curve, start_mps, SETPOINT_TRANSITION_TIME_S,
                              SETPOINT_MAX_ACCELERATION_MPS2, SETPOINT_MAX_JERK_MPS3));
    FrequencyController c;
    assert(FrequencyModel_InitializeCorrection(&c, s, start_mps, FREQUENCY_STARTUP_HZ));
    /* The V20 reached the start frequency; airspeed still lagging. */
    Plant p = {.v20_hz = 10, .v20_target_hz = 10, .actual_reported_hz = 10, .airspeed = 4,
               .filtered = 4};
    for (unsigned i = 0; i < 64; i++)
        p.history[i] = 10;
    const double requests[] = {10, 20, 30, 40, 30, 20, 10};
    MaxDiff all = {0}, engaged = {0};
    double before_limit_ref = 0;
    double max_error = 0;
    for (unsigned t = 0; t < sizeof(requests) / sizeof(requests[0]); t++)
    {
        for (int n = 0; n < 4000; n++)
        {
            const double y = p.filtered, actual = p.actual_reported_hz;
            float v_ref;
            assert(SetpointCurve_Step(&curve, FrequencyModel_LimitTarget(s, (float)requests[t]),
                                      (float)TS, &v_ref));
            FrequencyStepOutput o;
            assert(FrequencyModel_Step(&c, s, FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ,
                                       v_ref, (float)y, true, (float)actual, &o));
            assert(o.command.frequency_hz >= FREQUENCY_MIN_RUNNING_HZ &&
                   o.command.frequency_hz <= FREQUENCY_MAX_RUNNING_HZ);
            double analog_i;
            const Signals r = reference_step(&ref, requests[t], y, actual, true, &analog_i);
            diff(&all, &r, v_ref, &o);
            if (t < 3)
                before_limit_ref = fmax(before_limit_ref, fabs(r.v_ref - v_ref));
            if (o.in_range && fabs(r.v_ref - v_ref) < 1e-3)
                diff(&engaged, &r, v_ref, &o);
            plant_step(&p, o.command.frequency_hz);
        }
        const double settled = FrequencyModel_LimitTarget(s, (float)requests[t]);
        printf("  request %4.1f m/s (firmware target %.3f): airspeed %.3f m/s, f_cmd %.3f Hz\n",
               requests[t], settled, p.airspeed, p.v20_target_hz);
        max_error = fmax(max_error, fabs(p.airspeed - settled));
    }
    print_diff("B (whole sequence)", &all);
    print_diff("B (same reference, in range)", &engaged);
    printf("B largest settled error: %.4f m/s\n", max_error);
    assert(max_error < 0.1);
    /* Same quintic reference until the firmware limits the 40 m/s request to
     * the identified maximum; afterwards the segments differ in length. */
    printf("B v_ref difference before the first limited request: %.2e m/s\n", before_limit_ref);
    assert(before_limit_ref < 1e-3);
    puts("PASS full 10/20/30/40 m/s sequence: firmware settles at every (limited) target; "
         "differences to Simulink reported");
}

int main(void)
{
    const FanCalibrationData d = configuration();
    assert(FanCalibration_Validate(&d));
    static FrequencySchedule s;
    assert(FrequencyModel_BuildSchedule(&d, FREQUENCY_MAX_RUNNING_HZ, (float)TS, &s) ==
           FREQUENCY_SCHEDULE_OK);
    printf("Identified range %.3f..%.3f m/s, %u operating points\n", (double)s.min_airspeed_mps,
           (double)s.max_airspeed_mps, s.model_count);
    test_in_range_parity(&d, &s);
    test_full_sequence(&d, &s);
    puts("PASS Simulink parity suite (synthetic plant and calibration only)");
    return 0;
}
