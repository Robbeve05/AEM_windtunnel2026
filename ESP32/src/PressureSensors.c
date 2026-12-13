///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * PressureSensors.c
 *
 * Pitot is owned by ControlTask (Core 1); taps by SensorTask (Core 0).
 * One bounded Pitot transaction every 10 ms, 5-point rolling average.
 * Pressure tap acquisition is separately owned by SensorTask (Core 0).
 * Hardware I2C latency is NOT hard real-time: verify overruns on target.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// System includes

#include "esp_timer.h"
#include <math.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// FreeRTOS includes

#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/task.h"

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "AppConfig.h"
#include "I2CBus.h"
#include "PressureSensors.h"

///////////////////////////////////////////////////////////////////////////////
// File-local variables

static portMUX_TYPE config_lock = portMUX_INITIALIZER_UNLOCKED;
static PitotDiagnostics diagnostics;
static float filter_hz = PITOT_FILTER_HZ;
static uint32_t error_count, sequence_count;
static bool pitot_communication_ok;
static float zero_pressure, filtered_pressure, previous_corrected_pa, pressure_pa, temperature_c;
static double zero_sum;
static uint32_t zero_samples, samples_in_window;
static float window_pressure, window_temperature;
static float pressure_window[PITOT_AVERAGE_SAMPLES], temperature_window[PITOT_AVERAGE_SAMPLES];
static unsigned window_index;
static int64_t previous_us;
/* Last-valid-sample state. Separate from the latest attempt outcome. */
static bool has_valid_measurement, restart_window, has_valid_read;
static TickType_t last_valid_tick, last_valid_read_tick;
static float last_valid_airspeed_ms;
static PitotAcquisitionResult invalidated_by;
static uint32_t consecutive_failures, max_consecutive_failures;
static uint32_t result_counts[PITOT_ACQ_COUNT];
#if SIMULATION_MODE
static float sim_drive, sim_velocity;
#endif

///////////////////////////////////////////////////////////////////////////////
// Function prototypes

static void ResetAveraging(void);

///////////////////////////////////////////////////////////////////////////////
// Initialization

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_Init()

bool PressureSensors_Init(void)
{
    portENTER_CRITICAL(&config_lock);
    memset(&diagnostics, 0, sizeof(diagnostics));
    diagnostics.pitot_status_bits = 255;
    pitot_communication_ok = false;
    portEXIT_CRITICAL(&config_lock);
    error_count = sequence_count = zero_samples = samples_in_window = 0;
    window_pressure = window_temperature = 0.0f;
    memset(pressure_window, 0, sizeof(pressure_window));
    memset(temperature_window, 0, sizeof(temperature_window));
    window_index = 0;
    zero_sum = 0;
    zero_pressure = filtered_pressure = pressure_pa = temperature_c = 0.0f;
    previous_us = 0;
    has_valid_measurement = restart_window = has_valid_read = false;
    last_valid_tick = last_valid_read_tick = 0;
    last_valid_airspeed_ms = 0.0f;
    invalidated_by = PITOT_ACQ_CALIBRATING;
    consecutive_failures = max_consecutive_failures = 0;
    memset(result_counts, 0, sizeof(result_counts));
#if SIMULATION_MODE
    sim_velocity = 0.0f;
#endif
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// Module-specific functionality

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_SetFilter()

void PressureSensors_SetFilter(float hz)
{
    if (!isfinite(hz) || hz < 0.1f || hz > 10.0f)
        return;
    portENTER_CRITICAL(&config_lock);
    filter_hz = hz;
    portEXIT_CRITICAL(&config_lock);
}

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_FilterHz()

float PressureSensors_FilterHz(void)
{
    portENTER_CRITICAL(&config_lock);
    const float value = filter_hz;
    portEXIT_CRITICAL(&config_lock);
    return value;
}

///////////////////////////////////////////////////////////////////////////////
// Simulation_SetOutput()

void Simulation_SetOutput(float value)
{
#if SIMULATION_MODE
    portENTER_CRITICAL(&config_lock);
    sim_drive = isfinite(value) ? value : 0.0f;
    portEXIT_CRITICAL(&config_lock);
#else
    (void)value;
#endif
}

/* ControlTask only: every attempt publishes a distinct sample, including failed
 * attempts. No queue is read here; filter/calibration state has one owner.
 * A failed attempt never zeroes, filters or re-timestamps the held measurement;
 * consumers decide usability from its age (PressureSensors_PitotRejectReason). */

///////////////////////////////////////////////////////////////////////////////
// ResetAveraging()

/* Discards rolling-average and low-pass history (never the boot zero offset).
 * Used when the held measurement was invalidated or aged out, so pre-gap data
 * cannot blend into the first measurements after recovery. */
static void ResetAveraging(void)
{
    window_pressure = window_temperature = 0.0f;
    memset(pressure_window, 0, sizeof(pressure_window));
    memset(temperature_window, 0, sizeof(temperature_window));
    window_index = 0;
    samples_in_window = 0;
    previous_us = 0; /* Next accepted measurement re-seeds the low-pass filter. */
}

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_PitotStep()

bool PressureSensors_PitotStep(PitotSample *out)
{
    if (!out)
        return false;
    *out = (PitotSample){.sequence = ++sequence_count};
    float p = 0.0f, temp = 0.0f;
    bool valid_read = false;
    uint16_t count = 0;
    uint8_t status = 255;
    uint32_t acquisition_us = 0;
    PitotAcquisitionResult result = PITOT_ACQ_I2C_DRIVER;
#if SIMULATION_MODE
    portENTER_CRITICAL(&config_lock);
    const float drive = sim_drive;
    portEXIT_CRITICAL(&config_lock);
    sim_velocity += (drive * 0.30f - sim_velocity) * CONTROL_CLOCK_PERIOD_S / 0.5f;
    p = 0.5f * AIR_DENSITY * sim_velocity * sim_velocity;
    temp = 20.0f;
    status = 0;
    valid_read = true;
#else
    uint8_t raw[4] = {0};
    I2CTransactionEvent transaction = {.result = I2C_RESULT_DRIVER};
    const int64_t started = esp_timer_get_time();
    const bool received = I2CBus_TryReadOnceObserved(PITOT_ADDRESS, raw, sizeof(raw), &transaction);
    acquisition_us = (uint32_t)(esp_timer_get_time() - started);
    if (!received)
    {
        result = transaction.result == I2C_RESULT_BUSY      ? PITOT_ACQ_I2C_BUSY
                 : transaction.result == I2C_RESULT_NACK    ? PITOT_ACQ_I2C_NACK
                 : transaction.result == I2C_RESULT_TIMEOUT ? PITOT_ACQ_I2C_TIMEOUT
                                                            : PITOT_ACQ_I2C_DRIVER;
    }
    else
    {
        /* Status bits are the two MSBs of the first byte: 0b00 normal,
         * 0b10 stale (no new conversion since the last fetch); 0b01 and 0b11
         * are treated as sensor diagnostics. Pressure count must lie in the
         * type A 10..90 % band (1638..14746, MS4525DO datasheet 07/2023 p.5). */
        status = raw[0] >> 6;
        count = (uint16_t)(((raw[0] & 0x3fu) << 8) | raw[1]);
        if (status == 2u)
            result = PITOT_ACQ_STATUS_STALE;
        else if (status != 0u)
            result = PITOT_ACQ_STATUS_DIAGNOSTIC;
        else if (count < 1638u || count > 14746u)
            result = PITOT_ACQ_INVALID_PRESSURE;
        else
        {
            p = ((float)count - 0.1f * 16383.0f) * (PITOT_MAX_PA - PITOT_MIN_PA) /
                    (0.8f * 16383.0f) +
                PITOT_MIN_PA;
            temp = 200.0f * ((raw[2] << 3) | (raw[3] >> 5)) / 2047.0f - 50.0f;
            valid_read = isfinite(p) && isfinite(temp);
            if (!valid_read)
                result = PITOT_ACQ_INVALID_PRESSURE;
        }
    }
#endif
    const TickType_t now_tick = xTaskGetTickCount();
    float raw_average = 0.0f;
    bool accepted = false;
    if (valid_read)
    {
        if (restart_window || (has_valid_read && (TickType_t)(now_tick - last_valid_read_tick) >=
                                                     pdMS_TO_TICKS(SENSOR_TIMEOUT_MS)))
        {
            ResetAveraging();
            restart_window = false;
        }
        has_valid_read = true;
        last_valid_read_tick = now_tick;
#if !SIMULATION_MODE
        /* Zero uses exactly 200 valid raw reads, independent of rolling averaging. */
        const bool calibrating = zero_samples < PITOT_ZERO_SAMPLES;
        if (calibrating)
        {
            zero_sum += p;
            zero_samples++;
            zero_pressure = (float)(zero_sum / zero_samples);
        }
#endif
        window_pressure += p - pressure_window[window_index];
        window_temperature += temp - temperature_window[window_index];
        pressure_window[window_index] = p;
        temperature_window[window_index] = temp;
        window_index = (window_index + 1u) % PITOT_AVERAGE_SAMPLES;
        if (samples_in_window < PITOT_AVERAGE_SAMPLES)
            samples_in_window++;
        raw_average = window_pressure / samples_in_window;
        temperature_c = window_temperature / samples_in_window;
#if !SIMULATION_MODE
        if (!calibrating)
        {
            const float corrected = raw_average - zero_pressure;
            const int64_t now = esp_timer_get_time();
            /* First-order low-pass 1/(tau s + 1), discretised with Tustin
             * (bilinear) on the actual sample interval dt:
             *   y[k] = (dt (x[k] + x[k-1]) + (2 tau - dt) y[k-1]) / (2 tau + dt).
             * Stable for every dt > 0. The first sample (and every sample after
             * an invalid read, see ResetAveraging) seeds the filter. */
            const float tau_s = 1.0f / (6.283185307f * PressureSensors_FilterHz());
            const float dt = (float)(now - previous_us) / 1000000.0f;
            if (!previous_us || !(dt > 0.0f))
                filtered_pressure = corrected;
            else
            {
                filtered_pressure = (dt * (corrected + previous_corrected_pa) +
                                     (2.0f * tau_s - dt) * filtered_pressure) /
                                    (2.0f * tau_s + dt);
            }
            previous_corrected_pa = corrected;
            previous_us = now;
            pressure_pa = fabsf(filtered_pressure) < PITOT_DEADBAND_PA ? 0.0f : filtered_pressure;
            accepted = true;
        }
        else
            result = PITOT_ACQ_CALIBRATING;
#else
        pressure_pa = p;
        accepted = true;
#endif
    }
    if (accepted)
    {
#if SIMULATION_MODE
        const float airspeed = sim_velocity;
#else
        const float airspeed = sqrtf(2.0f * fabsf(pressure_pa) / AIR_DENSITY);
#endif
        if (isfinite(airspeed) && isfinite(pressure_pa))
        {
            /* New valid measurement: only path that refreshes value and tick. */
            last_valid_airspeed_ms = airspeed;
            last_valid_tick = now_tick;
            has_valid_measurement = true;
            invalidated_by = PITOT_ACQ_NONE;
            consecutive_failures = 0;
            result = PITOT_ACQ_OK;
        }
        else
        {
            accepted = false;
            result = PITOT_ACQ_INVALID_PRESSURE;
        }
    }
    if (!accepted && result != PITOT_ACQ_CALIBRATING)
    {
        error_count++;
        consecutive_failures++;
        if (consecutive_failures > max_consecutive_failures)
            max_consecutive_failures = consecutive_failures;
        /* Transport failures (busy/NACK/timeout) and stale status keep the held
         * measurement; it ages out at SENSOR_TIMEOUT_MS. A sensor that reports
         * a diagnostic or an out-of-band pressure invalidates it at once. */
        if (result == PITOT_ACQ_STATUS_DIAGNOSTIC || result == PITOT_ACQ_INVALID_PRESSURE)
        {
            has_valid_measurement = false;
            invalidated_by = result;
            restart_window = true;
        }
    }
    result_counts[result]++;
    out->pressure_pa = pressure_pa;
    out->temperature_c = temperature_c;
    out->value = last_valid_airspeed_ms;
    out->acquisition_us = acquisition_us;
    out->errors = error_count;
    out->tick = last_valid_tick;
    out->attempt_tick = now_tick;
    out->consecutive_failures = consecutive_failures;
    out->max_consecutive_failures = max_consecutive_failures;
    memcpy(out->result_counts, result_counts, sizeof(result_counts));
    out->result = result;
    out->invalidated_by = has_valid_measurement ? PITOT_ACQ_NONE : invalidated_by;
    out->status_bits = status;
    out->acquisition_ok = accepted;
    out->valid = has_valid_measurement;
    portENTER_CRITICAL(&config_lock);
    pitot_communication_ok = valid_read;
    diagnostics.pitot_status_bits = status;
    diagnostics.pitot_raw_count = count;
    diagnostics.pitot_read_ok = valid_read;
    if (valid_read)
    {
        diagnostics.pitot_raw_pressure_pa = raw_average;
        diagnostics.pitot_corrected_pressure_pa = raw_average - zero_pressure;
    }
    diagnostics.pitot_zero_offset_pa = zero_pressure;
    diagnostics.pitot_filtered_pressure_pa = filtered_pressure;
    diagnostics.pitot_pressure_pa = pressure_pa;
    diagnostics.pitot_airspeed_ms = out->value;
    diagnostics.pitot_zero_samples = zero_samples;
    diagnostics.pitot_calibrated = zero_samples >= PITOT_ZERO_SAMPLES;
    diagnostics.pitot_sample_seq = out->sequence;
    diagnostics.pitot_tick = out->tick;
    diagnostics.pitot_valid = out->valid;
    portEXIT_CRITICAL(&config_lock);
    return true;
}

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_PitotCommunicationOk()

bool PressureSensors_PitotCommunicationOk(void)
{
    portENTER_CRITICAL(&config_lock);
    const bool ok = pitot_communication_ok;
    portEXIT_CRITICAL(&config_lock);
    return ok;
}

/* Author: R.E. van Eekelen.
 * Incremental pressure-tap scan on Core 0, one I2C transaction per 10 ms
 * phase. A conversion is triggered and read in later phases; the entire
 * sixteen-channel sweep has no conversion waits; shared-bus contention is
 * reported to the independent Core 1 Pitot acquisition.
 *
 * The two TCA9548A multiplexers are selected in distinct transactions.
 * The 16 tap pressures are separate from the pitot/speed sensor.
 */

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_TapsStep()

bool PressureSensors_TapsStep(PressureTapSample *out)
{
    if (out == NULL)
        return false;
#if PRESSURE_TAPS_ENABLED && !SIMULATION_MODE
    PressureTapSample *const aggregate = out; /* SensorTask owns the sole working image. */
    static unsigned channel;
    static uint8_t stage;
    static int64_t conversion_started_us;
    static bool initialized;
    if (!initialized)
    {
        for (unsigned i = 0; i < 16; ++i)
            aggregate->taps[i] = NAN;
        initialized = true;
    }
    const uint8_t off = 0;
    const uint8_t mask = (uint8_t)(1u << (channel % 8u));
    const uint8_t trigger[] = {0xAA, 0, 0};
    uint8_t data[4];
    bool success = false;
    switch (stage)
    {
    case 0: /* Disarm first multiplexer. */
        if (!I2CBus_TryWrite(MUX_0_ADDRESS, &off, 1))
            return false;
        stage = 1;
        return false;
    case 1: /* Disarm second multiplexer. */
        if (!I2CBus_TryWrite(MUX_1_ADDRESS, &off, 1))
            return false;
        stage = 2;
        return false;
    case 2: /* Select exactly one channel. */
        if (!I2CBus_TryWrite(channel < 8 ? MUX_0_ADDRESS : MUX_1_ADDRESS, &mask, 1))
        {
            aggregate->errors++;
            aggregate->taps[channel] = NAN;
            aggregate->taps_valid &= (uint16_t)~(1u << channel);
            stage = 5;
            return false;
        }
        stage = 3;
        return false;
    case 3: /* Start conversion. */
        if (!I2CBus_TryWrite(ABP2_ADDRESS, trigger, sizeof(trigger)))
        {
            aggregate->errors++;
            aggregate->taps[channel] = NAN;
            aggregate->taps_valid &= (uint16_t)~(1u << channel);
            stage = 5;
            return false;
        }
        conversion_started_us = esp_timer_get_time();
        stage = 4;
        return false;
    case 4: /* >= 5 ms conversion; never delay a task to wait. */
        if (esp_timer_get_time() - conversion_started_us < 5000)
            return false;
        success = I2CBus_TryRead(ABP2_ADDRESS, data, sizeof(data));
        if (success)
            success = !(data[0] & 0x25u) && (data[0] & 0x40u);
        if (success)
        {
            const uint32_t raw = ((uint32_t)data[1] << 16) | ((uint32_t)data[2] << 8) | data[3];
            success = raw >= ABP2_OUTPUT_MIN && raw <= ABP2_OUTPUT_MAX;
            if (success)
            {
                aggregate->taps[channel] = ((float)raw - ABP2_OUTPUT_MIN) *
                                               (ABP2_MAX_PA - ABP2_MIN_PA) /
                                               (ABP2_OUTPUT_MAX - ABP2_OUTPUT_MIN) +
                                           ABP2_MIN_PA;
                aggregate->tap_ticks[channel] = xTaskGetTickCount();
                aggregate->taps_valid |= (uint16_t)(1u << channel);
            }
        }
        if (!success)
        {
            aggregate->errors++;
            aggregate->taps[channel] = NAN;
            aggregate->taps_valid &= (uint16_t)~(1u << channel);
        }
        stage = 5;
        return false;
    case 5: /* Reset first mux before publishing anything. */
        if (!I2CBus_TryWrite(MUX_0_ADDRESS, &off, 1))
            return false;
        stage = 6;
        return false;
    case 6: /* Reset second mux before advancing. */
        if (!I2CBus_TryWrite(MUX_1_ADDRESS, &off, 1))
            return false;
        aggregate->updated_mask = (uint16_t)(1u << channel);
        channel = (channel + 1u) % 16u;
        stage = 0;
        aggregate->tick = xTaskGetTickCount();
        aggregate->sequence++;
        return true;
    default:
        stage = 0;
        return false;
    }
#else
    (void)out;
    return false;
#endif
}

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_GetPitotDiagnostics()

void PressureSensors_GetPitotDiagnostics(PitotDiagnostics *out)
{
    if (!out)
        return;
    portENTER_CRITICAL(&config_lock);
    *out = diagnostics;
    portEXIT_CRITICAL(&config_lock);
}

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_TapsValidMask()

uint16_t PressureSensors_TapsValidMask(const PressureTapSample *sample, TickType_t now)
{
    if (!sample)
        return 0;
    uint16_t mask = sample->taps_valid;
    for (unsigned i = 0; i < 16; ++i)
        if ((TickType_t)(now - sample->tap_ticks[i]) >= pdMS_TO_TICKS(TAP_TIMEOUT_MS))
            mask &= (uint16_t)~(1u << i);
    return mask;
}
