///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * DigitalOutputs.c
 *
 * One logical image, one serialized output writer.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// System includes

#include "esp_log.h"
#include "esp_timer.h"
#include <stddef.h>

///////////////////////////////////////////////////////////////////////////////
// FreeRTOS includes

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "AppConfig.h"
#include "DigitalOutputs.h"
#include "I2CBus.h"
#include "SafetyIO.h"

///////////////////////////////////////////////////////////////////////////////
// Local definitions

#define OUTPUT_BIT(n) (1u << (n))
#define CHECK_BIT(n) _Static_assert((n) >= 0 && (n) <= 7, "Output index must be 0..7")
CHECK_BIT(VFD_ENABLE_DO_BIT);
CHECK_BIT(RED_INDICATOR_DO_BIT);
CHECK_BIT(GREEN_INDICATOR_DO_BIT);
CHECK_BIT(YELLOW_INDICATOR_DO_BIT);
CHECK_BIT(SPARE_DO5_BIT);
CHECK_BIT(SPARE_DO6_BIT);
CHECK_BIT(SPARE_DO7_BIT);
CHECK_BIT(SPARE_DO8_BIT);
_Static_assert((OUTPUT_BIT(VFD_ENABLE_DO_BIT) | OUTPUT_BIT(RED_INDICATOR_DO_BIT) |
                OUTPUT_BIT(GREEN_INDICATOR_DO_BIT) | OUTPUT_BIT(YELLOW_INDICATOR_DO_BIT) |
                OUTPUT_BIT(SPARE_DO5_BIT) | OUTPUT_BIT(SPARE_DO6_BIT) | OUTPUT_BIT(SPARE_DO7_BIT) |
                OUTPUT_BIT(SPARE_DO8_BIT)) == 0xffu,
               "All eight output assignments must be unique");
_Static_assert(BOARD_DO_ACTIVE_LEVEL == 0 || BOARD_DO_ACTIVE_LEVEL == 1,
               "Invalid board output polarity");
_Static_assert(VFD_ENABLE_ACTIVE_LEVEL == 0 || VFD_ENABLE_ACTIVE_LEVEL == 1,
               "Invalid VFD relay polarity");
_Static_assert(OUTPUT_ACK_HEARTBEAT_MS < OUTPUT_ACK_TIMEOUT_MS,
               "Output ACK heartbeat must precede its expiry threshold");
_Static_assert(OUTPUT_WRITER_LOCK_TIMEOUT_MS > 0u &&
                   OUTPUT_WRITER_LOCK_TIMEOUT_MS < OUTPUT_ACK_TIMEOUT_MS,
               "Output writer lock wait must be bounded below the ACK expiry");

///////////////////////////////////////////////////////////////////////////////
// File-local variables

static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t writer_lock;
static DigitalOutputStatus state;
static StatusIndicator status_indicators;
/* Incremented on every writer-lock timeout. A writer that held the lock across
 * a timeout must not report its own image as acknowledged. */
static uint32_t lock_timeout_generation;

///////////////////////////////////////////////////////////////////////////////
// Function prototypes

static void missing_ack_event(void);
static void set_output(uint8_t *image, unsigned bit, bool active, int active_level);
static uint8_t compose(bool vfd_requested, StatusIndicator indicators);
static bool write_image(uint8_t image, I2CTransactionEvent *event);
static void writer_lock_timeout(bool enabled, StatusIndicator indicators);

///////////////////////////////////////////////////////////////////////////////
// Initialization

///////////////////////////////////////////////////////////////////////////////
// DigitalOutputs_Init()

bool DigitalOutputs_Init(void)
{
    // Initialization is single-threaded before any producer exists.
    if (!writer_lock)
        writer_lock = xSemaphoreCreateMutex();
    if (!writer_lock)
    {
        ESP_LOGE("DigitalOutputs", "Output mutex allocation failed");
        return false;
    }
    portENTER_CRITICAL(&state_lock);
    state = (DigitalOutputStatus){0};
    const uint8_t inactive = compose(state.vfd_requested, status_indicators);
    state.requested_image = inactive;
    portEXIT_CRITICAL(&state_lock);
    // Load inactive latches before enabling any output direction, including relay
    // 11K3.
    I2CTransactionEvent transaction = {0};
    bool ok = write_image(inactive, &transaction);
    const bool image_written = ok;
#if !SIMULATION_MODE
    const uint8_t direction[] = {3, 0};
    if (ok)
        ok = I2CBus_WriteObserved(BOARD_DO_I2C_ADDRESS, direction, sizeof(direction), &transaction);
#endif
    portENTER_CRITICAL(&state_lock);
    state.initialized = state.confirmed_valid = state.write_ack_valid = ok;
    state.confirmed_image = inactive;
    state.last_written_valid = image_written;
    state.last_written_image = inactive;
    state.last_ack_us = ok ? transaction.timestamp_us : 0;
    state.vfd_acknowledged = false;
    if (!ok)
    {
        state.write_errors++;
        state.last_event = state.last_unhealthy_event = (OutputDiagnosticEvent){
            .valid = true,
            .timestamp_us = transaction.timestamp_us,
            .sequence = 1,
            .duration_us = transaction.duration_us,
            .address = BOARD_DO_I2C_ADDRESS,
            .operation = image_written ? OUTPUT_OP_DIRECTION : OUTPUT_OP_WRITE,
            .reason = OUTPUT_I2C_FAILURE,
            .driver_error = transaction.driver_error,
            .bus_result = transaction.result,
            .requested_image = inactive,
            .last_written_image = inactive,
            .last_written_valid = image_written};
    }
    portEXIT_CRITICAL(&state_lock);
    if (!ok)
        ESP_LOGE("DigitalOutputs",
                 "Inactive image/direction initialization failed; motor inhibited");
    return ok;
}

///////////////////////////////////////////////////////////////////////////////
// Module-specific functionality

///////////////////////////////////////////////////////////////////////////////
// set_output()

static void set_output(uint8_t *image, unsigned bit, bool active, int active_level)
{
    const uint8_t mask = OUTPUT_BIT(bit);
    const bool high = active ? active_level != 0 : active_level == 0;
    if (high)
        *image |= mask;
    else
        *image &= (uint8_t)~mask;
}

///////////////////////////////////////////////////////////////////////////////
// compose()

static uint8_t compose(bool vfd_requested, StatusIndicator indicators)
{
    uint8_t image = BOARD_DO_ACTIVE_LEVEL ? 0x00u : 0xffu;
    set_output(&image, RED_INDICATOR_DO_BIT, indicators.red, BOARD_DO_ACTIVE_LEVEL);
    set_output(&image, GREEN_INDICATOR_DO_BIT, indicators.green, BOARD_DO_ACTIVE_LEVEL);
    set_output(&image, YELLOW_INDICATOR_DO_BIT, indicators.amber, BOARD_DO_ACTIVE_LEVEL);
    set_output(&image, VFD_ENABLE_DO_BIT, vfd_requested, VFD_ENABLE_ACTIVE_LEVEL);
    return image;
}

///////////////////////////////////////////////////////////////////////////////
// write_image()

static bool write_image(uint8_t image, I2CTransactionEvent *event)
{
#if SIMULATION_MODE
    (void)image;
    *event = (I2CTransactionEvent){.timestamp_us = (uint64_t)esp_timer_get_time()};
    return true;
#else
    const uint8_t data[] = {1, image};

    return I2CBus_WriteObserved(BOARD_DO_I2C_ADDRESS, data, sizeof(data), event);
#endif
}

///////////////////////////////////////////////////////////////////////////////
// missing_ack_event()

/* Missing software acknowledgement is not a physical relay observation. */
static void missing_ack_event(void)
{
    portENTER_CRITICAL(&state_lock);
    if (!state.last_event.valid ||
        (state.initialized && state.last_event.reason != OUTPUT_ACK_MISSING))
    {
        OutputDiagnosticEvent e = {.valid = true,
                                   .timestamp_us = (uint64_t)esp_timer_get_time(),
                                   .sequence = state.last_event.sequence + 1u,
                                   .address = BOARD_DO_I2C_ADDRESS,
                                   .reason = OUTPUT_ACK_MISSING,
                                   .operation = OUTPUT_OP_NONE,
                                   .requested_image = state.requested_image,
                                   .last_written_image = state.last_written_image,
                                   .last_written_valid = state.last_written_valid,
                                   .do1_requested = state.vfd_requested,
                                   .do1_acknowledged = state.vfd_acknowledged};
        state.last_event = state.last_unhealthy_event = e;
    }
    portEXIT_CRITICAL(&state_lock);
}

///////////////////////////////////////////////////////////////////////////////
// writer_lock_timeout()

/*
 * The writer mutex was not obtained within OUTPUT_WRITER_LOCK_TIMEOUT_MS. The
 * call reports failure, so the caller takes the existing output-failure path.
 * A de-energise request is never skipped: the inactive DO1 image is written
 * directly, serialized on the wire by the I2C bus mutex. An energise request
 * is dropped.
 */
static void writer_lock_timeout(bool enabled, StatusIndicator indicators)
{
    const bool authorized = enabled && SAFETY_IO_COMMISSIONED && !SafetyIO_Inhibited();
    portENTER_CRITICAL(&state_lock);
    const bool ready = state.initialized;
    state.confirmed_valid = false;
    state.write_ack_valid = false;
    state.vfd_acknowledged = false;
    state.write_errors++;
    lock_timeout_generation++;
    portEXIT_CRITICAL(&state_lock);
    missing_ack_event();
    if (authorized || !ready)
        return;
    const uint8_t image = compose(false, indicators);
    I2CTransactionEvent transaction = {0};
    const bool ok = write_image(image, &transaction);
    portENTER_CRITICAL(&state_lock);
    if (state.vfd_requested)
        state.shutdown_requested_us = transaction.timestamp_us;
    state.vfd_requested = false;
    state.requested_image = image;
    if (ok)
    {
        state.last_written_image = image;
        state.last_written_valid = true;
    }
    portEXIT_CRITICAL(&state_lock);
}

///////////////////////////////////////////////////////////////////////////////
// DigitalOutputs_Set()

bool DigitalOutputs_Set(bool enabled, StatusIndicator indicators)
{
    // Only VFD-enable relay writers take this mutex. FreeRTOS priority
    // inheritance applies. The wait is bounded (SOFTWARE_REVIEW.md, P3-08).
    if (!writer_lock)
    {
        missing_ack_event();
        return false;
    }
    if (xSemaphoreTake(writer_lock, pdMS_TO_TICKS(OUTPUT_WRITER_LOCK_TIMEOUT_MS)) != pdTRUE)
    {
        writer_lock_timeout(enabled, indicators);
        return false;
    }
    portENTER_CRITICAL(&state_lock);
    const bool ready = state.initialized;
    portEXIT_CRITICAL(&state_lock);
    if (!ready)
    {
        missing_ack_event();
        xSemaphoreGive(writer_lock);
        return false;
    }
    const bool authorized = enabled && SAFETY_IO_COMMISSIONED && !SafetyIO_Inhibited();
    portENTER_CRITICAL(&state_lock);
    const bool shutdown = state.vfd_requested && !authorized;
    const bool was_healthy = state.confirmed_valid;
    const uint8_t image = compose(authorized, indicators);
    const uint32_t generation = lock_timeout_generation;
    portEXIT_CRITICAL(&state_lock);
    const uint64_t now_us = (uint64_t)esp_timer_get_time();
    const uint64_t shutdown_requested_us = shutdown ? now_us : 0;

    portENTER_CRITICAL(&state_lock);
    const bool write_required =
        !state.confirmed_valid || !state.write_ack_valid || !state.last_written_valid ||
        state.last_written_image != image || now_us < state.last_ack_us ||
        now_us - state.last_ack_us >= (uint64_t)OUTPUT_ACK_HEARTBEAT_MS * 1000u;
    portEXIT_CRITICAL(&state_lock);
    if (!write_required)
    {
        xSemaphoreGive(writer_lock);
        return true;
    }

    /* Changes write immediately; unchanged images get a periodic ACK heartbeat.
     * The ACK confirms communication, not relay-contact position. */
    I2CTransactionEvent transaction = {0};
    const bool written = write_image(image, &transaction);

    portENTER_CRITICAL(&state_lock);
    /* A lock timeout during this write forced or attempted a de-energise
     * image; the wire order is then unknown, so nothing is acknowledged and
     * the next call rewrites the image. */
    const bool superseded = lock_timeout_generation != generation;
    const bool ok = written && !superseded;
    state.vfd_requested = authorized && !superseded;
    status_indicators = indicators;
    if (!superseded)
        state.requested_image = image;
    if (shutdown)
        state.shutdown_requested_us = shutdown_requested_us;
    state.confirmed_valid = ok;
    state.write_ack_valid = ok;
    if (superseded)
        state.last_written_valid = false;
    if (ok)
    {
        state.confirmed_image = image;
        state.vfd_acknowledged = authorized;
        state.last_ack_us = transaction.timestamp_us;
        state.last_written_image = image;
        state.last_written_valid = true;
    }
    else
    {
        state.vfd_acknowledged = false;
        if (!written)
            state.write_errors++;
    }
    /* A superseded write was already recorded as OUTPUT_ACK_MISSING. */
    if (!superseded && ((was_healthy && !ok) || shutdown))
    {
        OutputDiagnosticEvent e = {.valid = true,
                                   .timestamp_us = transaction.timestamp_us,
                                   .sequence = state.last_event.sequence + 1u,
                                   .duration_us = transaction.duration_us,
                                   .address = BOARD_DO_I2C_ADDRESS,
                                   .operation = OUTPUT_OP_WRITE,
                                   .driver_error = transaction.driver_error,
                                   .bus_result = transaction.result,
                                   .requested_image = image,
                                   .last_written_image = state.last_written_image,
                                   .last_written_valid = state.last_written_valid,
                                   .confirmed_image = state.confirmed_image,
                                   .ack_valid = ok,
                                   .do1_requested = authorized,
                                   .do1_acknowledged = state.vfd_acknowledged,
                                   .reason = !ok ? OUTPUT_I2C_FAILURE : OUTPUT_SOFTWARE_SHUTDOWN};
        state.last_event = e;
        if (!ok)
            state.last_unhealthy_event = e;
    }
    portEXIT_CRITICAL(&state_lock);
    xSemaphoreGive(writer_lock);
    return ok;
}

///////////////////////////////////////////////////////////////////////////////
// DigitalOutputs_GetStatus()

void DigitalOutputs_GetStatus(DigitalOutputStatus *out)
{
    if (!out)
        return;
    portENTER_CRITICAL(&state_lock);
    *out = state;
    const uint64_t now_us = (uint64_t)esp_timer_get_time();
    portEXIT_CRITICAL(&state_lock);
    if (out->write_ack_valid &&
        (now_us < out->last_ack_us ||
         now_us - out->last_ack_us >= (uint64_t)OUTPUT_ACK_TIMEOUT_MS * 1000u))
    {
        out->confirmed_valid = false;
        out->write_ack_valid = false;
        out->vfd_acknowledged = false;
    }
}
