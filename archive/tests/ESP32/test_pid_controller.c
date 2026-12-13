#include "PidController.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void near(float actual, float expected)
{
    assert(fabsf(actual - expected) < 0.0001f);
}
int main(void)
{
    PidController c;
    PidControllerOutput o;
    PidControllerParameters p = {.kp = 2,
                                 .ti_s = 2,
                                 .td_s = 0.5f,
                                 .tf_s = 0.1f,
                                 .sample_s = 0.01f,
                                 .mode = PID_CONTROLLER_PID};
    for (int mode = PID_CONTROLLER_NONE; mode <= PID_CONTROLLER_PID; ++mode)
    {
        p.mode = (PidControllerMode)mode;
        assert(PidController_Init(&c, &p));
        assert(PidController_Step(&c, 2, 0, &o));
        near(o.value, mode == PID_CONTROLLER_NONE ? 0.0f : 4.0f);
        near(o.integral, 0);
        near(o.derivative, 0);
        assert(PidController_Step(&c, 3, 1, &o));
        near(o.integral, mode >= PID_CONTROLLER_PI ? 0.02f : 0);
        near(o.derivative, mode == PID_CONTROLLER_PID ? -2.0f / 0.21f : 0);
        const float before = c.integral_before_step;
        if (mode >= PID_CONTROLLER_PI)
        {
            assert(PidController_RejectLatestIntegration(&c, &o));
            near(c.integral, before);
            near(o.value, o.proportional + o.integral + o.derivative);
            assert(!PidController_RejectLatestIntegration(&c, &o));
        }
        PidController snapshot = c;
        assert(!PidController_Step(&c, NAN, 0, &o));
        assert(!PidController_Step(&c, 0, INFINITY, &o));
        assert(memcmp(&snapshot, &c, sizeof(c)) == 0);
        PidController_Reset(&c);
        assert(!c.previous_valid);
        near(c.integral, 0);
    }
    p.mode = PID_CONTROLLER_PI;
    p.ti_s = 0;
    assert(!PidController_Init(&c, &p));
    p.mode = PID_CONTROLLER_P;
    assert(PidController_Init(&c, &p));
    p.mode = PID_CONTROLLER_PID;
    p.ti_s = 2;
    p.tf_s = 0;
    assert(!PidController_Init(&c, &p));
    p.tf_s = -1;
    assert(!PidController_Init(&c, &p));
    p.tf_s = 0.1f;
    p.kp = INFINITY;
    assert(!PidController_Init(&c, &p));
    assert(PidController_FromLegacy(2, 1, 0, 0.1f, 0.01f, PID_CONTROLLER_PI, &p));
    near(p.ti_s, 2);
    near(p.td_s, 0);
    assert(PidController_Init(&c, &p));
    assert(PidController_Step(&c, 0, 0, &o));
    near(o.value, 0);
    /* Frozen legacy torque PI vector with the original 5 ms test period. */
    p.sample_s = 0.005f;
    assert(PidController_Init(&c, &p));
    assert(PidController_Step(&c, 20, 20, &o));
    near(o.value, 0);
    assert(PidController_Step(&c, 22, 20, &o));
    near(o.value, 4.005f);
    p.sample_s = 0.01f;
    assert(PidController_Init(&c, &p));
    assert(PidController_Step(&c, 2, 0, &o));
    near(o.value, 4);
    assert(PidController_Step(&c, 4, 0, &o));
    near(o.value, 8.03f);
    assert(PidController_Step(&c, 0, 0, &o));
    near(o.value, 0.05f);
    assert(PidController_SetParameters(&c, &p));
    assert(!c.previous_valid);
    assert(!PidController_FromLegacy(0, 1, 0, 0, 0.01f, PID_CONTROLLER_PI, &p));
    assert(PidController_FromLegacy(2, 0, 0, 0, 0.01f, PID_CONTROLLER_PI, &p));
    assert(p.mode == PID_CONTROLLER_P);
    /* No setpoint derivative kick, then the exact filtered decay. */
    p = (PidControllerParameters){.kp = 2,
                                  .ti_s = 2,
                                  .td_s = 0.5f,
                                  .tf_s = 0.1f,
                                  .sample_s = 0.01f,
                                  .mode = PID_CONTROLLER_PID};
    assert(PidController_Init(&c, &p));
    assert(PidController_Step(&c, 0, 0, &o));
    assert(PidController_Step(&c, 10, 0, &o));
    near(o.derivative, 0);
    assert(PidController_Step(&c, 10, 1, &o));
    near(o.derivative, -2 / 0.21f);
    assert(PidController_Step(&c, 10, 1, &o));
    near(o.derivative, -2 / 0.21f * 0.19f / 0.21f);
    puts("PASS ISA NONE/P/PI/PID, known Tustin vectors, first sample, legacy conversion, reset, "
         "invalid/NaN/Inf, derivative, single rejection");
    return 0;
}
