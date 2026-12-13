///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * PressureSensors.h
 *
 * Pitot and pressure-tap acquisition, calibration and filtered measurements.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// Include guard

#pragma once

///////////////////////////////////////////////////////////////////////////////
// System includes

#include <math.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "AppConfig.h"
#include "TaskData.h"

///////////////////////////////////////////////////////////////////////////////
// Public data structures

/* Why the held Pitot measurement is not usable as speed feedback. */
typedef enum
{
    PITOT_REJECT_NONE = 0,
    PITOT_REJECT_NO_MEASUREMENT,    /* No valid measurement since boot (see last result). */
    PITOT_REJECT_CALIBRATING,       /* Boot zero calibration not complete. */
    PITOT_REJECT_SENSOR_DIAGNOSTIC, /* Sensor reported a non-normal status. */
    PITOT_REJECT_INVALID_PRESSURE,  /* Sensor reported an out-of-band pressure count. */
    PITOT_REJECT_NOT_FINITE,        /* Held airspeed is not a finite number. */
    PITOT_REJECT_EXPIRED,           /* Last valid measurement is SENSOR_TIMEOUT_MS or older. */
    PITOT_REJECT_COUNT
} PitotRejectReason;

///////////////////////////////////////////////////////////////////////////////
// Inline helpers (pure; no bus access, usable by every consumer)

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_TicksToMilliseconds()

static inline uint32_t PressureSensors_TicksToMilliseconds(TickType_t ticks)
{
    const uint64_t milliseconds = (uint64_t)ticks * (uint64_t)portTICK_PERIOD_MS;
    return milliseconds > UINT32_MAX ? UINT32_MAX : (uint32_t)milliseconds;
}

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_PitotAgeMilliseconds()

static inline uint32_t PressureSensors_PitotAgeMilliseconds(const PitotSample *sample,
                                                            TickType_t now)
{
    if (!sample || !sample->valid)
        return UINT32_MAX;
    return PressureSensors_TicksToMilliseconds((TickType_t)(now - sample->tick));
}

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_PitotRejectReason()

/* Health of the held measurement at 'now'. sensor_ok == (result == NONE).
 * Freshness is measured from the last VALID measurement, so a single failed
 * attempt never refreshes, and never by itself invalidates, the feedback. */
static inline PitotRejectReason PressureSensors_PitotRejectReason(const PitotSample *sample,
                                                                  TickType_t now, uint32_t *age_ms)
{
    const TickType_t age = sample ? (TickType_t)(now - sample->tick) : 0;
    if (age_ms)
        *age_ms = PressureSensors_PitotAgeMilliseconds(sample, now);
    if (!sample)
        return PITOT_REJECT_NO_MEASUREMENT;
    if (!sample->valid)
        return sample->invalidated_by == PITOT_ACQ_STATUS_DIAGNOSTIC
                   ? PITOT_REJECT_SENSOR_DIAGNOSTIC
               : sample->invalidated_by == PITOT_ACQ_INVALID_PRESSURE
                   ? PITOT_REJECT_INVALID_PRESSURE
               : sample->invalidated_by == PITOT_ACQ_CALIBRATING ? PITOT_REJECT_CALIBRATING
                                                                 : PITOT_REJECT_NO_MEASUREMENT;
    if (!isfinite(sample->value) || !isfinite(sample->pressure_pa))
        return PITOT_REJECT_NOT_FINITE;
    if (age >= pdMS_TO_TICKS(SENSOR_TIMEOUT_MS))
        return PITOT_REJECT_EXPIRED;
    return PITOT_REJECT_NONE;
}

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_PitotRejectName()

static inline const char *PressureSensors_PitotRejectName(unsigned reason)
{
    static const char *const names[PITOT_REJECT_COUNT] = {
        "NONE",       "NO_MEASUREMENT", "CALIBRATING", "SENSOR_DIAGNOSTIC", "INVALID_PRESSURE",
        "NOT_FINITE", "EXPIRED"};
    return reason < PITOT_REJECT_COUNT ? names[reason] : "UNKNOWN";
}

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_PitotResultName()

static inline const char *PressureSensors_PitotResultName(unsigned result)
{
    static const char *const names[PITOT_ACQ_COUNT] = {
        "NONE",        "OK",         "CALIBRATING",  "I2C_BUSY",          "I2C_NACK",
        "I2C_TIMEOUT", "I2C_DRIVER", "STATUS_STALE", "STATUS_DIAGNOSTIC", "INVALID_PRESSURE"};
    return result < PITOT_ACQ_COUNT ? names[result] : "UNKNOWN";
}

///////////////////////////////////////////////////////////////////////////////
// PressureSensors_PitotI2CResultName()

static inline const char *PressureSensors_PitotI2CResultName(unsigned result)
{
    switch (result)
    {
    case PITOT_ACQ_NONE:
        return "UNKNOWN";
    case PITOT_ACQ_I2C_BUSY:
        return "BUSY";
    case PITOT_ACQ_I2C_NACK:
        return "NACK";
    case PITOT_ACQ_I2C_TIMEOUT:
        return "TIMEOUT";
    case PITOT_ACQ_I2C_DRIVER:
        return "DRIVER";
    default:
        return "OK";
    }
}

///////////////////////////////////////////////////////////////////////////////
// Function declarations

bool PressureSensors_Init(void);
/* ControlTask only: one bounded, non-waiting read per call. Publishes every
 * attempt; a failed attempt retains the last valid measurement and its tick. */
bool PressureSensors_PitotStep(PitotSample *sample);
bool PressureSensors_PitotCommunicationOk(void);
bool PressureSensors_TapsStep(PressureTapSample *sample);
void PressureSensors_SetFilter(float hz);
float PressureSensors_FilterHz(void);
void Simulation_SetOutput(float value);

typedef struct
{
    uint16_t pitot_raw_count;
    uint8_t pitot_status_bits;
    float pitot_raw_pressure_pa, pitot_zero_offset_pa;
    float pitot_corrected_pressure_pa, pitot_filtered_pressure_pa;
    float pitot_pressure_pa, pitot_airspeed_ms;
    uint32_t pitot_zero_samples, pitot_sample_seq;
    bool pitot_calibrated, pitot_read_ok, pitot_valid;
    TickType_t pitot_tick;
} PitotDiagnostics;
/* Atomic snapshot: count/status are latest attempt, pressures last average. */
void PressureSensors_GetPitotDiagnostics(PitotDiagnostics *out);

uint16_t PressureSensors_TapsValidMask(const PressureTapSample *sample, TickType_t now);
