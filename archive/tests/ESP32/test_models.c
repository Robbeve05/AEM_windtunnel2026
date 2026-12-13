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
    /* SIMC design with the central tuning scales, each applied exactly once:
     * Kp = KP_SCALE tau/(K(lambda+L)), Ki = KI_SCALE Kp_base/min(tau, 4(lambda+L)). */
    FrequencyModel f = {.gain_mps_per_hz = 0.8f, .tau_s = 2, .delay_s = 0.2f, .lambda_s = 0.8f};
    PidControllerParameters p;
    assert(FrequencyModel_Design(&f, 0.01f, &p));
    assert(fabsf(p.kp - FREQUENCY_MODEL_KP_SCALE * 2.5f) < 0.0001f && p.mode == PID_CONTROLLER_PI);
    assert(fabsf(p.kp / p.ti_s - FREQUENCY_MODEL_KI_SCALE * 2.5f / 2.0f) < 0.0001f);
    f.gain_mps_per_hz = 0;
    assert(!FrequencyModel_Design(&f, 0.01f, &p));
    /* Parity with Windtunnel_parameters.m (section 18 and CONTROLLER TUNING):
     * v_sched = [10 20 30 40], K = [0.65 0.80 0.85 0.90], tau = [4.5 3.8 3.2 2.8],
     * L = [0.4 0.4 0.5 0.5], lambda = 2, Kp_scale = 1, Ki_scale = 1.5. */
    {
        const double k[] = {0.65, 0.80, 0.85, 0.90}, tau[] = {4.5, 3.8, 3.2, 2.8},
                     l[] = {0.4, 0.4, 0.5, 0.5};
        for (unsigned n = 0; n < 4; n++)
        {
            const double kp_matlab = 1.0 * tau[n] / (k[n] * (2.0 + l[n]));
            const double ki_matlab = 1.5 * (tau[n] / (k[n] * (2.0 + l[n]))) /
                                     fmin(tau[n], 4.0 * (2.0 + l[n]));
            const FrequencyModel mm = {.gain_mps_per_hz = (float)k[n],
                                       .tau_s = (float)tau[n],
                                       .delay_s = (float)l[n],
                                       .lambda_s = FREQUENCY_MODEL_LAMBDA_S};
            assert(FrequencyModel_Design(&mm, 0.01f, &p));
            printf("MATLAB point %u: Kp %.6f / %.6f, Ki %.6f / %.6f (firmware / MATLAB)\n", n,
                   (double)p.kp, kp_matlab, (double)(p.kp / p.ti_s), ki_matlab);
            assert(fabs(p.kp - kp_matlab) < 1e-5 * kp_matlab);
            assert(fabs(p.kp / p.ti_s - ki_matlab) < 1e-5 * ki_matlab);
        }
    }
    FrequencyModelOutput o;
    assert(!FrequencyModel_Command(0, 50, NAN, 0, &o));
    assert(!FrequencyModel_Command(0, 50, 51, 0, &o));
    assert(!FrequencyModel_Command(0, 50, 20, INFINITY, &o));
    assert(FrequencyModel_Command(0, 50, 40, 25, &o));
    assert(o.frequency_hz == 50 && o.requested_frequency_hz == 65 && o.saturated);
    assert(FrequencyModel_Command(0, 50, 0, -100, &o));
    assert(o.frequency_hz == 0);
    /* RUNNING limits [FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ]. */
    assert(!FrequencyModel_Command(20, 10, 5, 0, &o));
    assert(FrequencyModel_Command(FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ, 12, -7, &o));
    assert(o.frequency_hz == FREQUENCY_MIN_RUNNING_HZ && o.requested_frequency_hz == 5 &&
           o.saturated);
    assert(FrequencyModel_Command(FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ, 40, 15, &o));
    assert(o.frequency_hz == FREQUENCY_MAX_RUNNING_HZ && o.requested_frequency_hz == 55 &&
           o.saturated);
    assert(FrequencyModel_Command(FREQUENCY_MIN_RUNNING_HZ, FREQUENCY_MAX_RUNNING_HZ, 30, 0, &o));
    assert(o.frequency_hz == 30 && !o.saturated);
    /* Torque path honours the same lower running limit. */
    TorqueModel lm = m;
    lm.min_command_hz = FREQUENCY_MIN_RUNNING_HZ;
    assert(TorqueModel_Command(&lm, 0, 0, 0, -1000, true, 0, &t));
    assert(t.frequency_hz == FREQUENCY_MIN_RUNNING_HZ && t.saturated);
    assert(TorqueModel_RejectIntegration(&t, 50, -1, false, 0));
    lm.min_command_hz = 60;
    assert(!TorqueModel_Command(&lm, 20, 20, 1, 0, true, 20, &t));
    puts("PASS single torque acceleration/load/correction, calibrated replacement, SIMC, invalid "
         "calibration, SIMC with tuning scales (MATLAB parity), frequency command limits");
    return 0;
}
