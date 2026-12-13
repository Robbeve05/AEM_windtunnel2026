///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * FanCalibration.c
 *
 * Persistent fan calibration. All protocol, validation, CRC and NVS live
 * here: static characteristic, local dynamic models, SIMC lambda, validated
 * operating range and the commissioning status bound to the configuration CRC.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// System includes

#include "nvs.h"
#include "nvs_flash.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// FreeRTOS includes

#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/task.h"

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "AppConfig.h"
#include "FanCalibration.h"

_Static_assert(FAN_CAL_MIN_UPLOAD_FREQUENCY_MHZ == FREQUENCY_MIN_RUNNING_HZ * 1000.0f,
               "Calibration upload floor must equal the minimum running frequency");

///////////////////////////////////////////////////////////////////////////////
// File-local data structures

typedef FanCalibrationData Table;

/* Exact NVS blob layout written by format-1 firmware (264 bytes). Read only,
 * for migration; never written again. */
typedef struct
{
    uint16_t version, count;
    uint32_t crc;
    FanCalibrationPoint point[FAN_CAL_MAX_POINTS];
} LegacyTable;

///////////////////////////////////////////////////////////////////////////////
// File-local definitions

#define NVS_NAMESPACE "fan_cal"
#define NVS_KEY_SELECTOR "active"
#define NVS_KEY_COMMISSIONED "commissioned"
#define GATE_POLL_MS 5
#define GATE_POLL_COUNT 20
#define CRC32_POLYNOMIAL 0xedb88320u

///////////////////////////////////////////////////////////////////////////////
// File-local variables

static Table active, staging;
/* Scratch configuration (about 1.2 KB) kept off the task stacks. Single user:
 * FanCalibration_Init() before the tasks start, then PiCommunicationTask. */
static Table scratch;
static bool active_commissioned;
static uint32_t generation;
static uint32_t received, models_received;
static bool uploading;
static int slot = -1;
static bool gate_requested, gate_granted;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

///////////////////////////////////////////////////////////////////////////////
// Function prototypes

static bool acquire_gate(void);
static uint32_t crc_bytes(uint32_t crc, uint32_t value, unsigned bytes);
static bool model_valid(const Table *t, unsigned index);
static void publish(const Table *t, bool commissioned);
static void publish_uncommissioned(void);
static bool read_slot(nvs_handle_t h, int s, Table *t);
static bool read_commissioned(nvs_handle_t h, const Table *t);
static bool store(void);
static bool commission(uint32_t crc);
static bool numbers(const char *s, uint32_t *v, int n);
static uint32_t midpoint_mmps(const Table *t, unsigned segment);

///////////////////////////////////////////////////////////////////////////////
// Initialization

///////////////////////////////////////////////////////////////////////////////
// FanCalibration_Init()

bool FanCalibration_Init(void)
{
    Table *t = &scratch;
    memset(t, 0, sizeof(*t));
    bool commissioned = false;
    slot = -1;
    uploading = false;
    /* Never erase other commissioning/configuration data on an NVS init error. */
    if (nvs_flash_init() != ESP_OK)
    {
        publish(t, false);
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) == ESP_OK)
    {
        uint8_t selected;
        if (nvs_get_u8(h, NVS_KEY_SELECTOR, &selected) == ESP_OK && selected < 2 &&
            read_slot(h, selected, t))
        {
            slot = selected;
            commissioned = read_commissioned(h, t);
        }
        else
        {
            memset(t, 0, sizeof(*t));
        }
        nvs_close(h);
    }
    publish(t, commissioned);
    return slot >= 0;
}

///////////////////////////////////////////////////////////////////////////////
// Module-specific functionality

///////////////////////////////////////////////////////////////////////////////
// FanCalibration_ControlGate()

bool FanCalibration_ControlGate(bool safe_stopped)
{
    portENTER_CRITICAL(&mux);
    gate_granted = gate_requested && safe_stopped;
    bool held = gate_requested;
    portEXIT_CRITICAL(&mux);
    return held;
}

///////////////////////////////////////////////////////////////////////////////
// acquire_gate()

static bool acquire_gate(void)
{
    portENTER_CRITICAL(&mux);
    gate_requested = true;
    gate_granted = false;
    portEXIT_CRITICAL(&mux);
    for (int i = 0; i < GATE_POLL_COUNT; i++)
    {
        vTaskDelay(pdMS_TO_TICKS(GATE_POLL_MS));
        portENTER_CRITICAL(&mux);
        bool ok = gate_granted;
        portEXIT_CRITICAL(&mux);
        if (ok)
        {
            return true;
        }
    }
    portENTER_CRITICAL(&mux);
    gate_requested = false;
    portEXIT_CRITICAL(&mux);
    return false;
}

///////////////////////////////////////////////////////////////////////////////
// crc_bytes()

/* CRC-32/ISO-HDLC over the little-endian bytes of value. */
static uint32_t crc_bytes(uint32_t crc, uint32_t value, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; i++)
    {
        crc ^= (value >> (8u * i)) & 0xffu;
        for (int b = 0; b < 8; b++)
        {
            crc = (crc >> 1) ^ ((crc & 1u) ? CRC32_POLYNOMIAL : 0u);
        }
    }
    return crc;
}

///////////////////////////////////////////////////////////////////////////////
// FanCalibration_Checksum()

/*
 * Format 1: u16 version, u16 count, count x (u32 velocity, u32 frequency).
 * Format 2 appends u16 model_count, u32 lambda_ms, u32 range_min_mmps,
 * u32 range_max_mmps and per model u16 segment followed by u32 gain, tau,
 * delay, r2, uncertainty and delay uncertainty. The format-1 prefix is
 * unchanged, so existing format-1 CRCs stay valid.
 */
uint32_t FanCalibration_Checksum(const FanCalibrationData *t)
{
    uint32_t c = 0xffffffffu;
    unsigned count = t->count <= FAN_CAL_MAX_POINTS ? t->count : FAN_CAL_MAX_POINTS;
    c = crc_bytes(c, t->version, 2);
    c = crc_bytes(c, t->count, 2);
    for (unsigned j = 0; j < count; j++)
    {
        c = crc_bytes(c, t->point[j].velocity_mmps, 4);
        c = crc_bytes(c, t->point[j].frequency_mhz, 4);
    }
    if (t->version != FAN_CAL_SCHEDULE_VERSION)
    {
        return c ^ 0xffffffffu;
    }
    unsigned models = t->model_count <= FAN_CAL_MAX_MODELS ? t->model_count : FAN_CAL_MAX_MODELS;
    c = crc_bytes(c, t->model_count, 2);
    c = crc_bytes(c, t->lambda_ms, 4);
    c = crc_bytes(c, t->range_min_mmps, 4);
    c = crc_bytes(c, t->range_max_mmps, 4);
    for (unsigned j = 0; j < models; j++)
    {
        const FanCalibrationModel *m = &t->model[j];
        c = crc_bytes(c, m->segment, 2);
        c = crc_bytes(c, m->gain_umps_per_hz, 4);
        c = crc_bytes(c, m->tau_ms, 4);
        c = crc_bytes(c, m->delay_ms, 4);
        c = crc_bytes(c, m->fit_r2_permille, 4);
        c = crc_bytes(c, m->uncertainty_permille, 4);
        c = crc_bytes(c, m->delay_uncertainty_ms, 4);
    }
    return c ^ 0xffffffffu;
}

///////////////////////////////////////////////////////////////////////////////
// midpoint_mmps()

static uint32_t midpoint_mmps(const Table *t, unsigned segment)
{
    return (t->point[segment].velocity_mmps + t->point[segment + 1u].velocity_mmps) / 2u;
}

///////////////////////////////////////////////////////////////////////////////
// model_valid()

/* Plausibility and identification-quality limits; see AppConfig.h. */
static bool model_valid(const Table *t, unsigned index)
{
    const FanCalibrationModel *m = &t->model[index];
    /* Contiguous: a gap would interpolate across an unvalidated region. */
    if (m->segment + 1u >= t->count || m->segment != t->model[0].segment + index)
    {
        return false;
    }
    if (m->gain_umps_per_hz < SCHEDULE_MIN_GAIN_UMPS_PER_HZ ||
        m->gain_umps_per_hz > SCHEDULE_MAX_GAIN_UMPS_PER_HZ || m->tau_ms < SCHEDULE_MIN_TAU_MS ||
        m->tau_ms > SCHEDULE_MAX_TAU_MS || m->delay_ms > SCHEDULE_MAX_DELAY_MS)
    {
        return false;
    }
    if (m->fit_r2_permille < SCHEDULE_MIN_FIT_R2_PERMILLE || m->fit_r2_permille > 1000u ||
        m->uncertainty_permille > SCHEDULE_MAX_UNCERTAINTY_PERMILLE)
    {
        return false;
    }
    /* Both terms are at most 70 s in ms, so the products fit in uint32_t. */
    return 1000u * m->delay_uncertainty_ms <=
           SCHEDULE_MAX_DELAY_UNCERTAINTY_PERMILLE * (t->lambda_ms + m->delay_ms);
}

///////////////////////////////////////////////////////////////////////////////
// FanCalibration_Validate()

bool FanCalibration_Validate(const FanCalibrationData *t)
{
    if (!t || (t->version != FAN_CAL_VERSION && t->version != FAN_CAL_SCHEDULE_VERSION) ||
        t->count < 2 || t->count > FAN_CAL_MAX_POINTS)
    {
        return false;
    }
    for (unsigned i = 0; i < t->count; i++)
    {
        const FanCalibrationPoint p = t->point[i];
        if (!p.velocity_mmps || p.velocity_mmps > FAN_CAL_MAX_VELOCITY_MMPS || !p.frequency_mhz ||
            p.frequency_mhz > FAN_CAL_MAX_FREQUENCY_MHZ)
        {
            return false;
        }
        if (i && (p.velocity_mmps <= t->point[i - 1].velocity_mmps ||
                  p.frequency_mhz <= t->point[i - 1].frequency_mhz))
        {
            return false;
        }
    }
    if (t->version == FAN_CAL_VERSION)
    {
        if (t->model_count || t->lambda_ms || t->range_min_mmps || t->range_max_mmps)
        {
            return false;
        }
    }
    else
    {
        if (t->model_count < SCHEDULE_MIN_MODELS || t->model_count > t->count - 1u ||
            t->lambda_ms < SCHEDULE_MIN_LAMBDA_MS || t->lambda_ms > SCHEDULE_MAX_LAMBDA_MS)
        {
            return false;
        }
        for (unsigned j = 0; j < t->model_count; j++)
        {
            if (!model_valid(t, j))
            {
                return false;
            }
        }
        /* The approved range must be exactly the identified range. */
        if (t->range_min_mmps != midpoint_mmps(t, t->model[0].segment) ||
            t->range_max_mmps != midpoint_mmps(t, t->model[t->model_count - 1u].segment))
        {
            return false;
        }
    }
    return FanCalibration_Checksum(t) == t->crc;
}

///////////////////////////////////////////////////////////////////////////////
// publish()

static void publish(const Table *t, bool commissioned)
{
    portENTER_CRITICAL(&mux);
    active = *t;
    active_commissioned = commissioned && t->version == FAN_CAL_SCHEDULE_VERSION;
    generation++;
    portEXIT_CRITICAL(&mux);
}

///////////////////////////////////////////////////////////////////////////////
// publish_uncommissioned()

/* Keeps the active configuration but withdraws its commissioning. */
static void publish_uncommissioned(void)
{
    portENTER_CRITICAL(&mux);
    active_commissioned = false;
    generation++;
    portEXIT_CRITICAL(&mux);
}

///////////////////////////////////////////////////////////////////////////////
// read_slot()

static bool read_slot(nvs_handle_t h, int s, Table *t)
{
    const char *key = s ? "slot_b" : "slot_a";
    size_t size = 0;
    memset(t, 0, sizeof(*t));
    /* Size query first: format-1 slots are a different, shorter blob. */
    if (nvs_get_blob(h, key, NULL, &size) != ESP_OK)
    {
        return false;
    }
    if (size == sizeof(LegacyTable))
    {
        LegacyTable legacy;
        if (nvs_get_blob(h, key, &legacy, &size) != ESP_OK || size != sizeof(legacy) ||
            legacy.version != FAN_CAL_VERSION)
        {
            return false;
        }
        /* Migration in RAM only: same points and same CRC, no models. */
        t->version = legacy.version;
        t->count = legacy.count;
        t->crc = legacy.crc;
        memcpy(t->point, legacy.point, sizeof(t->point));
    }
    else if (size != sizeof(*t) || nvs_get_blob(h, key, t, &size) != ESP_OK ||
             size != sizeof(*t))
    {
        return false;
    }
    return FanCalibration_Validate(t);
}

///////////////////////////////////////////////////////////////////////////////
// read_commissioned()

static bool read_commissioned(nvs_handle_t h, const Table *t)
{
    uint32_t crc = 0;
    return t->version == FAN_CAL_SCHEDULE_VERSION &&
           nvs_get_u32(h, NVS_KEY_COMMISSIONED, &crc) == ESP_OK && crc == t->crc;
}

///////////////////////////////////////////////////////////////////////////////
// FanCalibration_GetStatus()

void FanCalibration_GetStatus(FanCalibrationStatus *s)
{
    if (!s)
    {
        return;
    }
    portENTER_CRITICAL(&mux);
    *s = (FanCalibrationStatus){.valid = active.count >= 2,
                                .schedule_valid = active.version == FAN_CAL_SCHEDULE_VERSION &&
                                                  active.model_count >= SCHEDULE_MIN_MODELS,
                                .commissioned = active_commissioned,
                                .points = active.count,
                                .version = active.count >= 2 ? active.version : 0,
                                .models = active.model_count,
                                .crc = active.crc,
                                .lambda_ms = active.lambda_ms,
                                .range_min_mmps = active.range_min_mmps,
                                .range_max_mmps = active.range_max_mmps,
                                .generation = generation};
    portEXIT_CRITICAL(&mux);
}

///////////////////////////////////////////////////////////////////////////////
// FanCalibration_GetData()

void FanCalibration_GetData(FanCalibrationData *out, uint32_t *out_generation)
{
    if (!out)
    {
        return;
    }
    portENTER_CRITICAL(&mux);
    *out = active;
    if (out_generation)
    {
        *out_generation = generation;
    }
    portEXIT_CRITICAL(&mux);
}

///////////////////////////////////////////////////////////////////////////////
// FanCalibration_IsValid()

bool FanCalibration_IsValid(void)
{
    FanCalibrationStatus s;
    FanCalibration_GetStatus(&s);
    return s.valid;
}

///////////////////////////////////////////////////////////////////////////////
// FanCalibration_GetBaseFrequency()

float FanCalibration_GetBaseFrequency(float v, float fallback)
{
    FanCalibrationPoint p[FAN_CAL_MAX_POINTS];
    unsigned count;
    portENTER_CRITICAL(&mux);
    count = active.count;
    memcpy(p, active.point, sizeof(p));
    portEXIT_CRITICAL(&mux);
    if (!count || !isfinite(v) || v < 0)
    {
        return fallback;
    }
    float mm = v * 1000;
    if (mm < p[0].velocity_mmps)
    {
        /* Blend the physical model into the measured endpoint; zero is not a
         * measured point. */
        float w = mm / p[0].velocity_mmps;
        return (1 - w) * fallback + w * p[0].frequency_mhz / 1000.0f;
    }
    for (unsigned i = 1; i < count; i++)
    {
        if (mm < p[i].velocity_mmps)
        {
            FanCalibrationPoint a = p[i - 1], b = p[i];
            return (a.frequency_mhz + (mm - a.velocity_mmps) *
                                          (b.frequency_mhz - a.frequency_mhz) /
                                          (b.velocity_mmps - a.velocity_mmps)) /
                   1000.0f;
        }
    }
    return p[count - 1].frequency_mhz / 1000.0f;
}

///////////////////////////////////////////////////////////////////////////////
// store()

/*
 * Atomic activation: 1. write and verify the inactive slot; 2. clear the
 * commissioning status; 3. switch the selector. An interruption before 3
 * keeps the previous configuration active (after 2 it is no longer marked
 * commissioned, the safe direction). Every new upload must be commissioned
 * again, even when it is byte-identical to an earlier one.
 */
static bool store(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK)
    {
        return false;
    }
    int next = slot == 0 ? 1 : 0;
    Table *verify = &scratch;
    esp_err_t erased = ESP_OK;
    bool ok =
        nvs_set_blob(h, next ? "slot_b" : "slot_a", &staging, sizeof(staging)) == ESP_OK &&
        nvs_commit(h) == ESP_OK && read_slot(h, next, verify) &&
        memcmp(verify, &staging, sizeof(*verify)) == 0;
    if (ok)
    {
        erased = nvs_erase_key(h, NVS_KEY_COMMISSIONED);
        ok = (erased == ESP_OK || erased == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(h) == ESP_OK;
    }
    if (ok && slot >= 0)
    {
        /* The old configuration stays active until step 3: publish it as
         * uncommissioned so RAM matches NVS if step 3 fails. */
        publish_uncommissioned();
    }
    ok = ok && nvs_set_u8(h, NVS_KEY_SELECTOR, (uint8_t)next) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (ok)
    {
        slot = next;
        publish(verify, false);
    }
    return ok;
}

///////////////////////////////////////////////////////////////////////////////
// commission()

static bool commission(uint32_t crc)
{
    Table *current = &scratch;
    FanCalibration_GetData(current, NULL);
    if (current->version != FAN_CAL_SCHEDULE_VERSION || current->crc != crc ||
        !FanCalibration_Validate(current))
    {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK)
    {
        return false;
    }
    uint32_t readback = 0;
    bool ok = nvs_set_u32(h, NVS_KEY_COMMISSIONED, crc) == ESP_OK && nvs_commit(h) == ESP_OK &&
              nvs_get_u32(h, NVS_KEY_COMMISSIONED, &readback) == ESP_OK && readback == crc;
    nvs_close(h);
    if (ok)
    {
        publish(current, true);
    }
    return ok;
}

///////////////////////////////////////////////////////////////////////////////
// numbers()

static bool numbers(const char *s, uint32_t *v, int n)
{
    for (int i = 0; i < n; i++)
    {
        if (*s++ != ' ' || *s < '0' || *s > '9')
        {
            return false;
        }
        errno = 0;
        char *end;
        unsigned long long x = strtoull(s, &end, 10);
        if (errno || x > UINT32_MAX)
        {
            return false;
        }
        v[i] = (uint32_t)x;
        s = end;
    }
    return !*s;
}

///////////////////////////////////////////////////////////////////////////////
// FanCalibration_HandleCommand()

/*
 * PiCommunicationTask only. Every mutating command needs READY with stopped
 * V20 feedback and the control gate; uploads are staged in RAM and become
 * persistent only through CAL_COMMIT.
 */
bool FanCalibration_HandleCommand(const char *cmd, bool ready, bool stopped, char *out, size_t size)
{
    const char *answer = "ERR CAL_SYNTAX\n";
    uint32_t v[8];
    if (!strcmp(cmd, "CAL_INFO"))
    {
        FanCalibrationStatus s;
        FanCalibration_GetStatus(&s);
        snprintf(out, size,
                 "OK CAL_INFO cal_valid=%d cal_active=%d cal_points=%u cal_crc=%lu "
                 "cal_version=%u cal_source=%s cal_models=%u cal_lambda_ms=%lu "
                 "cal_range_min_mmps=%lu cal_range_max_mmps=%lu cal_commissioned=%d\n",
                 s.valid, s.valid, s.points, (unsigned long)s.crc, s.version,
                 s.valid ? "CALIBRATED" : "DEFAULT", s.models, (unsigned long)s.lambda_ms,
                 (unsigned long)s.range_min_mmps, (unsigned long)s.range_max_mmps,
                 s.commissioned);
        return true;
    }
    bool held = false;
    if (strcmp(cmd, "CAL_ABORT") && ready && stopped)
    {
        held = acquire_gate();
        ready = held;
    }
    if (!strcmp(cmd, "CAL_ABORT"))
    {
        uploading = false;
        received = 0;
        models_received = 0;
        answer = "OK CAL_ABORT\n";
    }
    else if (!ready || !stopped)
    {
        uploading = false;
        answer = "ERR CAL_READY_STOPPED_REQUIRED\n";
    }
    else if (!strncmp(cmd, "CAL_BEGIN", 9) &&
             (numbers(cmd + 9, v, 3) || numbers(cmd + 9, v, 7)))
    {
        const bool legacy = numbers(cmd + 9, v, 3);
        uploading = false;
        if (legacy && v[0] == FAN_CAL_VERSION && v[1] >= 2 && v[1] <= FAN_CAL_MAX_POINTS)
        {
            memset(&staging, 0, sizeof(staging));
            staging.version = (uint16_t)v[0];
            staging.count = (uint16_t)v[1];
            staging.crc = v[2];
            uploading = true;
        }
        else if (!legacy && v[0] == FAN_CAL_SCHEDULE_VERSION && v[1] >= 2 &&
                 v[1] <= FAN_CAL_MAX_POINTS && v[2] >= SCHEDULE_MIN_MODELS && v[2] < v[1])
        {
            memset(&staging, 0, sizeof(staging));
            staging.version = (uint16_t)v[0];
            staging.count = (uint16_t)v[1];
            staging.model_count = (uint16_t)v[2];
            staging.lambda_ms = v[3];
            staging.range_min_mmps = v[4];
            staging.range_max_mmps = v[5];
            staging.crc = v[6];
            uploading = true;
        }
        received = 0;
        models_received = 0;
        answer = uploading ? "OK CAL_BEGIN\n" : "ERR CAL_SYNTAX\n";
    }
    else if (!strncmp(cmd, "CAL_POINT", 9) && numbers(cmd + 9, v, 3))
    {
        if (uploading && v[0] < staging.count && !(received & (1u << v[0])) && v[1] > 0 &&
            v[1] <= FAN_CAL_MAX_VELOCITY_MMPS && v[2] >= FAN_CAL_MIN_UPLOAD_FREQUENCY_MHZ && v[2] <= FAN_CAL_MAX_FREQUENCY_MHZ)
        {
            staging.point[v[0]] = (FanCalibrationPoint){v[1], v[2]};
            received |= 1u << v[0];
            answer = "OK CAL_POINT\n";
        }
    }
    else if (!strncmp(cmd, "CAL_MODEL", 9) && numbers(cmd + 9, v, 8))
    {
        if (uploading && staging.version == FAN_CAL_SCHEDULE_VERSION &&
            v[0] < staging.model_count && !(models_received & (1u << v[0])) &&
            v[1] < FAN_CAL_MAX_MODELS)
        {
            staging.model[v[0]] = (FanCalibrationModel){.segment = (uint16_t)v[1],
                                                        .gain_umps_per_hz = v[2],
                                                        .tau_ms = v[3],
                                                        .delay_ms = v[4],
                                                        .fit_r2_permille = v[5],
                                                        .uncertainty_permille = v[6],
                                                        .delay_uncertainty_ms = v[7]};
            models_received |= 1u << v[0];
            answer = "OK CAL_MODEL\n";
        }
    }
    else if (!strcmp(cmd, "CAL_COMMIT"))
    {
        const uint32_t models_expected =
            staging.model_count ? (UINT32_MAX >> (32u - staging.model_count)) : 0u;
        if (uploading && received == (UINT32_MAX >> (32u - staging.count)) &&
            models_received == models_expected && FanCalibration_Validate(&staging))
        {
            answer = store() ? "OK CAL_COMMIT\n" : "ERR CAL_STORAGE\n";
        }
        else
        {
            answer = "ERR CAL_INVALID\n";
        }
        uploading = false;
    }
    else if (!strncmp(cmd, "CAL_COMMISSION", 14) && numbers(cmd + 14, v, 1))
    {
        uploading = false;
        answer = commission(v[0]) ? "OK CAL_COMMISSION\n" : "ERR CAL_COMMISSION\n";
    }
    else if (!strcmp(cmd, "CAL_RESET"))
    {
        nvs_handle_t h;
        answer = "ERR CAL_STORAGE\n";
        if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK)
        {
            bool ok = nvs_erase_all(h) == ESP_OK && nvs_commit(h) == ESP_OK;
            nvs_close(h);
            if (ok)
            {
                memset(&scratch, 0, sizeof(scratch));
                publish(&scratch, false);
                slot = -1;
                uploading = false;
                answer = "OK CAL_RESET\n";
            }
        }
    }
    if (held)
    {
        portENTER_CRITICAL(&mux);
        gate_requested = false;
        portEXIT_CRITICAL(&mux);
    }
    snprintf(out, size, "%s", answer);
    return strncmp(answer, "OK", 2) == 0;
}
