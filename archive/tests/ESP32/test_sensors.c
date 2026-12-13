/* Executes production phased sensor code with deterministic bus replies. */
#include "AppConfig.h"
#include "PressureSensors.h"
#include "I2CBus.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
static int64_t now;
static unsigned operations;
static bool fail;
static unsigned pitot_count = 8192;
static unsigned status_bits;
int64_t esp_timer_get_time(void)
{
    return now;
}
TickType_t xTaskGetTickCount(void)
{
    return (TickType_t)(now / 1000);
}
bool I2CBus_TryRead(uint8_t a, uint8_t *p, size_t n)
{
    operations++;
    assert(n == 4);
    if (fail)
        return false;
    if (a == PITOT_ADDRESS)
    {
        const uint8_t raw[] = {(uint8_t)((pitot_count >> 8) | (status_bits << 6)),
                               (uint8_t)pitot_count, 0x80, 0};
        memcpy(p, raw, 4);
    }
    else
    {
        assert(a == ABP2_ADDRESS);
        const uint8_t raw[] = {0x40, 0x80, 0, 0};
        memcpy(p, raw, 4);
    }
    return true;
}
bool I2CBus_TryWrite(uint8_t a, const uint8_t *p, size_t n)
{
    (void)p;
    operations++;
    assert((a == MUX_0_ADDRESS || a == MUX_1_ADDRESS) ? n == 1 : a == ABP2_ADDRESS && n == 3);
    return !fail;
}
static I2CBusResult fail_result = I2C_RESULT_NACK;
bool I2CBus_TryReadOnceObserved(uint8_t a, uint8_t *p, size_t n, I2CTransactionEvent *e)
{
    assert(a == PITOT_ADDRESS && e);
    int64_t start = now;
    bool ok = I2CBus_TryRead(a, p, n);
    now = start + 120;
    *e = (I2CTransactionEvent){.timestamp_us = (uint64_t)now,
                               .duration_us = ok ? 120u : 0u,
                               .result = ok ? I2C_RESULT_OK : fail_result};
    return ok;
}
static PitotRejectReason health(const PitotSample *s)
{
    return PressureSensors_PitotRejectReason(s, xTaskGetTickCount(), NULL);
}
static void step(PitotSample *s)
{
    now += 10000;
    assert(PressureSensors_PitotStep(s));
}
int main(void)
{
    assert(PressureSensors_Init());
    PitotSample s = {0};
    PitotDiagnostics d;
    for (unsigned n = 0; n < 200; n++)
    {
        now += 10000;
        unsigned before = operations;
        assert(PressureSensors_PitotStep(&s) && operations == before + 1 && !s.valid);
        PressureSensors_GetPitotDiagnostics(&d);
        assert(d.pitot_zero_samples == n + 1);
    }
    assert(d.pitot_calibrated && s.sequence == 200);
    now += 10000;
    assert(PressureSensors_PitotStep(&s) && s.valid && s.value == 0 && s.acquisition_us == 120);
    pitot_count = 8292;
    for (unsigned n = 0; n < 5; n++)
    {
        now += 10000;
        assert(PressureSensors_PitotStep(&s) && s.valid);
    }
    PressureSensors_GetPitotDiagnostics(&d);
    assert(d.pitot_corrected_pressure_pa > 100 && d.pitot_filtered_pressure_pa > 0 &&
           d.pitot_filtered_pressure_pa < d.pitot_corrected_pressure_pa);
    for (unsigned n = 0; n < 100; n++)
    {
        now += 10000;
        PressureSensors_PitotStep(&s);
    }
    PressureSensors_GetPitotDiagnostics(&d);
    assert(fabsf(d.pitot_filtered_pressure_pa - d.pitot_corrected_pressure_pa) < 1);
    float previous = d.pitot_filtered_pressure_pa;
    const float previous_input = d.pitot_corrected_pressure_pa;
    pitot_count = 8092; /* input step, so the check is not trivially steady */
    now += 10000;
    PressureSensors_PitotStep(&s);
    PressureSensors_GetPitotDiagnostics(&d);
    /* Tustin low-pass 1/(tau s + 1) on the 10.12 ms interval. */
    const float tau = 1.0f / (6.283185307f * PITOT_FILTER_HZ), dt = 0.01012f;
    const float expected =
        (dt * (d.pitot_corrected_pressure_pa + previous_input) + (2 * tau - dt) * previous) /
        (2 * tau + dt);
    assert(fabsf(d.pitot_corrected_pressure_pa - previous_input) > 1);
    assert(fabsf(expected - d.pitot_filtered_pressure_pa) < 0.01f);
    pitot_count = 8092;
    for (unsigned n = 0; n < 150; n++)
    {
        now += 10000;
        PressureSensors_PitotStep(&s);
    }
    PressureSensors_GetPitotDiagnostics(&d);
    assert(d.pitot_pressure_pa < 0 && s.value > 0);
    /* Normal continuous acquisition: every attempt is a new valid measurement. */
    for (unsigned n = 0; n < 20; n++)
    {
        step(&s);
        assert(s.valid && s.acquisition_ok && s.result == PITOT_ACQ_OK);
        assert(s.tick == s.attempt_tick && s.consecutive_failures == 0 &&
               health(&s) == PITOT_REJECT_NONE);
    }
    const PitotSample good = s;
    const TickType_t wrap_age = pdMS_TO_TICKS(16u);
    PitotSample wrapped = good;
    wrapped.tick = (TickType_t)(UINT32_MAX - pdMS_TO_TICKS(5u));
    const TickType_t wrapped_now = (TickType_t)(wrapped.tick + wrap_age);
    assert(PressureSensors_PitotAgeMilliseconds(&wrapped, wrapped_now) ==
           PressureSensors_TicksToMilliseconds(wrap_age));
    assert(PressureSensors_PitotRejectReason(&wrapped, wrapped_now, NULL) == PITOT_REJECT_NONE);
    assert(PressureSensors_TicksToMilliseconds(UINT32_MAX) == UINT32_MAX);
    PressureSensors_GetPitotDiagnostics(&d);
    const float held_filter = d.pitot_filtered_pressure_pa;
    /* Single missed acquisition (bus mutex busy): measurement and tick are held. */
    fail = true;
    fail_result = I2C_RESULT_BUSY;
    step(&s);
    assert(s.valid && !s.acquisition_ok && s.result == PITOT_ACQ_I2C_BUSY &&
           s.consecutive_failures == 1);
    assert(s.tick == good.tick && s.attempt_tick >= good.tick + 10 && s.value == good.value &&
           s.pressure_pa == good.pressure_pa);
    assert(s.result_counts[PITOT_ACQ_I2C_BUSY] == 1 && s.status_bits == 255 &&
           health(&s) == PITOT_REJECT_NONE);
    PressureSensors_GetPitotDiagnostics(&d);
    assert(d.pitot_filtered_pressure_pa == held_filter && d.pitot_valid && !d.pitot_read_ok);
    /* Multiple failures (busy, NACK, timeout) while younger than SENSOR_TIMEOUT_MS:
     * still fresh and never refiltered. Then (disconnection) the held value
     * expires exactly at SENSOR_TIMEOUT_MS and is never reused afterwards. */
    const I2CBusResult kinds[] = {I2C_RESULT_BUSY, I2C_RESULT_NACK, I2C_RESULT_TIMEOUT};
    uint32_t age = 0, failures = 1;
    for (;;)
    {
        fail_result = kinds[failures % 3];
        step(&s);
        failures++;
        assert(s.tick == good.tick && s.value == good.value && s.consecutive_failures == failures);
        const PitotRejectReason r =
            PressureSensors_PitotRejectReason(&s, xTaskGetTickCount(), &age);
        assert(age == (uint32_t)(xTaskGetTickCount() - good.tick));
        if (age >= SENSOR_TIMEOUT_MS)
        {
            assert(r == PITOT_REJECT_EXPIRED);
            break;
        }
        assert(s.valid && r == PITOT_REJECT_NONE);
        PressureSensors_GetPitotDiagnostics(&d);
        assert(d.pitot_filtered_pressure_pa == held_filter);
    }
    assert(failures >= 14 && failures <= 16);
    assert(s.result_counts[PITOT_ACQ_I2C_NACK] >= 4 && s.result_counts[PITOT_ACQ_I2C_TIMEOUT] >= 4);
    for (unsigned n = 0; n < 100; n++)
    {
        step(&s);
        assert(health(&s) == PITOT_REJECT_EXPIRED);
    }
    assert(s.max_consecutive_failures == failures + 100);
    /* Reconnection: first valid read is fresh, counter resets, averaging restarts
     * from the new data only (no pre-gap history blended in). */
    fail = false;
    pitot_count = 8392;
    step(&s);
    assert(s.valid && s.acquisition_ok && s.consecutive_failures == 0 &&
           s.max_consecutive_failures == failures + 100);
    assert(s.tick == s.attempt_tick && health(&s) == PITOT_REJECT_NONE);
    PressureSensors_GetPitotDiagnostics(&d);
    assert(fabsf(d.pitot_filtered_pressure_pa - d.pitot_corrected_pressure_pa) < 0.001f);
    const float single =
        (8392.0f - 0.1f * 16383.0f) * (PITOT_MAX_PA - PITOT_MIN_PA) / (0.8f * 16383.0f) +
        PITOT_MIN_PA;
    assert(fabsf(d.pitot_raw_pressure_pa - single) < 0.01f && d.pitot_zero_samples == 200);
    /* Stale status (0b10) is a missed acquisition, not a sensor failure. */
    const PitotSample before_stale = s;
    status_bits = 2;
    step(&s);
    assert(s.valid && !s.acquisition_ok && s.result == PITOT_ACQ_STATUS_STALE &&
           s.status_bits == 2);
    assert(s.tick == before_stale.tick && health(&s) == PITOT_REJECT_NONE);
    /* Diagnostic status (0b01, 0b11) rejects the held measurement immediately. */
    for (unsigned status = 1; status <= 3; status += 2)
    {
        status_bits = 0;
        step(&s);
        assert(s.valid);
        status_bits = status;
        uint32_t seq = s.sequence;
        step(&s);
        assert(!s.valid && s.sequence == seq + 1 && s.result == PITOT_ACQ_STATUS_DIAGNOSTIC);
        assert(s.invalidated_by == PITOT_ACQ_STATUS_DIAGNOSTIC &&
               health(&s) == PITOT_REJECT_SENSOR_DIAGNOSTIC);
        PressureSensors_GetPitotDiagnostics(&d);
        assert(d.pitot_status_bits == status && !d.pitot_valid);
    }
    /* Invalid pressure count (below the 10 % band) also rejects immediately. */
    status_bits = 0;
    step(&s);
    assert(s.valid);
    pitot_count = 100;
    step(&s);
    assert(!s.valid && s.result == PITOT_ACQ_INVALID_PRESSURE &&
           health(&s) == PITOT_REJECT_INVALID_PRESSURE);
    /* A later I2C failure does not hide the diagnostic reason. */
    fail = true;
    step(&s);
    assert(!s.valid && health(&s) == PITOT_REJECT_INVALID_PRESSURE);
    PressureSensors_GetPitotDiagnostics(&d);
    assert(d.pitot_status_bits == 255 && d.pitot_zero_samples == 200);
    /* Recovery after a diagnostic needs a genuinely valid read. */
    fail = false;
    pitot_count = 8092;
    step(&s);
    assert(s.valid && health(&s) == PITOT_REJECT_NONE);
    PressureTapSample taps = {0};
    for (unsigned n = 0; n < 112; n++)
    {
        now += 10000;
        unsigned before = operations;
        (void)PressureSensors_TapsStep(&taps);
        assert(operations <= before + 1);
    }
    assert(taps.taps_valid == 0xffff && taps.sequence == 16 && isfinite(taps.taps[15]));
    assert(taps.updated_mask == (1u << 15));
    assert(PressureSensors_TapsValidMask(&taps, xTaskGetTickCount()) == 0xffff);
    assert(PressureSensors_TapsValidMask(&taps, xTaskGetTickCount() + TAP_TIMEOUT_MS) == 0);
    taps.taps_valid = 1;
    taps.tap_ticks[0] = UINT32_MAX - 5;
    assert(PressureSensors_TapsValidMask(&taps, 10) == 1);
    assert(PressureSensors_TapsValidMask(NULL, 10) == 0);
    puts("PASS 100Hz immediate Pitot, 200 valid zero reads, rolling five, 1Hz, both signs, held "
         "sample on busy/NACK/timeout/stale, expiry at SENSOR_TIMEOUT_MS, immediate "
         "diagnostic/invalid rejection, reconnection, independent taps");
    return 0;
}
