/*
 * test_gain_schedule.c
 * Gain-scheduled frequency PI (FrequencyModel.c) with the production
 * PidController, FanCalibration validation and SetpointCurve. Covers lookup
 * and gain interpolation, breakpoints, range boundaries, no extrapolation,
 * invalid data, dimensional consistency, Tustin integration with varying
 * gains, bumpless transitions, integrator preservation, saturation,
 * anti-windup, V20 tracking delay, sensor failures and a closed-loop
 * numerical regression.
 *
 * ALL DATA HERE IS SYNTHETIC. The plant below is an invented nonlinear
 * FOPDT-like fan model for regression purposes; it is not a wind tunnel
 * measurement and proves nothing about the physical tunnel.
 *
 * Author: R.E. van Eekelen
 */

#include <assert.h>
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
    (void)n;
    (void)m;
    (void)h;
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

#define TS 0.01f
#define MAX_HZ 50.0f
#define CALIBRATION_POINTS 9
#define LAMBDA_S FREQUENCY_MODEL_LAMBDA_S /* must equal the central design value */
#define PLANT_DELAY_S 0.25f

static void near(float actual, float expected, float tolerance)
{
    if (!(fabsf(actual - expected) <= tolerance))
    {
        printf("near failed: actual=%.7g expected=%.7g tolerance=%.3g\n", (double)actual,
               (double)expected, (double)tolerance);
        assert(0);
    }
}

/* Synthetic static characteristic: v = 0.9 f - 0.004 f^2 (m/s, f in Hz). */
static double plant_static_mps(double f_hz)
{
    return 0.9 * f_hz - 0.004 * f_hz * f_hz;
}
/* Synthetic time constant, faster at higher airspeed: tau = 30 / (v + 5). */
static double plant_tau_s(double v_mps)
{
    return 30.0 / (v_mps + 5.0);
}

/* Configuration "identified" from the synthetic plant: static points every
 * 5 Hz from 10 to 50 Hz; one local model per step with the secant gain, the
 * time constant at the segment midpoint and the plant delay. */
static FanCalibrationData synthetic_configuration(void)
{
    FanCalibrationData d = {.version = FAN_CAL_SCHEDULE_VERSION,
                            .count = CALIBRATION_POINTS,
                            .model_count = CALIBRATION_POINTS - 1,
                            .lambda_ms = (uint32_t)(LAMBDA_S * 1000)};
    for (unsigned i = 0; i < CALIBRATION_POINTS; i++)
    {
        const double f = 10.0 + 5.0 * i;
        d.point[i] = (FanCalibrationPoint){(uint32_t)lround(plant_static_mps(f) * 1000),
                                           (uint32_t)lround(f * 1000)};
    }
    for (unsigned j = 0; j + 1 < CALIBRATION_POINTS; j++)
    {
        const double v0 = d.point[j].velocity_mmps / 1000.0, v1 = d.point[j + 1].velocity_mmps / 1000.0;
        const double k = (v1 - v0) / 5.0;
        d.model[j] = (FanCalibrationModel){.segment = (uint16_t)j,
                                           .gain_umps_per_hz = (uint32_t)lround(k * 1e6),
                                           .tau_ms = (uint32_t)lround(plant_tau_s(0.5 * (v0 + v1)) * 1000),
                                           .delay_ms = (uint32_t)lround(PLANT_DELAY_S * 1000),
                                           .fit_r2_permille = 990,
                                           .uncertainty_permille = 50,
                                           .delay_uncertainty_ms = 50};
    }
    d.range_min_mmps = (d.point[0].velocity_mmps + d.point[1].velocity_mmps) / 2;
    d.range_max_mmps = (d.point[CALIBRATION_POINTS - 2].velocity_mmps +
                        d.point[CALIBRATION_POINTS - 1].velocity_mmps) /
                       2;
    d.crc = FanCalibration_Checksum(&d);
    return d;
}

static FrequencySchedule schedule;

static void build(void)
{
    FanCalibrationData d = synthetic_configuration();
    assert(FanCalibration_Validate(&d));
    assert(FrequencyModel_BuildSchedule(&d, MAX_HZ, TS, &schedule) == FREQUENCY_SCHEDULE_OK);
    assert(schedule.valid && schedule.model_count == CALIBRATION_POINTS - 1);
}

static void test_build_and_validation(void)
{
    FanCalibrationData d = synthetic_configuration();
    FrequencySchedule s;
    assert(FrequencyModel_BuildSchedule(NULL, MAX_HZ, TS, &s) == FREQUENCY_SCHEDULE_NO_CALIBRATION);
    FanCalibrationData empty = {0};
    assert(FrequencyModel_BuildSchedule(&empty, MAX_HZ, TS, &s) ==
           FREQUENCY_SCHEDULE_NO_CALIBRATION);
    /* Static-only (format 1) data: no models, no automatic frequency control. */
    FanCalibrationData v1 = {.version = 1, .count = 2, .point = {{10000, 10000}, {20000, 25000}}};
    v1.crc = FanCalibration_Checksum(&v1);
    assert(FrequencyModel_BuildSchedule(&v1, MAX_HZ, TS, &s) == FREQUENCY_SCHEDULE_NO_MODELS);
    assert(!s.valid);
    /* Corrupted CRC: the ESP32 re-validates independently of the uploader. */
    FanCalibrationData bad = d;
    bad.model[3].tau_ms++;
    assert(FrequencyModel_BuildSchedule(&bad, MAX_HZ, TS, &s) == FREQUENCY_SCHEDULE_INVALID);
    assert(!s.valid);
    /* Non-monotonic static points (even with a matching CRC). */
    bad = d;
    bad.point[4].frequency_mhz = bad.point[3].frequency_mhz;
    bad.crc = FanCalibration_Checksum(&bad);
    assert(FrequencyModel_BuildSchedule(&bad, MAX_HZ, TS, &s) == FREQUENCY_SCHEDULE_INVALID);
    /* Missing identification parameter (tau zero). */
    bad = d;
    bad.model[2].tau_ms = 0;
    bad.crc = FanCalibration_Checksum(&bad);
    assert(FrequencyModel_BuildSchedule(&bad, MAX_HZ, TS, &s) == FREQUENCY_SCHEDULE_INVALID);
    /* Stored lambda different from the central FREQUENCY_MODEL_LAMBDA_S. */
    bad = d;
    bad.lambda_ms = FREQUENCY_MODEL_LAMBDA_MS / 2u;
    bad.crc = FanCalibration_Checksum(&bad);
    assert(FanCalibration_Validate(&bad));
    assert(FrequencyModel_BuildSchedule(&bad, MAX_HZ, TS, &s) == FREQUENCY_SCHEDULE_TUNING_MISMATCH &&
           !s.valid);
    /* Static point above the actuator limit. */
    assert(FrequencyModel_BuildSchedule(&d, 45.0f, TS, &s) == FREQUENCY_SCHEDULE_INVALID);
    /* Step outputs refuse an invalid schedule. */
    FrequencyController c = {0};
    FrequencyStepOutput o;
    assert(!FrequencyModel_Step(&c, &s, 0, MAX_HZ, 10, 10, true, 10, &o));
    puts("PASS schedule build: missing, static-only, CRC-corrupted, non-monotonic, missing "
         "parameter and over-limit configurations rejected");
}

static void test_lookup(void)
{
    build();
    float hz;
    /* Exact calibration breakpoints return the stored frequency. */
    for (unsigned i = 0; i < schedule.point_count; i++)
    {
        assert(FrequencyModel_Feedforward(&schedule, schedule.point_airspeed_mps[i], &hz));
        assert(hz == schedule.point_frequency_hz[i]);
    }
    /* Linear between points. */
    const float a = schedule.point_airspeed_mps[2], b = schedule.point_airspeed_mps[3];
    assert(FrequencyModel_Feedforward(&schedule, 0.5f * (a + b), &hz));
    near(hz, 0.5f * (schedule.point_frequency_hz[2] + schedule.point_frequency_hz[3]), 1e-4f);
    /* Below the first point: blend from 0 Hz. Above the last: hold. */
    assert(FrequencyModel_Feedforward(&schedule, 0, &hz) && hz == 0);
    assert(FrequencyModel_Feedforward(&schedule, 0.5f * schedule.point_airspeed_mps[0], &hz));
    near(hz, 0.5f * schedule.point_frequency_hz[0], 1e-5f);
    assert(FrequencyModel_Feedforward(&schedule, 99, &hz) && hz == schedule.point_frequency_hz[8]);
    assert(!FrequencyModel_Feedforward(&schedule, -1, &hz));
    assert(!FrequencyModel_Feedforward(&schedule, NAN, &hz));
    puts("PASS feedforward lookup: exact breakpoints, interpolation, below-first blend, "
         "above-last hold, invalid inputs");
}

static void test_gains(void)
{
    build();
    FrequencyGains g;
    /* Breakpoints return exactly the ESP32's own SIMC design. */
    for (unsigned j = 0; j < schedule.model_count; j++)
    {
        const FrequencyOperatingPoint *p = &schedule.model[j];
        const float horizon = p->model.lambda_s + p->model.delay_s;
        const float kp_base = p->model.tau_s / (p->model.gain_mps_per_hz * horizon);
        const float ti_base = fminf(p->model.tau_s, 4 * horizon);
        near(p->kp_hz_per_mps, FREQUENCY_MODEL_KP_SCALE * kp_base, 1e-5f);
        near(p->ki_hz_per_m, FREQUENCY_MODEL_KI_SCALE * kp_base / ti_base, 1e-5f);
        near(p->ti_s, p->kp_hz_per_mps / p->ki_hz_per_m, 1e-5f);
        assert(FrequencyModel_Gains(&schedule, p->airspeed_mps, &g));
        assert(g.kp_hz_per_mps == p->kp_hz_per_mps && g.ki_hz_per_m == p->ki_hz_per_m);
    }
    /* Linear interpolation of Kp and Ki; Ti = Kp / Ki. */
    const FrequencyOperatingPoint *a = &schedule.model[3], *b = &schedule.model[4];
    const float v = a->airspeed_mps + 0.25f * (b->airspeed_mps - a->airspeed_mps);
    assert(FrequencyModel_Gains(&schedule, v, &g));
    near(g.kp_hz_per_mps, a->kp_hz_per_mps + 0.25f * (b->kp_hz_per_mps - a->kp_hz_per_mps), 1e-4f);
    near(g.ki_hz_per_m, a->ki_hz_per_m + 0.25f * (b->ki_hz_per_m - a->ki_hz_per_m), 1e-4f);
    near(g.ti_s, g.kp_hz_per_mps / g.ki_hz_per_m, 1e-5f);
    /* Clipped extrapolation (Simulink 1-D lookup tables): outside the first and
     * last operating point the end values hold, never extrapolated. */
    const FrequencyOperatingPoint *first = &schedule.model[0];
    const FrequencyOperatingPoint *last = &schedule.model[schedule.model_count - 1];
    assert(FrequencyModel_Gains(&schedule, 0, &g) && g.kp_hz_per_mps == first->kp_hz_per_mps &&
           g.ki_hz_per_m == first->ki_hz_per_m);
    assert(FrequencyModel_Gains(&schedule, nextafterf(schedule.min_airspeed_mps, 0), &g) &&
           g.kp_hz_per_mps == first->kp_hz_per_mps);
    assert(FrequencyModel_Gains(&schedule, 100, &g) && g.kp_hz_per_mps == last->kp_hz_per_mps &&
           g.ki_hz_per_m == last->ki_hz_per_m);
    assert(!FrequencyModel_Gains(&schedule, NAN, &g));
    assert(!FrequencyModel_Gains(&schedule, -1, &g));
    /* Gains are continuous: no jump anywhere in the range. */
    FrequencyGains previous;
    assert(FrequencyModel_Gains(&schedule, schedule.min_airspeed_mps, &previous));
    for (float x = schedule.min_airspeed_mps; x <= schedule.max_airspeed_mps; x += 0.001f)
    {
        assert(FrequencyModel_Gains(&schedule, x, &g));
        assert(fabsf(g.kp_hz_per_mps - previous.kp_hz_per_mps) < 0.002f);
        assert(fabsf(g.ki_hz_per_m - previous.ki_hz_per_m) < 0.002f);
        previous = g;
    }
    /* Target limiting: 0 stays 0, everything else inside the validated range. */
    /* Below the calibrated range, including 0 and non-finite requests, the
     * effective setpoint is the lowest calibrated operating point: continuous
     * running below it (and below FREQUENCY_MIN_RUNNING_HZ) is not allowed. */
    assert(FrequencyModel_LimitTarget(&schedule, 0) == schedule.min_airspeed_mps);
    assert(FrequencyModel_LimitTarget(&schedule, NAN) == schedule.min_airspeed_mps);
    assert(FrequencyModel_LimitTarget(&schedule, 1) == schedule.min_airspeed_mps);
    assert(FrequencyModel_LimitTarget(&schedule, 40) == schedule.max_airspeed_mps);
    assert(FrequencyModel_LimitTarget(&schedule, 20) == 20);
    puts("PASS gain schedule: SIMC at breakpoints, Kp/Ki interpolation, continuity, inclusive "
         "range, clipped extrapolation, target limiting");
}

static void test_dimensions(void)
{
    /* Kp [Hz/(m/s)] = tau [s] / (K [(m/s)/Hz] (lambda + L) [s]). Scaling all
     * times by c leaves Kp unchanged and scales Ti by c; doubling K halves Kp. */
    FrequencyModel m = {.gain_mps_per_hz = 0.7f, .tau_s = 2.5f, .delay_s = 0.3f, .lambda_s = 1.2f};
    PidControllerParameters base, scaled, gain;
    assert(FrequencyModel_Design(&m, TS, &base));
    FrequencyModel m2 = {m.gain_mps_per_hz, 3 * m.tau_s, 3 * m.delay_s, 3 * m.lambda_s};
    assert(FrequencyModel_Design(&m2, TS, &scaled));
    near(scaled.kp, base.kp, 1e-5f);
    near(scaled.ti_s, 3 * base.ti_s, 1e-5f);
    FrequencyModel m3 = {2 * m.gain_mps_per_hz, m.tau_s, m.delay_s, m.lambda_s};
    assert(FrequencyModel_Design(&m3, TS, &gain));
    near(gain.kp, 0.5f * base.kp, 1e-5f);
    /* A constant 1 m/s error for 1 s integrates Ki * 1 m * ... = Ki [Hz/m] * 1 [m] Hz. */
    PidController pid;
    PidControllerOutput o;
    assert(PidController_Init(&pid, &base));
    for (int n = 0; n <= 100; n++)
        assert(PidController_Step(&pid, 11, 10, &o));
    near(o.proportional, base.kp * 1.0f, 1e-5f);                   /* Hz */
    near(o.integral, base.kp / base.ti_s * 1.0f * 1.0f, 1e-4f);     /* Hz */
    puts("PASS dimensional consistency: Kp Hz/(m/s), Ki Hz/m, Ti s, PI correction Hz");
}

static void test_varying_gain_tustin(void)
{
    /* Integral with gains that change every step equals the independent sum
     * of Ki_k Ts / 2 (e_k + e_k-1); UpdateParameters never resets it. */
    PidControllerParameters p = {.kp = 1, .ti_s = 2, .sample_s = TS, .mode = PID_CONTROLLER_PI};
    PidController pid;
    PidControllerOutput o;
    assert(PidController_Init(&pid, &p));
    double expected = 0, previous_error = 0;
    for (int n = 0; n < 2000; n++)
    {
        p.kp = 1.0f + 0.5f * sinf(0.01f * n);
        p.ti_s = 2.0f + cosf(0.013f * n);
        assert(PidController_UpdateParameters(&pid, &p));
        const float error = 0.3f * sinf(0.02f * n) + 0.1f;
        assert(PidController_Step(&pid, error, 0, &o));
        if (n)
            expected += (double)p.kp / p.ti_s * TS / 2 * (error + previous_error);
        previous_error = error;
        near(o.integral, (float)expected, 1e-4f);
        near(o.proportional, p.kp * error, 1e-6f);
    }
    /* Mode or sample-time changes are refused (they need an explicit Init). */
    PidControllerParameters other = p;
    other.sample_s = 0.02f;
    assert(!PidController_UpdateParameters(&pid, &other));
    other = p;
    other.mode = PID_CONTROLLER_P;
    assert(!PidController_UpdateParameters(&pid, &other));
    const float kept = pid.integral;
    p.kp = 5;
    assert(PidController_UpdateParameters(&pid, &p) && pid.integral == kept);
    /* Legacy SetParameters still resets (unchanged behaviour). */
    assert(PidController_SetParameters(&pid, &p) && pid.integral == 0);
    /* Bumpless transfer: SetIntegral sets the stored contribution and starts a
     * new error history (no Tustin increment on the next step). */
    assert(PidController_SetIntegral(&pid, 3.5f));
    assert(PidController_Step(&pid, 1, 0, &o));
    near(o.integral, 3.5f, 0);
    near(o.value, 5 * 1 + 3.5f, 1e-6f);
    assert(!PidController_SetIntegral(&pid, NAN));
    puts("PASS Tustin integration with varying gains, integrator preservation, refused "
         "mode/sample changes, legacy reset, bumpless SetIntegral");
}

/* [Hz] Command limits passed to FrequencyModel_Step. The model-level tests use
 * the full actuator range [0, MAX_HZ]; the RUNNING-limit tests narrow them to
 * [FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ] as ControlTask does. */
static float step_min_hz = 0, step_max_hz = MAX_HZ;

/* Drives FrequencyModel_Step with a given reference and measurement. */
static FrequencyStepOutput step(FrequencyController *c, float r, float y, bool fresh,
                                float actual_hz)
{
    FrequencyStepOutput o;
    assert(FrequencyModel_Step(c, &schedule, step_min_hz, step_max_hz, r, y, fresh, actual_hz, &o));
    return o;
}

static void test_bumpless_crossing(void)
{
    build();
    FrequencyController c;
    FrequencyModel_ResetController(&c);
    /* Slow ramp across every breakpoint with a small constant error and an
     * ideally tracking drive: the command and the PI correction are
     * continuous and the integral keeps growing (no reset). */
    const float lo = schedule.min_airspeed_mps, hi = schedule.max_airspeed_mps;
    FrequencyStepOutput o = step(&c, lo, lo - 0.02f, false, 0), previous = o;
    float previous_integral = c.integral_hz;
    unsigned crossings = 0;
    for (float r = lo; r <= hi; r += 0.005f)
    {
        o = step(&c, r, r - 0.02f, false, 0);
        assert(o.in_range && fabsf(o.tracking_error_hz) < 1e-6f); /* unsaturated: TR = f_PI */
        assert(fabsf(o.command.frequency_hz - previous.command.frequency_hz) < 0.02f);
        assert(fabsf(o.correction_hz - previous.correction_hz) < 0.002f);
        assert(c.integral_hz > previous_integral);
        for (unsigned j = 1; j + 1 < schedule.model_count; j++)
            if (previous.scheduling_airspeed_mps < schedule.model[j].airspeed_mps &&
                r >= schedule.model[j].airspeed_mps)
                crossings++;
        previous_integral = c.integral_hz;
        previous = o;
    }
    assert(crossings == schedule.model_count - 2);
    puts("PASS bumpless gain transitions across all scheduling breakpoints, continuous "
         "integral without resets");
}

static void test_engage_and_fade(void)
{
    build();
    FrequencyController c;
    FrequencyModel_ResetController(&c);
    const float lo = schedule.min_airspeed_mps;
    /* Start from rest: below the range there is no feedback at all. */
    FrequencyStepOutput o = step(&c, 0, 0, true, 0), previous = o;
    assert(!o.in_range && o.correction_hz == 0 && o.command.frequency_hz == 0);
    float max_jump = 0;
    /* Ramp up through the range boundary with a lagging measurement (2 m/s
     * behind): engagement must not jump the command. */
    for (float r = 0; r < lo + 3; r += 0.02f)
    {
        o = step(&c, r, fmaxf(0, r - 2), false, 0);
        if (r < lo)
            assert(!o.in_range && o.correction_hz == 0 && o.gains.kp_hz_per_mps == 0);
        max_jump = fmaxf(max_jump, fabsf(o.command.frequency_hz - previous.command.frequency_hz));
        previous = o;
    }
    assert(o.in_range && o.correction_hz > 0);
    /* Hold in range with an error until a sizeable positive correction exists. */
    for (int n = 0; n < 300; n++)
        o = step(&c, lo + 3, lo + 1, false, 0);
    /* Error back to zero (a measurement step, not a scheduling event). */
    o = step(&c, lo + 3, lo + 3, false, 0);
    const float held = o.correction_hz;
    assert(held > 0.5f);
    previous = o;
    /* Ramp down to 0: the correction is held at the boundary, fades
     * monotonically and reaches exactly 0 at 0 m/s, never re-growing. */
    float previous_correction = held;
    for (float r = lo + 3; r >= 0; r -= 0.02f)
    {
        o = step(&c, r, r, false, 0);
        max_jump = fmaxf(max_jump, fabsf(o.command.frequency_hz - previous.command.frequency_hz));
        if (!o.in_range)
            assert(o.correction_hz <= previous_correction + 1e-6f);
        previous_correction = o.correction_hz;
        previous = o;
    }
    o = step(&c, 0, 0, false, 0);
    assert(o.correction_hz == 0 && o.command.frequency_hz == 0);
    /* Going back up below the range does not resurrect the old correction. */
    o = step(&c, 0.5f * lo, 0.5f * lo, false, 0);
    assert(o.correction_hz == 0);
    /* Each 10 ms step moved the command by at most the feedforward slope over
     * one step plus the PI change: no frequency jump at (dis)engagement. */
    printf("Largest command change per 10 ms during engage/fade: %.4f Hz\n", (double)max_jump);
    assert(max_jump < 0.15f);
    puts("PASS feedforward-only below range, bumpless engagement, monotone fade to zero, no "
         "frequency jumps");
}

static void test_saturation_and_tracking(void)
{
    build();
    FrequencyController c;
    FrequencyModel_ResetController(&c);
    const float r = schedule.max_airspeed_mps;
    const float kt = 1.0f / AUTO_TRACKING_TIME_S;
    /* Unreachable airspeed, drive at the 50 Hz limit: the tracking term holds
     * f_ff + f_PI at the actual frequency instead of winding up. Equilibrium
     * of dI/dt = Ki e + Kt (f_actual - f_raw) is f_raw = f_actual + Ki e / Kt. */
    FrequencyStepOutput o = step(&c, r, 0.5f * r, true, MAX_HZ);
    for (int n = 0; n < 5000; n++)
        o = step(&c, r, 0.5f * r, true, MAX_HZ);
    const float equilibrium = MAX_HZ + o.gains.ki_hz_per_m * o.error_mps / kt;
    printf("Saturated: f_raw %.4f Hz, tracking equilibrium %.4f Hz\n",
           (double)o.command.requested_frequency_hz, (double)equilibrium);
    near(o.command.requested_frequency_hz, equilibrium, 0.01f);
    assert(o.command.saturated && o.command.frequency_hz == MAX_HZ);
    assert(o.tracking_source == FREQUENCY_TRACKING_ACTUAL && o.tracking_error_hz < 0);
    /* Bounded integral: 5000 more cycles change it by (almost) nothing. */
    const float settled = c.integral_hz;
    for (int n = 0; n < 5000; n++)
        o = step(&c, r, 0.5f * r, true, MAX_HZ);
    near(c.integral_hz, settled, 1e-3f);
    /* Recovery: once the airspeed is reached the command leaves saturation
     * quickly instead of unwinding a large integral. */
    int steps = 0;
    do
    {
        o = step(&c, r, r + 0.2f, true, MAX_HZ);
        steps++;
    } while (o.command.saturated && steps < 1000);
    printf("Upper saturation recovery: %d cycles\n", steps);
    /* The excess f_raw - 50 Hz = Ki e Tt (here about 21 Hz for a 19 m/s
     * error) decays with the PI dynamics once e changes sign: bounded by the
     * tracking time Tt, a few seconds, not by the saturation duration. */
    assert(steps < 600);
    /* Lower saturation: RUNNING band 10..50 Hz, airspeed far above the
     * reference near the bottom of the range, V20 at 10 Hz. */
    FrequencyModel_ResetController(&c);
    step_min_hz = FREQUENCY_MIN_RUNNING_HZ;
    const float lo = schedule.min_airspeed_mps;
    for (int n = 0; n < 5000; n++)
        o = step(&c, lo, lo + 5, true, FREQUENCY_MIN_RUNNING_HZ);
    assert(o.command.saturated && o.command.frequency_hz == FREQUENCY_MIN_RUNNING_HZ);
    near(o.command.requested_frequency_hz,
         FREQUENCY_MIN_RUNNING_HZ + o.gains.ki_hz_per_m * o.error_mps / kt, 0.01f);
    step_min_hz = 0;
    /* Tustin, no unit delay: the tracking signal of a sample is f_actual -
     * f_ff of the same sample, from the first sample after a reset on. */
    FrequencyModel_ResetController(&c);
    const float mid = 20;
    o = step(&c, mid, mid, true, 23);
    assert(o.tracking_source == FREQUENCY_TRACKING_ACTUAL);
    near(o.tracking_signal_hz, 23 - o.command.feedforward_hz, 1e-5f);
    near(o.tracking_rate_hz_per_s, kt * (o.tracking_signal_hz - o.correction_hz), 1e-5f);
    /* One Tustin step from I = S = 0, e = 0: I = h Kt TR / (1 + h Kt). */
    const float h = 0.5f * schedule.sample_s;
    near(o.integral_hz, h * kt * o.tracking_signal_hz / (1 + h * kt), 1e-6f);
    o = step(&c, mid, mid, true, 30);
    near(o.tracking_signal_hz, 30 - o.command.feedforward_hz, 1e-5f);
    /* Stale or invalid feedback: the limited command of the same sample is
     * tracked (saturation-only fallback); unsaturated that is f_PI itself. */
    o = step(&c, mid, mid, false, 1000);
    assert(o.tracking_source == FREQUENCY_TRACKING_COMMAND);
    assert(!o.command.saturated && o.tracking_error_hz == 0 && o.tracking_rate_hz_per_s == 0);
    o = step(&c, mid, mid, true, NAN);
    assert(o.tracking_source == FREQUENCY_TRACKING_COMMAND);
    o = step(&c, mid, mid, true, -1);
    assert(o.tracking_source == FREQUENCY_TRACKING_COMMAND);
    /* Saturated fallback: TR = limit - f_ff and the solution stays saturated
     * at that limit (consistent implicit solution). */
    FrequencyModel_ResetController(&c);
    for (int n = 0; n < 3000; n++)
        o = step(&c, mid, 0.5f * mid, false, 0);
    assert(o.command.saturated && o.command.frequency_hz == MAX_HZ);
    near(o.tracking_signal_hz, MAX_HZ - o.command.feedforward_hz, 1e-4f);
    assert(o.command.requested_frequency_hz > MAX_HZ);
    near(o.command.requested_frequency_hz, MAX_HZ + o.gains.ki_hz_per_m * o.error_mps / kt, 0.01f);
    /* Sensor failure: non-finite or negative measurement is refused. */
    FrequencyStepOutput dummy;
    assert(!FrequencyModel_Step(&c, &schedule, 0, MAX_HZ, mid, NAN, true, 10, &dummy));
    assert(!FrequencyModel_Step(&c, &schedule, 0, MAX_HZ, mid, -1, true, 10, &dummy));
    assert(!FrequencyModel_Step(&c, &schedule, 0, MAX_HZ, INFINITY, 10, true, 10, &dummy));
    puts("PASS tracking anti-windup at upper and lower saturation (bounded integral, fast "
         "recovery), Tustin tracking of the same sample, stale/invalid feedback fallback, invalid "
         "Pitot values refused");
}

/* Closed-loop regression on the synthetic nonlinear plant with a ramp-limited,
 * delayed V20 (100 ms write and status periods), 0.25 s plant dead time and
 * deterministic measurement noise. */
typedef struct
{
    double max_error_steady_mps, max_overshoot_mps, max_command_step_hz;
    unsigned tracking_steps;
} RegressionResult;

static RegressionResult closed_loop(const float *targets, unsigned target_count, double hold_s)
{
    build();
    FrequencyController c;
    FrequencyModel_ResetController(&c);
    SetpointCurve curve;
    assert(SetpointCurve_Init(&curve, 0, 5.0f, 2.0f, 2.0f));
    enum { DELAY_STEPS = (int)(PLANT_DELAY_S / TS + 0.5f), HISTORY = DELAY_STEPS + 1 };
    double airspeed = 0, v20_hz = 0, v20_target_hz = 0, reported_hz = 0;
    double history[HISTORY] = {0};
    unsigned history_index = 0;
    uint32_t noise_state = 12345;
    RegressionResult result = {0};
    double previous_command = 0;
    const int steps_per_target = (int)(hold_s / TS);
    for (unsigned t = 0; t < target_count; t++)
    {
        for (int n = 0; n < steps_per_target; n++)
        {
            const int k = (int)(t * steps_per_target + n);
            float reference;
            assert(SetpointCurve_Step(&curve, FrequencyModel_LimitTarget(&schedule, targets[t]),
                                      TS, &reference));
            noise_state = noise_state * 1664525u + 1013904223u;
            const double noise = 0.03 * ((double)(noise_state >> 8) / (1 << 24) - 0.5);
            const float measured = (float)fmax(0, airspeed + noise);
            FrequencyStepOutput o =
                step(&c, reference, measured, true, (float)reported_hz);
            result.tracking_steps += fabsf(o.tracking_error_hz) > 0.05f;
            const double command = o.command.frequency_hz;
            result.max_command_step_hz =
                fmax(result.max_command_step_hz, fabs(command - previous_command));
            previous_command = command;
            /* V20: command written every 100 ms, ramp 10 Hz/s, status every 100 ms. */
            if (k % 10 == 0)
                v20_target_hz = command;
            const double ramp = 10.0 * TS;
            v20_hz += fmax(-ramp, fmin(ramp, v20_target_hz - v20_hz));
            if (k % 10 == 5)
                reported_hz = v20_hz;
            /* Plant: dead time on the input, then first-order nonlinear lag. */
            history[history_index] = v20_hz;
            history_index = (history_index + 1) % HISTORY;
            const double delayed_hz = history[history_index];
            const double equilibrium = plant_static_mps(delayed_hz);
            airspeed += (equilibrium - airspeed) * (1 - exp(-TS / plant_tau_s(airspeed)));
            const double target = FrequencyModel_LimitTarget(&schedule, targets[t]);
            const bool rising = t == 0 || target > FrequencyModel_LimitTarget(&schedule, targets[t - 1]);
            if (rising && airspeed - target > result.max_overshoot_mps)
                result.max_overshoot_mps = airspeed - target;
            if (n > steps_per_target - 300) /* last 3 s of each plateau */
                result.max_error_steady_mps =
                    fmax(result.max_error_steady_mps, fabs(airspeed - target));
        }
    }
    return result;
}

static void test_closed_loop_regression(void)
{
    const float targets[] = {12, 20, 33, 25, 9};
    const RegressionResult r = closed_loop(targets, 5, 40.0);
    printf("Closed loop (synthetic plant): steady error %.4f m/s, overshoot %.4f m/s, largest "
           "command step %.4f Hz, tracking active %u steps\n",
           r.max_error_steady_mps, r.max_overshoot_mps, r.max_command_step_hz,
           r.tracking_steps);
    /* Regression bounds for THIS synthetic plant only (not tunnel limits). */
    assert(r.max_error_steady_mps < 0.1);
    /* Baseline 1.15 m/s on the 20->33 m/s step with the Simulink tuning
     * (lambda 2 s, Ki scale 1.5, tracking Tt 1 s); it was 0.53 m/s with
     * lambda 1 s, unscaled gains and conditional integration. This synthetic
     * plant is NOT the Simulink plant: see test_simulink_parity.c. */
    assert(r.max_overshoot_mps < 1.3);
    assert(r.max_command_step_hz < 0.5);
    assert(r.tracking_steps > 0); /* The V20 lag is really exercised. */
    /* A request of 0 m/s while running settles at the lowest calibrated
     * operating point (continuous running below it is not allowed). */
    const float down[] = {15, 0};
    const RegressionResult z = closed_loop(down, 2, 30.0);
    assert(z.max_command_step_hz < 0.5 && z.max_error_steady_mps < 0.1);
    puts("PASS closed-loop numerical regression on a synthetic nonlinear plant with V20 ramp "
         "and communication delays");
}

/* STARTING -> RUNNING handover and RUNNING limits on the synthetic plant: the
 * drive accelerates to FREQUENCY_STARTUP_HZ on its own ramp, the correction is
 * initialised so the first controlled command continues that frequency
 * (bumpless), and every RUNNING command stays inside
 * [FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ]. */
static void test_running_limits_and_startup_handover(void)
{
    build();
    FrequencyController c;
    FrequencyModel_ResetController(&c);
    const double ramp_hz_per_s = 5.0; /* V20Simulation default (P1120 unknown) */
    double airspeed = 0, v20_hz = 0, reported_hz = 0;
    int k = 0;
    /* STARTING: the state machine commands FREQUENCY_STARTUP_HZ, no PI. */
    while (!(reported_hz >= FREQUENCY_MIN_RUNNING_HZ - STARTUP_FREQUENCY_TOLERANCE_HZ))
    {
        v20_hz += fmax(-ramp_hz_per_s * TS, fmin(ramp_hz_per_s * TS, FREQUENCY_STARTUP_HZ - v20_hz));
        if (k % 10 == 5)
            reported_hz = v20_hz;
        airspeed += (plant_static_mps(v20_hz) - airspeed) * (1 - exp(-TS / plant_tau_s(airspeed)));
        assert(++k < (int)(STARTUP_FREQUENCY_TIMEOUT_MS / 1000.0f / TS));
    }
    /* Handover at RUNNING entry. */
    step_min_hz = FREQUENCY_MIN_RUNNING_HZ;
    step_max_hz = FREQUENCY_MAX_RUNNING_HZ;
    /* As ControlTask: the reference starts at the steady airspeed of the start
     * frequency, while the measured airspeed still lags behind it. */
    float start_mps;
    assert(FrequencyModel_AirspeedAt(&schedule, FREQUENCY_STARTUP_HZ, &start_mps));
    float start_ff_hz;
    assert(FrequencyModel_Feedforward(&schedule, start_mps, &start_ff_hz));
    near(start_ff_hz, FREQUENCY_STARTUP_HZ, 1e-4f); /* exact inverse */
    assert(airspeed < start_mps);                     /* the lag is really exercised */
    assert(FrequencyModel_InitializeCorrection(&c, &schedule, start_mps, FREQUENCY_STARTUP_HZ));
    near(c.correction_hz, 0, 1e-4f);
    SetpointCurve curve;
    assert(SetpointCurve_Init(&curve, start_mps, 5.0f, 2.0f, 2.0f));
    FrequencyStepOutput o = step(&c, start_mps, (float)airspeed, true, (float)reported_hz);
    near(o.command.frequency_hz, FREQUENCY_STARTUP_HZ, 0.01f);
    /* Requests: 20 m/s, 2 m/s (below range, limited to the lowest calibrated
     * point), 60 m/s (above range, limited to the highest), back to 20. */
    const float targets[] = {20, 2, 60, 20};
    double previous = o.command.frequency_hz, max_step = 0, max_overshoot = 0;
    for (unsigned t = 0; t < 4; t++)
    {
        const float target = FrequencyModel_LimitTarget(&schedule, targets[t]);
        assert(target >= schedule.min_airspeed_mps && target <= schedule.max_airspeed_mps);
        for (int n = 0; n < 4000; n++, k++)
        {
            float reference;
            assert(SetpointCurve_Step(&curve, target, TS, &reference));
            o = step(&c, reference, (float)airspeed, true, (float)reported_hz);
            assert(o.command.frequency_hz >= FREQUENCY_MIN_RUNNING_HZ &&
                   o.command.frequency_hz <= FREQUENCY_MAX_RUNNING_HZ);
            max_step = fmax(max_step, fabs(o.command.frequency_hz - previous));
            previous = o.command.frequency_hz;
            v20_hz += fmax(-ramp_hz_per_s * TS,
                           fmin(ramp_hz_per_s * TS, o.command.frequency_hz - v20_hz));
            if (k % 10 == 5)
                reported_hz = v20_hz;
            airspeed +=
                (plant_static_mps(v20_hz) - airspeed) * (1 - exp(-TS / plant_tau_s(airspeed)));
            if (t == 0 || t == 2) /* rising transitions */
                max_overshoot = fmax(max_overshoot, airspeed - target);
        }
        assert(fabs(airspeed - target) < 0.1);
    }
    printf("Start handover: largest command step %.4f Hz, overshoot %.4f m/s\n", max_step,
           max_overshoot);
    assert(max_step < 0.5);
    assert(max_overshoot < 1.3); /* acceleration-ramp anti-windup; baseline 1.00 m/s (was 0.21) */
    step_min_hz = 0;
    step_max_hz = MAX_HZ;
    puts("PASS bumpless STARTING->RUNNING handover at the startup frequency, RUNNING limits "
         "10-50 Hz, below/above-range requests limited, ramp-lag anti-windup");
}

int main(void)
{
    test_build_and_validation();
    test_lookup();
    test_gains();
    test_dimensions();
    test_varying_gain_tustin();
    test_bumpless_crossing();
    test_engage_and_fade();
    test_saturation_and_tracking();
    test_closed_loop_regression();
    test_running_limits_and_startup_handover();
    puts("PASS gain-scheduled frequency PI suite (synthetic data only)");
    return 0;
}
