///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * FanCalibration.h
 *
 * Persistent fan calibration: static characteristic, local dynamic models,
 * SIMC lambda and commissioning status, plus the stopped-state control gate.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// Include guard

#pragma once

///////////////////////////////////////////////////////////////////////////////
// System includes

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// Public definitions

/* Format 1: static characteristic only (legacy, still accepted and migrated).
 * Format 2: static characteristic + local models + lambda + range. */
#define FAN_CAL_VERSION 1
#define FAN_CAL_SCHEDULE_VERSION 2
#define FAN_CAL_MAX_POINTS 32
#define FAN_CAL_MAX_MODELS (FAN_CAL_MAX_POINTS - 1)
/* [mm/s], [mHz] Wire and storage limits of one static point. */
#define FAN_CAL_MAX_VELOCITY_MMPS 100000u
#define FAN_CAL_MAX_FREQUENCY_MHZ 50000u
/* [mHz] Lowest frequency a new CAL_POINT upload may carry: the minimum
 * continuous running frequency (FREQUENCY_MIN_RUNNING_HZ). Tables already in
 * NVS are still validated against the storage limits above, so an older
 * commissioning record is not invalidated by this upload rule. */
#define FAN_CAL_MIN_UPLOAD_FREQUENCY_MHZ 10000u

///////////////////////////////////////////////////////////////////////////////
// Public data structures

/* One measured steady-state point: airspeed and V20 frequency. */
typedef struct
{
    uint32_t velocity_mmps;
    uint32_t frequency_mhz;
} FanCalibrationPoint;

/* Local FOPDT model identified on the step from point[segment] to
 * point[segment + 1]. Its operating airspeed is the integer midpoint
 * (v[segment] + v[segment + 1]) / 2 in mm/s. */
typedef struct
{
    uint16_t segment;
    uint32_t gain_umps_per_hz;      /* K, 1e-6 (m/s)/Hz */
    uint32_t tau_ms;                /* tau */
    uint32_t delay_ms;              /* L */
    uint32_t fit_r2_permille;       /* R^2 x 1000 */
    uint32_t uncertainty_permille;  /* max relative uncertainty of K and tau */
    uint32_t delay_uncertainty_ms;  /* absolute uncertainty of L */
} FanCalibrationModel;

/* Complete stored configuration. One CRC covers everything except the
 * commissioning status, which is stored separately and bound to the CRC. */
typedef struct
{
    uint16_t version;
    uint16_t count;
    uint16_t model_count;
    uint32_t crc;
    uint32_t lambda_ms;
    uint32_t range_min_mmps;
    uint32_t range_max_mmps;
    FanCalibrationPoint point[FAN_CAL_MAX_POINTS];
    FanCalibrationModel model[FAN_CAL_MAX_MODELS];
} FanCalibrationData;

typedef struct
{
    bool valid;          /* A validated static characteristic is active. */
    bool schedule_valid; /* The active configuration contains validated models. */
    bool commissioned;   /* The active configuration is marked commissioned. */
    uint16_t points, version, models;
    uint32_t crc, lambda_ms, range_min_mmps, range_max_mmps;
    uint32_t generation; /* Increments on every change of the active data. */
} FanCalibrationStatus;

///////////////////////////////////////////////////////////////////////////////
// Function declarations

/* Loads the selected NVS slot (format 1 migrated in RAM, format 2 as is).
 * Start-up only. Returns true when a valid configuration is active. */
bool FanCalibration_Init(void);
/* Called once per control cycle before consuming START. */
bool FanCalibration_ControlGate(bool safe_stopped);
bool FanCalibration_IsValid(void);
/* Static characteristic lookup in Hz for an airspeed in m/s. Below the first
 * point it blends from default_hz; above the last it holds the last point. */
float FanCalibration_GetBaseFrequency(float velocity, float default_hz);
bool FanCalibration_HandleCommand(const char *, bool ready, bool stopped, char *, size_t);
void FanCalibration_GetStatus(FanCalibrationStatus *);
/* Copies the complete active configuration (about 1.2 kB, spinlock held for
 * the copy only). Call only when the generation changed; never per cycle. */
void FanCalibration_GetData(FanCalibrationData *out, uint32_t *generation);
/* Pure validation and CRC helpers, shared by storage and host tests. */
bool FanCalibration_Validate(const FanCalibrationData *);
uint32_t FanCalibration_Checksum(const FanCalibrationData *);
