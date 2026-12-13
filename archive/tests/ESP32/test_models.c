#include "TorqueModel.h"
#include "FrequencyModel.h"
#include "AppConfig.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

int main(void)
{
    const TorqueModel m = {.inertia_kgm2 = 0.3f,
                           .slip_gain_nm_per_rad_s = 1,
                           .load_coeff_nm_per_rad_s2 = 0.001f,
                           .pole_pairs = 2,
                           .nominal_air_omega_gain = 0.25f,
                           .max_command_hz = 50};
    TorqueModelResult t;
    assert(TorqueModel_Command(&m, 20, 20, 1, 0, false, 0, &t));
    assert(fabsf(t.total_torque_nm - 7.6f) < 0.0001f); /* legacy diagnostic vector */
    assert(TorqueModel_Command(&m, 20, 20, 1, 2, false, 0, &t));
    assert(fabsf(t.feedforward_torque_nm - 1.2f) < 0.0001f);
    assert(fabsf(t.load_torque_nm - 6.4f) < 0.0001f);
    assert(fabsf(t.total_torque_nm - 9.6f) < 0.0001f);
    assert(fabsf(t.frequency_hz - (80 + 9.6f) / 3.14159265359f) < 0.0001f);
    assert(TorqueModel_Command(&m, 20, 20, 1, 2, true, 20, &t));
    assert(fabsf(t.frequency_hz - (20 + 3.2f / 3.14159265359f)) < 0.0001f);
    assert(TorqueModel_Command(&m, 20, 20, 1, 1000, true, 20, &t));
    assert(t.frequency_hz == 50 && t.saturated);
    assert(TorqueModel_RejectIntegration(&t, 50, 1, false, 0));
    assert(!TorqueModel_RejectIntegration(&t, 50, -1, false, 0));
    FrequencyModel f = {.gain_mps_per_hz = 0.8f, .tau_s = 2, .delay_s = 0.2f, .lambda_s = 0.8f};
    PidControllerParameters p;
    assert(FrequencyModel_Design(&f, 0.01f, &p));
    assert(fabsf(p.kp - 2.5f) < 0.0001f && p.ti_s == 2 && p.mode == PID_CONTROLLER_PI);
    f.gain_mps_per_hz = 0;
    assert(!FrequencyModel_Design(&f, 0.01f, &p));
    f.gain_mps_per_hz = 0.8f;
    FrequencyModelOutput o;
    assert(!FrequencyModel_Command(0, 50, NAN, 0, &o));
    assert(!FrequencyModel_Command(0, 50, 51, 0, &o));
    assert(!FrequencyModel_Command(0, 50, 20, INFINITY, &o));
    p = (PidControllerParameters){.kp = 2, .ti_s = 1, .sample_s = 0.01f, .mode = PID_CONTROLLER_PI};
    PidController c;
    PidControllerOutput r;
    assert(PidController_Init(&c, &p));
    for (int n = 0; n < 10000; n++)
    {
        assert(PidController_Step(&c, 10, 0, &r));
        assert(FrequencyModel_Command(0, 50, 40, r.value, &o));
        if (FrequencyModel_RejectIntegration(&o, r.integral_increment, false, 0))
        {
            assert(PidController_RejectLatestIntegration(&c, &r));
            assert(FrequencyModel_Command(0, 50, 40, r.value, &o));
        }
        /* Regression: subtracting from the clamped 50 would give 49.8. */
        assert(o.frequency_hz == 50);
        assert(c.integral == 0);
    }
    assert(PidController_Step(&c, 0, 1, &r));
    assert(FrequencyModel_Command(0, 50, 40, r.value, &o));
    assert(o.frequency_hz < 40); /* immediate recovery after prolonged saturation */
    assert(FrequencyModel_Command(0, 50, 20, 1, &o));
    assert(!FrequencyModel_RejectIntegration(&o, 1, false, 0));
    assert(FrequencyModel_RejectIntegration(&o, 1, true, 0));
    assert(!FrequencyModel_RejectIntegration(&o, -1, true, 0));
    assert(FrequencyModel_Command(0, 50, 0, -100, &o));
    assert(o.frequency_hz == 0);
    /* RUNNING limits [FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ]. */
    assert(!FrequencyModel_Command(20, 10, 5, 0, &o));
    assert(FrequencyModel_Command(FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ, 12, -7, &o));
    assert(o.frequency_hz == FREQUENCY_MIN_RUNNING_HZ && o.requested_frequency_hz == 5 &&
           o.saturated);
    assert(FrequencyModel_RejectIntegration(&o, -1, false, 0));  /* lower saturation */
    assert(!FrequencyModel_RejectIntegration(&o, 1, false, 0));
    assert(fabsf(FrequencyModel_TrackingError(&o, false, 0) - (5 - AUTO_TRACKING_TOLERANCE_HZ)) <
           1e-5f);
    assert(FrequencyModel_Command(FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ, 40, 15, &o));
    assert(o.frequency_hz == FREQUENCY_MAX_RUNNING_HZ && o.requested_frequency_hz == 55 &&
           o.saturated);
    assert(FrequencyModel_RejectIntegration(&o, 1, false, 0));  /* upper saturation */
    assert(fabsf(FrequencyModel_TrackingError(&o, false, 0) + (5 - AUTO_TRACKING_TOLERANCE_HZ)) <
           1e-5f);
    /* Fresh V20 feedback lagging on the acceleration ramp drives tracking. */
    assert(FrequencyModel_Command(FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ, 30, 0, &o));
    assert(FrequencyModel_TrackingError(&o, true, 30.1f) == 0); /* deadband */
    assert(fabsf(FrequencyModel_TrackingError(&o, true, 25) + (5 - AUTO_TRACKING_TOLERANCE_HZ)) <
           1e-5f);
    /* Stale or invalid feedback falls back to the limited command (no error). */
    assert(FrequencyModel_TrackingError(&o, false, 25) == 0);
    assert(FrequencyModel_TrackingError(&o, true, NAN) == 0);
    assert(FrequencyModel_TrackingError(&o, true, -1) == 0);
    assert(FrequencyModel_TrackingError(NULL, true, 25) == 0);
    /* Torque path honours the same lower running limit. */
    TorqueModel lm = m;
    lm.min_command_hz = FREQUENCY_MIN_RUNNING_HZ;
    assert(TorqueModel_Command(&lm, 0, 0, 0, -1000, true, 0, &t));
    assert(t.frequency_hz == FREQUENCY_MIN_RUNNING_HZ && t.saturated);
    assert(TorqueModel_RejectIntegration(&t, 50, -1, false, 0));
    lm.min_command_hz = 60;
    assert(!TorqueModel_Command(&lm, 20, 20, 1, 0, true, 20, &t));
    puts("PASS single torque acceleration/load/correction, calibrated replacement, SIMC, invalid "
         "calibration, fresh tracking, saturation recomputation, 10000-cycle recovery, running "
         "limits and back-calculation tracking error");
    return 0;
}
