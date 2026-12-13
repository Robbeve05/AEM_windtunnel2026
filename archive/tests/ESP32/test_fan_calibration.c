/*
 * test_fan_calibration.c
 * Persistent fan calibration: format-1 compatibility and migration, format-2
 * gain-schedule configuration, CRC, validation, interrupted uploads, NVS
 * failure injection, reboot recovery and commissioning binding. Synthetic
 * data only; host NVS mock, not real flash power-failure behaviour.
 *
 * Author: R.E. van Eekelen
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../../ESP32/src/FanCalibration.c"

/* Simulated NVS: two blob slots of any size, selector and commissioning key. */
static unsigned char blob[2][sizeof(Table)];
static size_t blob_size[2];
static int selected = -1;
static bool commissioned_present;
static uint32_t commissioned_value;
static bool fail_write, fail_readback, fail_selector, fail_erase_key, fail_commission_write;
static bool safe = true;

int nvs_flash_init(void)
{
    return 0;
}
int nvs_open(const char *n, int mode, nvs_handle_t *h)
{
    (void)n;
    (void)mode;
    *h = 1;
    return 0;
}
void nvs_close(nvs_handle_t h)
{
    (void)h;
}
int nvs_get_blob(nvs_handle_t h, const char *k, void *p, size_t *n)
{
    (void)h;
    int i = !strcmp(k, "slot_b");
    if (fail_readback || !blob_size[i])
        return 1;
    if (!p)
    {
        *n = blob_size[i];
        return 0;
    }
    if (*n < blob_size[i])
        return 1;
    memcpy(p, blob[i], blob_size[i]);
    *n = blob_size[i];
    return 0;
}
int nvs_set_blob(nvs_handle_t h, const char *k, const void *p, size_t n)
{
    (void)h;
    assert(n == sizeof(Table));
    if (fail_write)
        return 1;
    int i = !strcmp(k, "slot_b");
    memcpy(blob[i], p, n);
    blob_size[i] = n;
    return 0;
}
int nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v)
{
    (void)h;
    (void)k;
    if (selected < 0)
        return 1;
    *v = (uint8_t)selected;
    return 0;
}
int nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v)
{
    (void)h;
    (void)k;
    if (fail_selector)
        return 1;
    selected = v;
    return 0;
}
int nvs_get_u32(nvs_handle_t h, const char *k, uint32_t *v)
{
    (void)h;
    assert(!strcmp(k, "commissioned"));
    if (!commissioned_present)
        return ESP_ERR_NVS_NOT_FOUND;
    *v = commissioned_value;
    return 0;
}
int nvs_set_u32(nvs_handle_t h, const char *k, uint32_t v)
{
    (void)h;
    assert(!strcmp(k, "commissioned"));
    if (fail_commission_write)
        return 1;
    commissioned_present = true;
    commissioned_value = v;
    return 0;
}
int nvs_erase_key(nvs_handle_t h, const char *k)
{
    (void)h;
    assert(!strcmp(k, "commissioned"));
    if (fail_erase_key)
        return 1;
    if (!commissioned_present)
        return ESP_ERR_NVS_NOT_FOUND;
    commissioned_present = false;
    return 0;
}
int nvs_commit(nvs_handle_t h)
{
    (void)h;
    return 0;
}
int nvs_erase_all(nvs_handle_t h)
{
    (void)h;
    selected = -1;
    commissioned_present = false;
    memset(blob_size, 0, sizeof(blob_size));
    return 0;
}
void vTaskDelay(TickType_t t)
{
    (void)t;
    FanCalibration_ControlGate(safe);
}

static bool command(const char *c)
{
    char reply[320];
    return FanCalibration_HandleCommand(c, true, true, reply, sizeof(reply));
}

static bool upload_points(const Table *t)
{
    char cmd[100];
    for (unsigned i = 0; i < t->count; i++)
    {
        snprintf(cmd, sizeof(cmd), "CAL_POINT %u %lu %lu", i,
                 (unsigned long)t->point[i].velocity_mmps, (unsigned long)t->point[i].frequency_mhz);
        if (!command(cmd))
            return false;
    }
    return true;
}

/* Format 1, exactly as the existing HMI uploads it. */
static void upload_v1(const Table *t)
{
    char cmd[100];
    snprintf(cmd, sizeof(cmd), "CAL_BEGIN 1 %u %lu", t->count, (unsigned long)t->crc);
    assert(command(cmd));
    assert(upload_points(t));
}

static void begin_v2(const Table *t)
{
    char cmd[120];
    snprintf(cmd, sizeof(cmd), "CAL_BEGIN 2 %u %u %lu %lu %lu %lu", t->count, t->model_count,
             (unsigned long)t->lambda_ms, (unsigned long)t->range_min_mmps,
             (unsigned long)t->range_max_mmps, (unsigned long)t->crc);
    assert(strlen(cmd) < 96); /* PiCommunicationTask line buffer */
    assert(command(cmd));
}

static bool upload_models(const Table *t)
{
    char cmd[120];
    for (unsigned j = 0; j < t->model_count; j++)
    {
        const FanCalibrationModel *m = &t->model[j];
        snprintf(cmd, sizeof(cmd), "CAL_MODEL %u %u %lu %lu %lu %lu %lu %lu", j, m->segment,
                 (unsigned long)m->gain_umps_per_hz, (unsigned long)m->tau_ms,
                 (unsigned long)m->delay_ms, (unsigned long)m->fit_r2_permille,
                 (unsigned long)m->uncertainty_permille, (unsigned long)m->delay_uncertainty_ms);
        assert(strlen(cmd) < 96);
        if (!command(cmd))
            return false;
    }
    return true;
}

static void upload_v2(const Table *t)
{
    begin_v2(t);
    assert(upload_points(t));
    assert(upload_models(t));
}

/* Synthetic 5-point schedule, 4 contiguous models (not tunnel data). */
static Table synthetic_v2(void)
{
    Table t = {.version = 2, .count = 5, .model_count = 4, .lambda_ms = 1500};
    const uint32_t v[5] = {8000, 12000, 16000, 20000, 24000};
    const uint32_t f[5] = {10000, 15000, 20000, 25000, 30000};
    for (unsigned i = 0; i < 5; i++)
        t.point[i] = (FanCalibrationPoint){v[i], f[i]};
    for (unsigned j = 0; j < 4; j++)
        t.model[j] = (FanCalibrationModel){.segment = (uint16_t)j,
                                           .gain_umps_per_hz = 800000u - 20000u * j,
                                           .tau_ms = 3000u - 200u * j,
                                           .delay_ms = 300,
                                           .fit_r2_permille = 950,
                                           .uncertainty_permille = 80,
                                           .delay_uncertainty_ms = 100};
    t.range_min_mmps = (v[0] + v[1]) / 2;
    t.range_max_mmps = (v[3] + v[4]) / 2;
    t.crc = FanCalibration_Checksum(&t);
    return t;
}

static void reboot(void)
{
    memset(&active, 0, sizeof(active));
    active_commissioned = false;
    (void)FanCalibration_Init();
}

static void status(FanCalibrationStatus *s)
{
    FanCalibration_GetStatus(s);
}

static void test_format1_compatibility(void)
{
    assert(!FanCalibration_Init());
    assert(FanCalibration_GetBaseFrequency(5, 12) == 12);
    Table t = {.version = 1, .count = 2, .point = {{10000, 10000}, {20000, 25000}}};
    t.crc = FanCalibration_Checksum(&t);
    assert(t.crc == 364007285u); /* Shared vector, also tested in Python. */
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "CAL_BEGIN 1 2 %lu", (unsigned long)t.crc);
    assert(command(cmd));
    assert(!command("CAL_COMMIT")); /* Incomplete upload. */
    assert(!FanCalibration_IsValid());
    upload_v1(&t);
    assert(!command("CAL_POINT 0 10000 10000")); /* Duplicate index. */
    /* New uploads: no static point below the minimum running frequency. A
     * stored table is still validated against the storage limits only. */
    {
        Table low = t;
        low.point[0].frequency_mhz = FAN_CAL_MIN_UPLOAD_FREQUENCY_MHZ - 1;
        low.crc = FanCalibration_Checksum(&low);
        assert(FanCalibration_Validate(&low));
    }
    assert(command("CAL_COMMIT"));
    assert(FanCalibration_IsValid());
    assert(FanCalibration_GetBaseFrequency(15, 1) == 17.5f);
    assert(FanCalibration_GetBaseFrequency(10, 1) == 10.0f); /* Exact breakpoint. */
    assert(FanCalibration_GetBaseFrequency(100, 1) == 25);
    assert(FanCalibration_GetBaseFrequency(5, 4) == 7);
    FanCalibrationStatus s;
    status(&s);
    assert(s.valid && !s.schedule_valid && !s.commissioned && s.version == 1 && s.models == 0);
    reboot();
    assert(FanCalibration_GetBaseFrequency(15, 1) == 17.5f);
    /* NVS write failure, then readback failure: active table preserved. */
    t.point[1].frequency_mhz = 30000;
    t.crc = FanCalibration_Checksum(&t);
    upload_v1(&t);
    fail_write = true;
    assert(!command("CAL_COMMIT"));
    fail_write = false;
    reboot();
    assert(FanCalibration_GetBaseFrequency(15, 1) == 17.5f);
    upload_v1(&t);
    fail_readback = true;
    assert(!command("CAL_COMMIT"));
    fail_readback = false;
    reboot();
    assert(FanCalibration_GetBaseFrequency(15, 1) == 17.5f);
    t.crc++;
    upload_v1(&t);
    assert(!command("CAL_COMMIT")); /* CRC mismatch. */
    t.point[1].velocity_mmps = 10000;
    t.crc = FanCalibration_Checksum(&t);
    upload_v1(&t);
    assert(!command("CAL_COMMIT")); /* Non-monotonic. */
    assert(FanCalibration_IsValid());
    puts("PASS format 1: CRC vector, interpolation, exact breakpoint, incomplete/duplicate/"
         "CRC/non-monotonic rejection, NVS write/readback failure and reboot");
}

static void test_legacy_blob_migration(void)
{
    /* A 264-byte slot written by format-1 firmware is read and migrated. */
    LegacyTable legacy = {.version = 1, .count = 2, .point = {{10000, 10000}, {20000, 25000}}};
    legacy.crc = 364007285u;
    memset(blob_size, 0, sizeof(blob_size));
    memcpy(blob[1], &legacy, sizeof(legacy));
    blob_size[1] = sizeof(legacy);
    selected = 1;
    commissioned_present = false;
    reboot();
    FanCalibrationStatus s;
    status(&s);
    assert(s.valid && s.version == 1 && s.crc == 364007285u && !s.schedule_valid);
    assert(FanCalibration_GetBaseFrequency(15, 1) == 17.5f);
    /* A corrupted legacy blob is rejected (DEFAULT, no static table). */
    ((LegacyTable *)blob[1])->point[1].frequency_mhz = 26000;
    reboot();
    assert(!FanCalibration_IsValid());
    puts("PASS existing format-1 NVS blob migrated in RAM with unchanged CRC; corrupted blob "
         "rejected");
}

static void test_format2_schedule(void)
{
    assert(command("CAL_RESET"));
    Table t = synthetic_v2();
    upload_v2(&t);
    assert(command("CAL_COMMIT"));
    FanCalibrationStatus s;
    status(&s);
    assert(s.valid && s.schedule_valid && !s.commissioned && s.version == 2 && s.models == 4 &&
           s.lambda_ms == 1500 && s.range_min_mmps == 10000 && s.range_max_mmps == 22000 &&
           s.crc == t.crc);
    FanCalibrationData d;
    uint32_t generation = 0;
    FanCalibration_GetData(&d, &generation);
    assert(!memcmp(&d, &t, sizeof(d)) && generation == s.generation);
    reboot();
    status(&s);
    assert(s.schedule_valid && s.crc == t.crc && !s.commissioned);
    puts("PASS format 2: static table, 4 local models, lambda and range stored, reloaded after "
         "restart");
}

static void expect_rejected(Table t, const char *what)
{
    t.crc = FanCalibration_Checksum(&t);
    FanCalibrationStatus before, after;
    status(&before);
    begin_v2(&t);
    assert(upload_points(&t));
    (void)upload_models(&t);
    if (command("CAL_COMMIT"))
    {
        printf("unexpectedly accepted: %s\n", what);
        assert(0);
    }
    status(&after);
    assert(after.crc == before.crc && after.generation == before.generation);
}

static void test_invalid_models(void)
{
    Table good = synthetic_v2(), t;
    t = good;
    t.model[1].gain_umps_per_hz = 0;
    expect_rejected(t, "zero gain");
    t = good;
    t.model[2].tau_ms = 0;
    expect_rejected(t, "zero tau");
    t = good;
    t.model[0].delay_ms = SCHEDULE_MAX_DELAY_MS + 1;
    expect_rejected(t, "excessive delay");
    t = good;
    t.model[3].fit_r2_permille = SCHEDULE_MIN_FIT_R2_PERMILLE - 1;
    expect_rejected(t, "poor fit");
    t = good;
    t.model[3].uncertainty_permille = SCHEDULE_MAX_UNCERTAINTY_PERMILLE + 1;
    expect_rejected(t, "uncertain model");
    t = good;
    t.model[1].delay_uncertainty_ms = 1000; /* > 25 % of lambda + L = 1.8 s */
    expect_rejected(t, "uncertain delay");
    t = good;
    t.model[2].segment = 3; /* gap */
    expect_rejected(t, "non-contiguous segments");
    t = good;
    t.lambda_ms = 0;
    expect_rejected(t, "missing lambda");
    t = good;
    t.range_max_mmps += 1;
    expect_rejected(t, "range mismatch");
    t = good;
    t.point[2].velocity_mmps = 12000;
    expect_rejected(t, "non-monotonic static table");
    t = good;
    t.model_count = 1;
    t.range_max_mmps = t.range_min_mmps;
    /* One model is below SCHEDULE_MIN_MODELS: refused at CAL_BEGIN already. */
    t.crc = FanCalibration_Checksum(&t);
    char cmd[120];
    snprintf(cmd, sizeof(cmd), "CAL_BEGIN 2 5 1 1500 10000 10000 %lu", (unsigned long)t.crc);
    assert(!command(cmd));
    /* Missing model line: COMMIT refused. */
    t = good;
    begin_v2(&t);
    assert(upload_points(&t));
    assert(command("CAL_MODEL 0 0 800000 3000 300 950 80 100"));
    assert(!command("CAL_COMMIT"));
    /* CAL_MODEL is refused in a format-1 upload. */
    Table v1 = {.version = 1, .count = 2, .point = {{10000, 10000}, {20000, 25000}}};
    v1.crc = FanCalibration_Checksum(&v1);
    upload_v1(&v1);
    assert(!command("CAL_MODEL 0 0 800000 3000 300 950 80 100"));
    assert(command("CAL_ABORT"));
    assert(!command("CAL_COMMIT"));
    FanCalibrationStatus s;
    status(&s);
    assert(s.schedule_valid && s.crc == good.crc);
    puts("PASS invalid/missing dynamic parameters, gaps, range mismatch, non-monotonic data, "
         "missing model lines and aborted uploads keep the active configuration");
}

static void test_commissioning_binding(void)
{
    Table t = synthetic_v2();
    FanCalibrationStatus s;
    assert(!command("CAL_COMMISSION 12345")); /* Wrong CRC. */
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "CAL_COMMISSION %lu", (unsigned long)t.crc);
    safe = false;
    assert(!command(cmd)); /* Stopped-state gate not granted. */
    safe = true;
    fail_commission_write = true;
    assert(!command(cmd));
    fail_commission_write = false;
    status(&s);
    assert(!s.commissioned);
    assert(command(cmd));
    status(&s);
    assert(s.commissioned);
    reboot();
    status(&s);
    assert(s.commissioned && s.crc == t.crc); /* Survives power loss. */

    /* Changed lambda: new CRC, commissioning no longer applies. */
    Table changed = t;
    changed.lambda_ms = 2000;
    changed.crc = FanCalibration_Checksum(&changed);
    upload_v2(&changed);
    assert(command("CAL_COMMIT"));
    status(&s);
    assert(!s.commissioned && s.crc == changed.crc);
    reboot();
    status(&s);
    assert(!s.commissioned);

    /* Even an identical re-upload must be commissioned again. */
    snprintf(cmd, sizeof(cmd), "CAL_COMMISSION %lu", (unsigned long)changed.crc);
    assert(command(cmd));
    upload_v2(&changed);
    assert(command("CAL_COMMIT"));
    status(&s);
    assert(!s.commissioned);

    /* Interrupted activation after the slot write: selector write fails.
     * The previous configuration stays active but is no longer commissioned. */
    assert(command(cmd));
    upload_v2(&t);
    fail_selector = true;
    assert(!command("CAL_COMMIT"));
    fail_selector = false;
    status(&s);
    assert(s.crc == changed.crc && !s.commissioned);
    reboot();
    status(&s);
    assert(s.crc == changed.crc && !s.commissioned);

    /* Erase of the commissioning key fails: nothing changes. */
    assert(command(cmd));
    upload_v2(&t);
    fail_erase_key = true;
    assert(!command("CAL_COMMIT"));
    fail_erase_key = false;
    reboot();
    status(&s);
    assert(s.crc == changed.crc && s.commissioned);

    /* Upload interrupted halfway (connection lost, no COMMIT): no effect. */
    begin_v2(&t);
    assert(upload_points(&t));
    reboot();
    status(&s);
    assert(s.crc == changed.crc && s.commissioned);
    assert(!command("CAL_COMMIT")); /* Staging was lost with the reboot. */

    /* A format-1 upload replaces the schedule: AUTO frequency loses it. */
    Table v1 = {.version = 1, .count = 2, .point = {{10000, 10000}, {20000, 25000}}};
    v1.crc = FanCalibration_Checksum(&v1);
    upload_v1(&v1);
    assert(command("CAL_COMMIT"));
    status(&s);
    assert(s.valid && !s.schedule_valid && !s.commissioned);
    snprintf(cmd, sizeof(cmd), "CAL_COMMISSION %lu", (unsigned long)v1.crc);
    assert(!command(cmd)); /* Static-only data cannot be commissioned. */

    safe = false;
    assert(!command("CAL_RESET"));
    assert(FanCalibration_IsValid());
    safe = true;
    assert(command("CAL_RESET"));
    assert(!FanCalibration_IsValid());
    reboot();
    assert(!FanCalibration_IsValid());
    assert(!command("CAL_BEGIN 65537 2 0"));
    assert(!command("CAL_BEGIN 1 33 0"));
    assert(!command("CAL_BEGIN 3 5 4 1500 10000 22000 0"));
    puts("PASS commissioning bound to CRC, survives restart, invalidated by changed or re-"
         "uploaded configuration, interrupted activation recovery, reset and control gate");
}

static void test_crc_vector(void)
{
    /* Shared with HMI tests (test_fan_dynamics.py): format-2 CRC vector. */
    Table t = synthetic_v2();
    printf("Format-2 CRC vector: %lu\n", (unsigned long)t.crc);
    assert(t.crc == 4061865016u);
}

/* Calibration may only use the continuous running band: a new upload with a
 * static point below FREQUENCY_MIN_RUNNING_HZ is refused point by point. */
static void test_upload_minimum_frequency(void)
{
    assert(command("CAL_BEGIN 1 2 0"));
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "CAL_POINT 0 5000 %u", FAN_CAL_MIN_UPLOAD_FREQUENCY_MHZ - 1u);
    assert(!command(cmd));
    assert(!command("CAL_POINT 0 5000 5000"));
    snprintf(cmd, sizeof(cmd), "CAL_POINT 0 5000 %u", FAN_CAL_MIN_UPLOAD_FREQUENCY_MHZ);
    assert(command(cmd));
    assert(!command("CAL_POINT 1 30000 50001"));
    assert(!command("CAL_COMMIT")); /* incomplete and CRC 0: nothing activated */
    puts("PASS calibration upload refuses static points below the minimum running frequency");
}

int main(void)
{
    test_format1_compatibility();
    test_legacy_blob_migration();
    test_format2_schedule();
    test_invalid_models();
    test_commissioning_binding();
    test_crc_vector();
    test_upload_minimum_frequency();
    puts("PASS fan calibration persistence suite (synthetic data, simulated NVS)");
    return 0;
}
